#include "sync.hpp"

#include <QDebug>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

// Spoken desktop sync contract. Widen the range when this client can
// still talk to an older or newer server. Bump it only for a break:
// a removed or redefined field, a new timestamp format, or a new auth scheme.
constexpr int kMinSyncProtocol = 3;
constexpr int kMaxSyncProtocol = 3;

QString syncProtocolRange() {
  if (kMinSyncProtocol == kMaxSyncProtocol) {
    return QStringLiteral("protocol %1").arg(kMinSyncProtocol);
  }
  return QStringLiteral("protocols %1-%2")
      .arg(kMinSyncProtocol)
      .arg(kMaxSyncProtocol);
}

void requireSyncProtocol(const QJsonDocument &doc) {
  const QJsonObject o = doc.object();
  const QJsonValue v = o.value(QStringLiteral("protocol"));
  if (!o.contains(QStringLiteral("protocol")) || !v.isDouble()) {
    throw std::runtime_error(
        QStringLiteral(
            "server did not advertise a sync protocol; this client speaks %1")
            .arg(syncProtocolRange())
            .toStdString());
  }
  const int protocol = v.toInt();
  if (protocol < kMinSyncProtocol || protocol > kMaxSyncProtocol) {
    throw std::runtime_error(
        QStringLiteral("server protocol %1; this client speaks %2")
            .arg(protocol)
            .arg(syncProtocolRange())
            .toStdString());
  }
}

constexpr int kSyncPageSize = 50;
// Repair re-reads rows the incremental cursor may already have passed.
// A few pages per sync, so a long history is not downloaded every time.
constexpr int kRepairPagesPerSync = 10;

// One report as the server sent it. Pull uses _id and deleted 0/1.
// A batch reply uses id and a JSON bool. Both are accepted.
struct WireReport {
  qint64 id = 0;
  qint64 userId = 0;
  qint64 projectId = 0;
  QDateTime start;
  std::optional<QDateTime> stop;
  QString comment;
  std::vector<ReportLine> lines;
  QDateTime modified;
  qint64 seq = 0;
  int deleted = 0;
  QString clientUuid;
};

int jsonDeleted(const QJsonValue &v) {
  if (v.isBool()) {
    return v.toBool() ? 1 : 0;
  }
  if (v.isDouble()) {
    return v.toInt();
  }
  return 0;
}

qint64 jsonId(const QJsonObject &o) {
  qint64 id = static_cast<qint64>(o.value(QStringLiteral("_id")).toDouble());
  if (id == 0) {
    id = static_cast<qint64>(o.value(QStringLiteral("id")).toDouble());
  }
  return id;
}

WireReport readWire(const QJsonObject &o) {
  WireReport r;
  r.id = jsonId(o);
  r.userId = static_cast<qint64>(o.value(QStringLiteral("user_id")).toDouble());
  r.projectId =
      static_cast<qint64>(o.value(QStringLiteral("project_id")).toDouble());
  const QJsonValue start = o.value(QStringLiteral("start"));
  if (start.isString() && !start.toString().isEmpty()) {
    r.start = parseTime(start.toString());
  }
  const QJsonValue stop = o.value(QStringLiteral("stop"));
  if (stop.isString() && !stop.toString().isEmpty()) {
    r.stop = parseTime(stop.toString());
  }
  r.comment = o.value(QStringLiteral("comment")).toString();
  for (const auto &lv : o.value(QStringLiteral("lines")).toArray()) {
    const QJsonObject lo = lv.toObject();
    ReportLine ln;
    ln.projectId =
        static_cast<qint64>(lo.value(QStringLiteral("project_id")).toDouble());
    ln.comment = lo.value(QStringLiteral("comment")).toString();
    if (ln.projectId > 0) {
      r.lines.push_back(ln);
    }
  }
  r.modified = parseTime(o.value(QStringLiteral("modified")).toString());
  r.seq = static_cast<qint64>(o.value(QStringLiteral("seq")).toDouble());
  r.deleted = jsonDeleted(o.value(QStringLiteral("deleted")));
  r.clientUuid = o.value(QStringLiteral("client_uuid")).toString();
  return r;
}

qint64 localProjectId(Store &store, qint64 serverProjectId) {
  if (serverProjectId <= 0) {
    return 0;
  }
  if (auto p = store.getProjectByServerId(serverProjectId)) {
    return p->id;
  }
  qWarning() << "unknown server project" << serverProjectId
             << "left unmapped so it is not pushed as another project";
  return 0;
}

