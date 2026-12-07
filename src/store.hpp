#pragma once

#include "domain.hpp"

#include <QString>

#include <mutex>
#include <optional>
#include <vector>

struct SyncStatus {
  qint64 lastSeq = 0;
  bool lastOk = false;
  QString lastMessage;
  QDateTime lastSyncAt;
};

enum class OpKind { Create, Update, Delete };

struct PendingOp {
  OpKind kind = OpKind::Create;
  Report report;
};

struct ApplyResult {
  QString action; // insert, update, link, skip_dirty, delete, noop
  bool conflict = false;
  bool linked = false;
};

// SQLite store. Schema matches the Go client so a release build can share
// ~/.ergotime2/ergotime.db. Settings picks the path. Each thread opens its
// own QSQLITE connection.
class Store {
public:
  explicit Store(const QString &path);
  ~Store();

  std::vector<Customer> listCustomers(bool activeOnly);
  std::optional<Customer> getCustomer(qint64 id);
  std::optional<Customer> getCustomerByServerId(qint64 serverId);
  void upsertCustomerByServerId(const Customer &c);
  // keep is the server ids just returned. Any other customer row is removed.
  qint64 deleteCustomersExceptServerIds(const std::vector<qint64> &keep);

  std::vector<Project> listProjects(qint64 customerId, bool activeOnly);
  std::optional<Project> getProject(qint64 id);
  std::optional<Project> getProjectByServerId(qint64 serverId);
  void upsertProjectByServerId(const Project &p);
  // keep is the server ids just returned. Any other project row is removed.
  // Report lines on a removed project are folded onto a project that remains.
  qint64 deleteProjectsExceptServerIds(const std::vector<qint64> &keep);
  qint64 serverProjectId(qint64 localId);
  std::vector<std::pair<qint64, QString>> projectNames();
  std::vector<std::pair<qint64, QString>> customerNames();
  qint64 projectCustomerLocalId(qint64 projectId);

  std::optional<Report> getReport(qint64 id);
  void deleteReport(qint64 id);
  void saveReport(Report &r);
  std::vector<Report> listReportsBetween(const QDateTime &from,
                                         const QDateTime &to);
  std::vector<PendingOp> listPendingOps();
  int countUnsynced();
  std::optional<Report> getReportByServerId(qint64 serverId);
  std::optional<Report> getReportByClientUuid(const QString &uuid);
  void hardDeleteReport(qint64 id);
  // pushedModified is the local modified time that was sent. When the row
  // has been saved again since that read, the server id is still stored and
  // the row stays dirty so the newer copy is pushed later. adopted, when
  // set, is the server row. Its start, stop, comment, and lines replace the
  // local ones only when this row is still the copy that was pushed.
  void markReportSynced(qint64 localId, qint64 serverId, qint64 seq,
                        qint64 userId, const QDateTime &modified,
                        const QDateTime &pushedModified,
                        const Report *adopted = nullptr);
  // The server refused this push because its copy changed. Stop sending the
  // local row when it is still the copy that was refused. A save that
  // happened during the push stays dirty. The server body is stored beside
  // the row so the user can choose.
  void holdReportForServer(qint64 localId, const QDateTime &pushedModified);
  // Keep the server interval for a conflicted local row. Does not change the
  // local start, stop, or comment. Moves seq forward when the server seq is
  // newer.
  void rememberServerCopy(qint64 localId, const Report &server);
  std::optional<Report> serverCopy(qint64 localId);
  std::vector<Report> listConflictedReports();
  // Send the local interval. seqSeen is the server sequence shown to the
  // user. Zero means that sequence is unknown, so the next push omits it and
  // the server takes this copy.
  void resolveConflictLocal(qint64 localId, qint64 seqSeen);
  // Replace the local interval with the stored server copy. False when that
  // copy was not stored.
  bool resolveConflictServer(qint64 localId);
  ApplyResult applyServerReport(const Report &r);
  // A clean local row takes r when the start, stop, comment, or lines
  // differ. A dirty row, and a row flagged conflict, is left unchanged.
  // A missing local row is not inserted.
  ApplyResult repairCleanReport(const Report &r);

  qint64 lastSeq();
  void setLastSeq(qint64 seq);
  qint64 repairSeq();
  void setRepairSeq(qint64 seq);
  SyncStatus syncStatus();
  void recordSyncResult(bool ok, const QString &message);
  int countConflicts();

private:
  class Conn;
  Conn connection();
  void migrate();
  bool needsSchemaCutover(Conn &c);

  void forgetServerCopy(qint64 localId);

  QString path_;
  std::once_flag migrated_;
};