Report localizeReport(Store &store, const WireReport &srv) {
  Report r;
  r.serverId = srv.id;
  r.userId = srv.userId;
  r.projectId = localProjectId(store, srv.projectId);
  for (const ReportLine &ln : srv.lines) {
    ReportLine local = ln;
    local.projectId = localProjectId(store, ln.projectId);
    if (local.projectId > 0) {
      r.lines.push_back(local);
    }
  }
  if (r.lines.empty() && r.projectId > 0) {
    r.lines.push_back(ReportLine{r.projectId, srv.comment});
  }
  const qint64 lineProject =
      r.lines.empty() ? r.projectId : r.lines.front().projectId;
  if (auto p = store.getProject(lineProject)) {
    r.customerId = p->customerId;
  }
  r.start = srv.start;
  r.stop = srv.stop;
  r.comment = srv.comment.isNull() ? QStringLiteral("") : srv.comment;
  r.modified = srv.modified;
  r.seq = srv.seq;
  r.deleted = srv.deleted != 0;
  r.clientUuid = srv.clientUuid;
  return r;
}

class HttpError : public std::runtime_error {
public:
  HttpError(int status, const QString &message)
      : std::runtime_error(message.toStdString()), status(status) {}
  int status;
};

class Api {
public:
  Api(QString base, QString user, QString password, int timeoutMs)
      : base_(base.endsWith('/') ? base.chopped(1) : base),
        user_(std::move(user)), password_(std::move(password)),
        timeoutMs_(timeoutMs) {}

  void health() {
    requireSyncProtocol(request(QStringLiteral("GET"),
                                QStringLiteral("/healthz"), QByteArray()));
  }

  std::vector<Customer> listCustomers() {
    const QJsonDocument doc = request(
        QStringLiteral("GET"), QStringLiteral("/api/customers"), QByteArray());
    std::vector<Customer> out;
    for (const auto &v : doc.object().value(QStringLiteral("data")).toArray()) {
      const QJsonObject o = v.toObject();
      Customer c;
      c.serverId =
          static_cast<qint64>(o.value(QStringLiteral("id")).toDouble());
      c.name = o.value(QStringLiteral("name")).toString();
      c.description = o.value(QStringLiteral("description")).toString();
      c.active = o.value(QStringLiteral("active")).toBool();
      out.push_back(c);
    }
    return out;
  }

  std::vector<Project> listProjects() {
    const QJsonDocument doc = request(
        QStringLiteral("GET"), QStringLiteral("/api/projects"), QByteArray());
    std::vector<Project> out;
    for (const auto &v : doc.object().value(QStringLiteral("data")).toArray()) {
      const QJsonObject o = v.toObject();
      Project p;
      p.serverId =
          static_cast<qint64>(o.value(QStringLiteral("id")).toDouble());
      p.customerId = static_cast<qint64>(
          o.value(QStringLiteral("customer_id")).toDouble());
      p.name = o.value(QStringLiteral("name")).toString();
      p.costCenter = o.value(QStringLiteral("cost_center")).toString();
      if (!o.value(QStringLiteral("hourly_rate")).isNull()) {
        p.hourlyRate = o.value(QStringLiteral("hourly_rate")).toDouble();
      }
      if (!o.value(QStringLiteral("km_rate")).isNull()) {
        p.kmRate = o.value(QStringLiteral("km_rate")).toDouble();
      }
      p.active = o.value(QStringLiteral("active")).toBool();
      p.isDefault = o.value(QStringLiteral("is_default")).toBool();
      out.push_back(p);
    }
    return out;
  }

  QJsonDocument batchPush(const QJsonObject &body) {
    return request(QStringLiteral("POST"), QStringLiteral("/api/reports/batch"),
                   QJsonDocument(body).toJson(QJsonDocument::Compact));
  }

  WireReport createReport(const Report &r) {
    return readWire(request(QStringLiteral("POST"),
                            QStringLiteral("/api/reports"), payload(r))
                        .object());
  }

  WireReport getReport(qint64 serverId) {
    return readWire(request(QStringLiteral("GET"),
                            QStringLiteral("/api/reports/%1").arg(serverId),
                            QByteArray())
                        .object());
  }

  WireReport updateReport(qint64 serverId, const Report &r) {
    return readWire(request(QStringLiteral("PUT"),
                            QStringLiteral("/api/reports/%1").arg(serverId),
                            payload(r))
                        .object());
  }

  void deleteReport(qint64 serverId) {
    request(QStringLiteral("DELETE"),
            QStringLiteral("/api/reports/%1").arg(serverId), QByteArray());
  }

  std::vector<WireReport> pullReports(qint64 afterSeq, int limit,
                                      int maxAgeDays) {
    QString path =
        QStringLiteral("/api/report/sync/%1?limit=%2").arg(afterSeq).arg(limit);
    // A max-age filter on the sequence cursor skips rows. The client then
    // advances past them and can later push a stale copy over a delete.
    if (maxAgeDays > 0) {
      path += QStringLiteral("&maxage=%1").arg(maxAgeDays);
    }
    const QJsonDocument doc =
        request(QStringLiteral("GET"), path, QByteArray());
    std::vector<WireReport> out;
    for (const auto &v : doc.object().value(QStringLiteral("data")).toArray()) {
      out.push_back(readWire(v.toObject()));
    }
    return out;
  }

private:
  static QByteArray payload(const Report &r) {
    QJsonObject o;
    o.insert(QStringLiteral("project_id"), static_cast<double>(r.projectId));
    o.insert(QStringLiteral("start"), formatTime(r.start));
    o.insert(QStringLiteral("comment"), r.comment);
    QJsonArray lines;
    const std::vector<ReportLine> stored =
        r.lines.empty() && r.projectId > 0
            ? std::vector<ReportLine>{{r.projectId, r.comment}}
            : r.lines;
    for (const ReportLine &ln : stored) {
      QJsonObject lo;
      lo.insert(QStringLiteral("project_id"),
                static_cast<double>(ln.projectId));
      lo.insert(QStringLiteral("comment"), ln.comment);
      lines.append(lo);
    }
    o.insert(QStringLiteral("lines"), lines);
    o.insert(QStringLiteral("deleted"), r.deleted);
    o.insert(QStringLiteral("stop"), r.stop ? formatTime(*r.stop) : QString());
    if (r.userId > 0) {
      o.insert(QStringLiteral("user_id"), static_cast<double>(r.userId));
    }
    if (!r.clientUuid.isEmpty()) {
      o.insert(QStringLiteral("client_uuid"), r.clientUuid);
    }
    // Zero means this client has no stored sequence (the web form, or a
    // create). The server then applies the write. A positive value is the
    // sequence last seen, so a newer server row can be refused.
    if (r.seq > 0) {
      o.insert(QStringLiteral("seq"), static_cast<double>(r.seq));
    }
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
  }

  QJsonDocument request(const QString &method, const QString &path,
                        const QByteArray &body) {
    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(base_ + path));
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/json"));
    req.setRawHeader("Accept", "application/json");
    if (!user_.isEmpty()) {
      const QByteArray token =
          (user_ + QLatin1Char(':') + password_).toUtf8().toBase64();
      req.setRawHeader("Authorization", QByteArray("Basic ") + token);
    }
    QNetworkReply *reply = nam.sendCustomRequest(req, method.toUtf8(), body);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(timeoutMs_);
    loop.exec();
    if (!reply->isFinished()) {
      reply->abort();
      reply->deleteLater();
      throw std::runtime_error("network timeout");
    }
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray raw = reply->readAll();
    const auto err = reply->error();
    const QString errStr = reply->errorString();
    reply->deleteLater();
    if (err != QNetworkReply::NoError && status == 0) {
      throw std::runtime_error(errStr.toStdString());
    }
    if (status >= 300) {
      throw HttpError(status, QStringLiteral("%1 %2: status %3: %4")
                                  .arg(method, path)
                                  .arg(status)
                                  .arg(QString::fromUtf8(raw).left(500)));
    }
    if (raw.isEmpty()) {
      return {};
    }
    return QJsonDocument::fromJson(raw);
  }

  QString base_;
  QString user_;
  QString password_;
  int timeoutMs_;
};

int httpStatusOf(const std::exception &ex) {
  const QString s = QString::fromUtf8(ex.what());
  const int at = s.indexOf(QStringLiteral("status "));
  if (at < 0) {
    return 0;
  }
  return s.mid(at + 7).section(QLatin1Char(':'), 0, 0).trimmed().toInt();
}

// The batch is one transaction. These statuses mean nothing was committed,
// so each report can be sent on its own and one bad row does not block the
// rest.
bool batchShouldSplit(const std::exception &ex) {
  const int status = httpStatusOf(ex);
  return status == 400 || status == 404 || status == 405 || status == 409 ||
         status == 500;
}

} // namespace

Engine::Engine(Store &store, Settings &settings, QObject *parent)
    : QObject(parent), store_(store), settings_(settings) {}

Engine::~Engine() { stopPeriodic(); }

void Engine::startPeriodic() {
  std::lock_guard lock(lifeMu_);
  if (periodic_.joinable()) {
    return;
  }
  stop_ = false;
  const int sec = settings_.get().reportSyncIntervalSec;
  const int baseMs = (sec > 0 ? sec : 600) * 1000;
  periodic_ = std::thread([this, baseMs] {
    int waitMs = baseMs;
    while (!stop_.load()) {
      for (int slept = 0; slept < waitMs && !stop_.load(); slept += 200) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
      if (stop_.load()) {
        return;
      }
      SyncResult res;
      try {
        res = sync();
      } catch (const std::exception &ex) {
        res.ok = false;
        res.message = QString::fromUtf8(ex.what());
      }
      std::lock_guard life(lifeMu_);
      if (!res.ok && !res.skipped) {
        failStreak_ = std::min(failStreak_ + 1, 6);
        waitMs = std::min(baseMs * (1 << failStreak_), 3600000);
        qWarning() << "sync failed" << res.message << "backoff" << waitMs;
      } else if (!res.skipped) {
        failStreak_ = 0;
        waitMs = baseMs;
        qInfo() << "sync finished" << res.message;
      }
      emit finished(res);
    }
  });
}

void Engine::stopPeriodic() {
  stop_ = true;
  std::thread t;
  {
    std::lock_guard lock(lifeMu_);
    if (periodic_.joinable()) {
      t = std::move(periodic_);
    }
  }
  if (t.joinable()) {
    t.join();
  }
}

void Engine::restartPeriodic() {
  stopPeriodic();
  startPeriodic();
}

int Engine::requestTimeoutMs() const {
  if (timeoutOverride_ > 0) {
    return timeoutOverride_;
  }
  return settings_.get().networkTimeoutMs();
}

SyncResult Engine::sync() { return runSync(0); }

std::optional<Report> Engine::loadConflictCopy(const Report &local) {
  if (local.id <= 0 || local.serverId <= 0) {
    return std::nullopt;
  }
  if (auto have = store_.serverCopy(local.id)) {
    return have;
  }
  const Config cfg = settings_.get();
  Api api(cfg.serverUrl, cfg.username, cfg.password, requestTimeoutMs());
  const Report seen = localizeReport(store_, api.getReport(local.serverId));
  store_.rememberServerCopy(local.id, seen);
  return store_.serverCopy(local.id);
}

SyncResult Engine::syncForShutdown() { return runSync(3000); }

SyncResult Engine::runSync(int timeoutMs) {
  std::unique_lock lock(syncMu_, std::try_to_lock);
  if (!lock.owns_lock()) {
    SyncResult skipped;
    skipped.skipped = true;
    skipped.message = QStringLiteral("sync already in progress");
    return skipped;
  }
  const int previousTimeout = timeoutOverride_;
  timeoutOverride_ = timeoutMs;
  struct TimeoutReset {
    int *slot;
    int previous;
    ~TimeoutReset() { *slot = previous; }
  } reset{&timeoutOverride_, previousTimeout};
  const Config cfg = settings_.get();
  auto record = [&](SyncResult res) {
    try {
      store_.recordSyncResult(res.ok, res.message);
    } catch (...) {
    }
    return res;
  };
  SyncResult res;
  try {
    res.unsyncedLeft = store_.countUnsynced();
    res.conflictsLeft = store_.countConflicts();
  } catch (const std::exception &ex) {
    res.message = QString::fromUtf8(ex.what());
    return res;
  }
  if (cfg.username.isEmpty()) {
    res.message = QStringLiteral("username not configured");
    return record(res);
  }
  Api api(cfg.serverUrl, cfg.username, cfg.password, requestTimeoutMs());
  try {
    api.health();
    pullCatalog();
  } catch (const std::exception &ex) {
    res.message = QString::fromUtf8(ex.what());
    return record(res);
  }
  PushStats push;
  try {
    push = pushOps();
  } catch (const std::exception &ex) {
    res.message = QStringLiteral("push: %1").arg(QString::fromUtf8(ex.what()));
    res.pushedCreates = push.creates;
    res.pushedUpdates = push.updates;
    res.pushedDeletes = push.deletes;
    try {
      res.unsyncedLeft = store_.countUnsynced();
      res.conflictsLeft = store_.countConflicts();
    } catch (...) {
    }
    return record(res);
  }
  PullStats pull;
  try {
    pull = pullReports();
  } catch (const std::exception &ex) {
    res.message = QStringLiteral("pull: %1").arg(QString::fromUtf8(ex.what()));
    res.pushedCreates = push.creates;
    res.pushedUpdates = push.updates;
    res.pushedDeletes = push.deletes;
    res.pulled = pull.pulled;
    res.conflicts = pull.conflicts;
    res.linkedOrphans = pull.linked;
    return record(res);
  }
  try {
    pull.repaired = repairKnownReports().repaired;
  } catch (const std::exception &ex) {
    res.message =
        QStringLiteral("repair: %1").arg(QString::fromUtf8(ex.what()));
    res.pushedCreates = push.creates;
    res.pushedUpdates = push.updates;
    res.pushedDeletes = push.deletes;
    res.pulled = pull.pulled;
    res.conflicts = pull.conflicts;
    res.linkedOrphans = pull.linked;
    return record(res);
  }
  res.ok = push.error.isEmpty();
  res.pushedCreates = push.creates;
  res.pushedUpdates = push.updates;
  res.pushedDeletes = push.deletes;
  res.pulled = pull.pulled;
  res.conflicts = pull.conflicts;
  res.linkedOrphans = pull.linked;
  try {
    res.unsyncedLeft = store_.countUnsynced();
    res.conflictsLeft = store_.countConflicts();
  } catch (...) {
  }
  res.message =
      QStringLiteral("%1+%2 ~%3 -%4 pull %5")
          .arg(push.error.isEmpty() ? QStringLiteral("ok; ")
                                    : push.error + QStringLiteral("; "))
          .arg(push.creates)
          .arg(push.updates)
          .arg(push.deletes)
          .arg(pull.pulled);
  if (pull.repaired > 0) {
    res.message += QStringLiteral(" repair %1").arg(pull.repaired);
  }
  if (pull.linked > 0) {
    res.message += QStringLiteral(" (link %1)").arg(pull.linked);
  }
  if (res.unsyncedLeft > 0) {
    res.message += QStringLiteral(", %1 pending").arg(res.unsyncedLeft);
  }
  if (res.conflictsLeft > 0) {
    res.message += QStringLiteral(", %1 conflict(s)").arg(res.conflictsLeft);
  }
  return record(res);
}

SyncResult Engine::syncCatalog() {
  std::unique_lock lock(syncMu_, std::try_to_lock);
  if (!lock.owns_lock()) {
    SyncResult skipped;
    skipped.skipped = true;
    skipped.message = QStringLiteral("sync already in progress");
    return skipped;
  }
  const Config cfg = settings_.get();
  SyncResult res;
  if (cfg.username.isEmpty()) {
    res.message = QStringLiteral("username not configured");
    store_.recordSyncResult(false, res.message);
    return res;
  }
  Api api(cfg.serverUrl, cfg.username, cfg.password, requestTimeoutMs());
  try {
    api.health();
    pullCatalog();
  } catch (const std::exception &ex) {
    res.message = QString::fromUtf8(ex.what());
    store_.recordSyncResult(false, res.message);
    return res;
  }
  const auto custs = store_.listCustomers(true);
  const auto projs = store_.listProjects(0, true);
  res.ok = true;
  res.pulled = static_cast<int>(custs.size() + projs.size());
  res.message = QStringLiteral("catalog ok; %1 customers, %2 projects")
                    .arg(custs.size())
                    .arg(projs.size());
  store_.recordSyncResult(true, res.message);
  return res;
}

void Engine::pullCatalog() {
  const Config cfg = settings_.get();
  Api api(cfg.serverUrl, cfg.username, cfg.password, requestTimeoutMs());
  const auto customers = api.listCustomers();
  std::vector<qint64> customerServerIds;
  customerServerIds.reserve(customers.size());
  for (const Customer &c : customers) {
    store_.upsertCustomerByServerId(c);
    if (c.serverId > 0) {
      customerServerIds.push_back(c.serverId);
    }
  }
  const qint64 droppedCustomers =
      store_.deleteCustomersExceptServerIds(customerServerIds);
  std::vector<std::pair<qint64, qint64>> serverToLocal;
  for (const Customer &c : store_.listCustomers(false)) {
    if (c.serverId > 0) {
      serverToLocal.emplace_back(c.serverId, c.id);
    }
  }
  const auto projects = api.listProjects();
  std::vector<qint64> projectServerIds;
  projectServerIds.reserve(projects.size());
  for (Project p : projects) {
    if (p.serverId > 0) {
      projectServerIds.push_back(p.serverId);
    }
    qint64 local = 0;
    for (const auto &[sid, lid] : serverToLocal) {
      if (sid == p.customerId) {
        local = lid;
        break;
      }
    }
    if (local == 0) {
      qWarning() << "project references unknown customer" << p.name
                 << p.customerId;
      continue;
    }
    p.customerId = local;
    store_.upsertProjectByServerId(p);
  }
  const qint64 droppedProjects =
      store_.deleteProjectsExceptServerIds(projectServerIds);
  if (droppedCustomers > 0 || droppedProjects > 0) {
    qInfo() << "catalog removed" << droppedCustomers << "customers and"
            << droppedProjects << "projects the server no longer has";
  }
}

Engine::PushStats Engine::pushOps() {
  const Config cfg = settings_.get();
  Api api(cfg.serverUrl, cfg.username, cfg.password, requestTimeoutMs());
  // A flagged row stays flagged until the person chooses a column. Not now
  // only hides the dialog. The server copy is stored so the next dialog can
  // show it. Sync does not push the row and does not replace it.
  try {
    for (const Report &local : store_.listConflictedReports()) {
      if (local.serverId <= 0) {
        continue;
      }
      try {
        const Report seen =
            localizeReport(store_, api.getReport(local.serverId));
        store_.rememberServerCopy(local.id, seen);
      } catch (const std::exception &ex) {
        qWarning() << "conflict copy" << local.id << ex.what();
      }
    }
  } catch (const std::exception &ex) {
    qWarning() << "list conflicts" << ex.what();
  }
  const auto ops = store_.listPendingOps();
  PushStats stats;
  if (ops.empty()) {
    return stats;
  }

  // One bad local row used to throw before any HTTP, so nothing else was
  // pushed and the pull never ran. That row is counted and skipped.
  struct Ready {
    PendingOp op;
    Report mapped;
    QDateTime pushedModified;
  };
  std::vector<Ready> ready;
  ready.reserve(ops.size());
  QString firstError;
  auto noteFailure = [&](const QString &why) {
    stats.failed++;
    qWarning().noquote() << why;
    if (firstError.isEmpty()) {
      firstError = why;
    }
  };

  QJsonArray deletes, creates, updates;
  for (const PendingOp &op : ops) {
    if (op.kind == OpKind::Delete) {
      deletes.append(static_cast<double>(op.report.serverId));
      ready.push_back(Ready{op, op.report, op.report.modified});
      continue;
    }
    // Pending rows saved before this rule can still carry seconds. Align them
    // before the push so the server accepts the batch, and keep the local row.
    Report report = op.report;
    alignStoredReport(report);
    const bool sameStop =
        (!report.stop && !op.report.stop) ||
        (report.stop && op.report.stop && *report.stop == *op.report.stop);
    if (report.start != op.report.start || !sameStop) {
      try {
        store_.saveReport(report);
      } catch (const std::exception &ex) {
        noteFailure(QStringLiteral("report %1 could not be aligned: %2")
                        .arg(op.report.id)
                        .arg(QString::fromUtf8(ex.what())));
        continue;
      }
    }
    Report mapped;
    try {
      mapped = serverReport(report);
    } catch (const std::exception &ex) {
      noteFailure(QStringLiteral("report %1 has no server project: %2")
                      .arg(op.report.id)
                      .arg(QString::fromUtf8(ex.what())));
      continue;
    }
    ready.push_back(Ready{op, mapped, report.modified});
    QJsonObject item;
    item.insert(QStringLiteral("project_id"),
                static_cast<double>(mapped.projectId));
    item.insert(QStringLiteral("start"), formatTime(mapped.start));
    item.insert(QStringLiteral("comment"), mapped.comment);
    QJsonArray lines;
    for (const ReportLine &ln : mapped.lines) {
      QJsonObject lo;
      lo.insert(QStringLiteral("project_id"),
                static_cast<double>(ln.projectId));
      lo.insert(QStringLiteral("comment"), ln.comment);
      lines.append(lo);
    }
    item.insert(QStringLiteral("lines"), lines);
    item.insert(QStringLiteral("stop"),
                mapped.stop ? formatTime(*mapped.stop) : QString());
    if (op.kind == OpKind::Create) {
      item.insert(QStringLiteral("client_uuid"), op.report.clientUuid);
      if (op.report.userId > 0) {
        item.insert(QStringLiteral("user_id"),
                    static_cast<double>(op.report.userId));
      }
      creates.append(item);
    } else {
      item.insert(QStringLiteral("id"),
                  static_cast<double>(op.report.serverId));
      if (!op.report.clientUuid.isEmpty()) {
        item.insert(QStringLiteral("client_uuid"), op.report.clientUuid);
      }
      if (op.report.seq > 0) {
        item.insert(QStringLiteral("seq"), static_cast<double>(op.report.seq));
      }
      updates.append(item);
    }
  }

  const auto pushedAt = [&ready](qint64 localId) {
    for (const Ready &row : ready) {
      if (row.op.report.id == localId) {
        return row.pushedModified;
      }
    }
    return QDateTime();
  };
  const auto finishError = [&]() {
    if (stats.failed == 0) {
      return;
    }
    if (stats.failed == 1) {
      stats.error = firstError;
      return;
    }
    stats.error = QStringLiteral("%1 reports were not pushed; %2")
                      .arg(stats.failed)
                      .arg(firstError);
  };
  auto acceptWire = [&](const PendingOp &op, const WireReport &out) {
    const qint64 seq = out.seq == 0 ? op.report.seq : out.seq;
    const qint64 user = out.userId == 0 ? op.report.userId : out.userId;
    const qint64 serverId = out.id == 0 ? op.report.serverId : out.id;
    const QDateTime mod =
        out.modified.isValid() ? out.modified : QDateTime::currentDateTimeUtc();
    const Report adopted = localizeReport(store_, out);
    store_.markReportSynced(op.report.id, serverId, seq, user, mod,
                            pushedAt(op.report.id),
                            adopted.start.isValid() ? &adopted : nullptr);
  };

  // The batch is one transaction. A rejected batch committed nothing, so
  // each report can go on its own. A dropped connection did not: retrying
  // here could race the request that is still running, and the pull waits.
  auto pushOne = [&](const Ready &row) {
    const PendingOp &op = row.op;
    try {
      if (op.kind == OpKind::Delete) {
        api.deleteReport(op.report.serverId);
        store_.hardDeleteReport(op.report.id);
        stats.deletes++;
        return;
      }
      if (op.kind == OpKind::Create) {
        acceptWire(op, api.createReport(row.mapped));
        stats.creates++;
        return;
      }
      acceptWire(op, api.updateReport(op.report.serverId, row.mapped));
      stats.updates++;
    } catch (const std::exception &ex) {
      if (httpStatusOf(ex) == 0) {
        throw;
      }
      const QString msg = QString::fromUtf8(ex.what());
      const int status = httpStatusOf(ex);
      if (op.kind == OpKind::Delete && status == 404) {
        store_.hardDeleteReport(op.report.id);
        stats.deletes++;
        return;
      }
      if (op.kind == OpKind::Update && status == 409) {
        Report latest = op.report;
        if (auto again = store_.getReport(op.report.id)) {
          latest = *again;
        }
        bool sent = false;
        if (latest.serverId > 0) {
          try {
            const Report seen =
                localizeReport(store_, api.getReport(latest.serverId));
            // A customer change on this computer replaces the server customer.
            // An earlier minute of this same report is sent again, including
            // a comment that grew after the last accepted push. A later stop
            // on the server stays a conflict.
            if (localCustomerReplaces(latest, seen) ||
                serverIsEarlierCopy(latest, seen)) {
              latest.seq = seen.seq > 0 ? seen.seq : latest.seq;
              try {
                const Report mapped = serverReport(latest);
                acceptWire(PendingOp{OpKind::Update, latest},
                           api.updateReport(latest.serverId, mapped));
                stats.updates++;
                sent = true;
              } catch (const std::exception &retryEx) {
                qWarning() << "customer update still refused" << retryEx.what();
                if (httpStatusOf(retryEx) != 0) {
                  store_.rememberServerCopy(latest.id, seen);
                }
              }
            } else {
              store_.rememberServerCopy(latest.id, seen);
            }
          } catch (const std::exception &fetchEx) {
            qWarning() << "conflict fetch" << fetchEx.what();
          }
        }
        if (sent) {
          return;
        }
        store_.holdReportForServer(latest.id, latest.modified.isValid()
                                                  ? latest.modified
                                                  : row.pushedModified);
      } else if (op.kind == OpKind::Update && status == 400 &&
                 msg.contains(QStringLiteral("report is deleted"))) {
        // The server row is already gone. Keeping the local edit would
        // push it back onto the invoice on the next try.
        store_.hardDeleteReport(op.report.id);
        stats.deletes++;
        return;
      }
      noteFailure(
          QStringLiteral("report %1: %2").arg(op.report.id).arg(msg.left(300)));
    }
  };

  if (deletes.isEmpty() && creates.isEmpty() && updates.isEmpty()) {
    finishError();
    return stats;
  }

  QJsonObject body;
  body.insert(QStringLiteral("deletes"), deletes);
  body.insert(QStringLiteral("creates"), creates);
  body.insert(QStringLiteral("updates"), updates);
  QJsonDocument batch;
  try {
    batch = api.batchPush(body);
  } catch (const std::exception &ex) {
    if (httpStatusOf(ex) == 0 || !batchShouldSplit(ex)) {
      throw;
    }
    qInfo() << "batch push was rejected; sending each report on its own";
    for (const Ready &row : ready) {
      pushOne(row);
    }
    finishError();
    return stats;
  }
  const QJsonObject root = batch.object();
  for (const auto &v : root.value(QStringLiteral("deleted")).toArray()) {
    const qint64 sid = static_cast<qint64>(
        v.toObject().value(QStringLiteral("id")).toDouble());
    for (const Ready &row : ready) {
      if (row.op.kind == OpKind::Delete && row.op.report.serverId == sid) {
        store_.hardDeleteReport(row.op.report.id);
        stats.deletes++;
      }
    }
  }
  for (const auto &v : root.value(QStringLiteral("created")).toArray()) {
    const QJsonObject o = v.toObject();
    const QString uuid = o.value(QStringLiteral("client_uuid")).toString();
    // An empty id matches every other empty id. Only a real client_uuid may
    // attach a server row, otherwise one create is marked synced as another.
    if (uuid.isEmpty()) {
      qWarning() << "batch create response has no client_uuid; leaving the "
                    "local report dirty";
      noteFailure(
          QStringLiteral("a created report came back without client_uuid"));
      continue;
    }
    for (const Ready &row : ready) {
      if (row.op.kind == OpKind::Create && row.op.report.clientUuid == uuid) {
        acceptWire(row.op, readWire(o));
        stats.creates++;
      }
    }
  }
  for (const auto &v : root.value(QStringLiteral("updated")).toArray()) {
    const QJsonObject o = v.toObject();
    const Report adopted = localizeReport(store_, readWire(o));
    for (const Ready &row : ready) {
      if (row.op.kind == OpKind::Update &&
          row.op.report.serverId == adopted.serverId) {
        acceptWire(row.op, readWire(o));
        stats.updates++;
      }
    }
  }
  finishError();
  return stats;
}

Engine::PullStats Engine::pullReports() {
  return pullFrom(store_.lastSeq(), false, 0);
}

Engine::PullStats Engine::repairKnownReports() {
  // seq is not a content hash. Walk back through rows this client may have
  // skipped and take the server copy when a clean local row disagrees.
  // The walk is capped so a sync does not download the whole history.
  return pullFrom(store_.repairSeq(), true, kRepairPagesPerSync);
}

Engine::PullStats Engine::pullFrom(qint64 afterSeq, bool repair, int maxPages) {
  const Config cfg = settings_.get();
  Api api(cfg.serverUrl, cfg.username, cfg.password, requestTimeoutMs());
  PullStats stats;
  qint64 after = afterSeq;
  // Repair must not move the incremental cursor, and it must not read rows
  // the incremental pull has not stored yet. Those still belong to pull.
  const qint64 ceiling = repair ? store_.lastSeq() : 0;
  qint64 high = 0;
  int pages = 0;
  for (;;) {
    if (maxPages > 0 && pages >= maxPages) {
      break;
    }
    if (repair && after >= ceiling) {
      break;
    }
    // No max-age. A date filter on this cursor skips sequence numbers, and
    // the client would then move past a row it never stored.
    const auto page = api.pullReports(after, kSyncPageSize, 0);
    ++pages;
    if (page.empty()) {
      if (repair && ceiling > after) {
        store_.setRepairSeq(ceiling);
      }
      break;
    }
    qint64 pageHigh = after;
    bool capped = false;
    for (const auto &srv : page) {
      if (repair && srv.seq > ceiling) {
        capped = true;
        break;
      }
      pageHigh = std::max(pageHigh, srv.seq);
      high = std::max(high, srv.seq);
      const Report r = localizeReport(store_, srv);
      if (repair) {
        const ApplyResult applied = store_.repairCleanReport(r);
        if (applied.action == QStringLiteral("repair")) {
          stats.repaired++;
        }
      } else {
        const ApplyResult applied = store_.applyServerReport(r);
        stats.pulled++;
        if (applied.conflict) {
          stats.conflicts++;
        }
        if (applied.linked) {
          stats.linked++;
        }
      }
    }
    if (pageHigh <= after && !capped) {
      break;
    }
    if (repair) {
      const qint64 cursor = capped ? ceiling : pageHigh;
      if (cursor > after) {
        store_.setRepairSeq(cursor);
      }
      if (capped) {
        break;
      }
    } else if (pageHigh > after) {
      store_.setLastSeq(pageHigh);
    }
    after = pageHigh;
    if (static_cast<int>(page.size()) < kSyncPageSize) {
      if (repair && ceiling > after) {
        store_.setRepairSeq(ceiling);
      }
      break;
    }
  }
  if (!repair && high > 0) {
    store_.setLastSeq(high);
  }
  return stats;
}

Report Engine::serverReport(const Report &local) const {
  Report out = local;
  if (out.projectId > 0) {
    out.projectId = store_.serverProjectId(out.projectId);
  }
  if (out.lines.empty() && local.projectId > 0) {
    out.lines.push_back(ReportLine{out.projectId, out.comment});
  }
  for (ReportLine &ln : out.lines) {
    ln.projectId = store_.serverProjectId(ln.projectId);
  }
  return out;
}
