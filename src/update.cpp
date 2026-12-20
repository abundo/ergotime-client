#include "update.hpp"

#include "version.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSysInfo>
#include <QUrl>

#include <optional>
#include <utility>

#ifndef Q_OS_WIN
#include <stdio.h>
#endif

namespace {

constexpr qint64 kMaxAssetBytes = 64LL * 1024 * 1024;
constexpr qint64 kMaxChecksumBytes = 1024 * 1024;
const QString kReleases =
    QStringLiteral("https://github.com/abundo/ergotime-client/releases");

struct Ver {
  int major = 0;
  int minor = 0;
  int patch = 0;
};

std::optional<Ver> parseVersion(const QString &text) {
  QString s = text.trimmed();
  if (s.startsWith(QLatin1Char('v')) || s.startsWith(QLatin1Char('V'))) {
    s.remove(0, 1);
  }
  const QStringList parts = s.split(QLatin1Char('.'));
  if (parts.size() != 3) {
    return std::nullopt;
  }
  Ver v;
  int *fields[] = {&v.major, &v.minor, &v.patch};
  for (int i = 0; i < 3; ++i) {
    if (parts[i].isEmpty()) {
      return std::nullopt;
    }
    for (const QChar ch : parts[i]) {
      if (!ch.isDigit()) {
        return std::nullopt;
      }
    }
    bool ok = false;
    const int n = parts[i].toInt(&ok);
    if (!ok || n < 0) {
      return std::nullopt;
    }
    *fields[i] = n;
  }
  return v;
}

int compareVersion(const Ver &a, const Ver &b) {
  if (a.major != b.major) {
    return a.major < b.major ? -1 : 1;
  }
  if (a.minor != b.minor) {
    return a.minor < b.minor ? -1 : 1;
  }
  if (a.patch != b.patch) {
    return a.patch < b.patch ? -1 : 1;
  }
  return 0;
}

QString releaseAssetName() {
  const QString arch = QSysInfo::currentCpuArchitecture();
#if defined(Q_OS_WIN)
  if (arch == QLatin1String("x86_64")) {
    return QStringLiteral("ergotime-windows-amd64.exe");
  }
#elif defined(Q_OS_MACOS)
  if (arch == QLatin1String("arm64")) {
    return QStringLiteral("ergotime-macos-aarch64");
  }
#elif defined(Q_OS_LINUX)
  if (arch == QLatin1String("x86_64")) {
    return QStringLiteral("ergotime-linux-amd64");
  }
  if (arch == QLatin1String("arm64") || arch == QLatin1String("aarch64")) {
    return QStringLiteral("ergotime-linux-aarch64");
  }
#else
  Q_UNUSED(arch);
#endif
  return {};
}

QString checksumFor(const QByteArray &body, const QString &asset) {
  const QRegularExpression lineRe(
      QStringLiteral("^([0-9A-Fa-f]{64})\\s+\\*?(\\S+)\\s*$"));
  const QStringList lines = QString::fromUtf8(body).split(
      QRegularExpression(QStringLiteral("[\\r\\n]+")));
  for (QString line : lines) {
    line = line.trimmed();
    if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
      continue;
    }
    const QRegularExpressionMatch match = lineRe.match(line);
    if (!match.hasMatch()) {
      continue;
    }
    if (QFileInfo(match.captured(2)).fileName() != asset) {
      continue;
    }
    return match.captured(1).toLower();
  }
  return {};
}

QString targetPath() {
  const QFileInfo app(QCoreApplication::applicationFilePath());
  if (app.isSymLink()) {
    const QString canon = app.canonicalFilePath();
    if (!canon.isEmpty()) {
      return canon;
    }
  }
  return app.absoluteFilePath();
}

QString launchPath() {
  return QFileInfo(QCoreApplication::applicationFilePath()).absoluteFilePath();
}

QString stagedBeside(const QString &target) {
  const QFileInfo info(target);
  return info.absolutePath() + QLatin1Char('/') + info.fileName() +
         QStringLiteral(".download");
}

bool writeTextFile(const QString &path, const QString &text) {
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    return false;
  }
  const QByteArray bytes = text.toUtf8();
  return file.write(bytes) == bytes.size();
}

#ifndef Q_OS_WIN
QString unixHelperScript() {
  return QStringLiteral("#!/bin/sh\n"
                        "pid=$1\n"
                        "dst=$2\n"
                        "i=0\n"
                        "while kill -0 \"$pid\" 2>/dev/null; do\n"
                        "  i=$((i + 1))\n"
                        "  if [ \"$i\" -gt 900 ]; then\n"
                        "    exit 1\n"
                        "  fi\n"
                        "  sleep 0.2\n"
                        "done\n"
                        "rm -f -- \"$0\"\n"
                        "exec \"$dst\"\n");
}
#endif

#ifdef Q_OS_WIN
QString windowsHelperScript() {
  return QStringLiteral(
      "param(\n"
      "  [Parameter(Mandatory = $true)][int]$ProcessId,\n"
      "  [Parameter(Mandatory = $true)][string]$Source,\n"
      "  [Parameter(Mandatory = $true)][string]$Destination\n"
      ")\n"
      "$deadline = (Get-Date).AddSeconds(180)\n"
      "while ((Get-Date) -lt $deadline) {\n"
      "  if (-not (Get-Process -Id $ProcessId -ErrorAction SilentlyContinue)) "
      "{ break }\n"
      "  Start-Sleep -Milliseconds 200\n"
      "}\n"
      "if (Get-Process -Id $ProcessId -ErrorAction SilentlyContinue) { exit 1 "
      "}\n"
      "Move-Item -LiteralPath $Source -Destination $Destination -Force\n"
      "Start-Process -FilePath $Destination\n"
      "Remove-Item -LiteralPath $PSCommandPath -Force\n");
}
#endif

} // namespace

UpdateClient::UpdateClient(QObject *parent) : QObject(parent) {
  nam_ = new QNetworkAccessManager(this);
}

bool UpdateClient::busy() const { return phase_ != Phase::Idle; }

bool UpdateClient::supportedSystem() const {
  return !releaseAssetName().isEmpty();
}

bool UpdateClient::canReplaceInstall() const {
  if (releaseAssetName().isEmpty()) {
    return false;
  }
  const QFileInfo dir(QFileInfo(targetPath()).absolutePath());
  return dir.isDir() && dir.isWritable();
}

QString UpdateClient::installPath() const { return targetPath(); }

void UpdateClient::discard() {
  if (!stagedPath_.isEmpty()) {
    QFile::remove(stagedPath_);
    stagedPath_.clear();
  }
}

void UpdateClient::cancel() {
  canceling_ = true;
  if (reply_ != nullptr) {
    reply_->abort();
    return;
  }
  if (phase_ != Phase::Idle) {
    fail(QStringLiteral("Download canceled."), true);
  }
}

void UpdateClient::fail(const QString &message, bool canceled) {
  UpdateResult result;
  result.canceled = canceled;
  result.message = message;
  result.version = pendingVersion_;
  const Phase phase = phase_;
  phase_ = Phase::Idle;
  reply_ = nullptr;
  if (phase == Phase::Download) {
    discard();
    expectedHash_.clear();
  }
  if (phase == Phase::Check) {
    emit checkFinished(result);
  } else if (phase == Phase::Download) {
    emit downloadFinished(result);
  }
}

void UpdateClient::fetch(const QUrl &url, bool head, int hops,
                         std::function<void(QNetworkReply *)> ok) {
  if (canceling_ || phase_ == Phase::Idle) {
    if (canceling_ && phase_ != Phase::Idle) {
      fail(QStringLiteral("Download canceled."), true);
    }
    return;
  }
  if (hops > 5) {
    fail(QStringLiteral("The update server redirected too many times."), false);
    return;
  }
  if (url.scheme() != QLatin1String("https")) {
    fail(QStringLiteral("Refused a download that was not HTTPS."), false);
    return;
  }

  QNetworkRequest req(url);
  req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                   QNetworkRequest::ManualRedirectPolicy);
  req.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                   QNetworkRequest::AlwaysNetwork);
  req.setHeader(QNetworkRequest::UserAgentHeader,
                QStringLiteral("ErgoTime/") + ergotimeVersion());
  req.setTransferTimeout(head ? 30000 : 180000);
  QNetworkReply *reply = head ? nam_->head(req) : nam_->get(req);
  reply_ = reply;
  if (!head) {
    connect(reply, &QNetworkReply::downloadProgress, this,
            [this](qint64 got, qint64 total) {
              const qint64 limit =
                  fetchingSums_ ? kMaxChecksumBytes : kMaxAssetBytes;
              if (got > limit || total > limit) {
                tooLarge_ = true;
                if (reply_ != nullptr) {
                  reply_->abort();
                }
                return;
              }
              emit downloadProgress(got, total);
            });
  }
  connect(
      reply, &QNetworkReply::finished, this,
      [this, reply, head, hops, ok = std::move(ok)]() mutable {
        if (reply_ == reply) {
          reply_ = nullptr;
        }
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QUrl redir =
            reply->attribute(QNetworkRequest::RedirectionTargetAttribute)
                .toUrl();
        if (!redir.isEmpty() && redir.isRelative()) {
          redir = reply->url().resolved(redir);
        }
        const bool redirect = status == 301 || status == 302 || status == 303 ||
                              status == 307 || status == 308;
        if (redirect && redir.isValid()) {
          const bool nextHead = head && status != 303;
          reply->deleteLater();
          fetch(redir, nextHead, hops + 1, std::move(ok));
          return;
        }
        if (status >= 400) {
          const bool sums = fetchingSums_;
          reply->deleteLater();
          if (status == 404 && sums) {
            fail(QStringLiteral("This release does not publish a "
                                "checksum, so it was not installed."),
                 false);
          } else if (status == 404) {
            fail(QStringLiteral("The release file was not found."), false);
          } else {
            fail(QStringLiteral("The update server returned HTTP %1.")
                     .arg(status),
                 false);
          }
          return;
        }
        if (reply->error() == QNetworkReply::OperationCanceledError) {
          reply->deleteLater();
          if (tooLarge_) {
            fail(fetchingSums_
                     ? QStringLiteral("The checksum file is too large.")
                     : QStringLiteral("The download was larger than 64 MB. It "
                                      "was not installed."),
                 false);
          } else {
            fail(canceling_ ? QStringLiteral("Download canceled.")
                            : QStringLiteral("The download stopped before it "
                                             "finished."),
                 canceling_);
          }
          return;
        }
        if (reply->error() != QNetworkReply::NoError) {
          const QString msg = reply->errorString();
          reply->deleteLater();
          fail(msg, false);
          return;
        }
        ok(reply);
        reply->deleteLater();
      });
}

void UpdateClient::checkLatest() {
  if (phase_ != Phase::Idle) {
    return;
  }
  canceling_ = false;
  tooLarge_ = false;
  fetchingSums_ = false;
  pendingVersion_.clear();
  phase_ = Phase::Check;
  fetch(QUrl(kReleases + QStringLiteral("/latest")), true, 0,
        [this](QNetworkReply *reply) { gotLatest(reply); });
}

void UpdateClient::gotLatest(QNetworkReply *reply) {
  const QRegularExpression tagRe(
      QStringLiteral("/releases/tag/v([0-9]+\\.[0-9]+\\.[0-9]+)/?$"));
  const QRegularExpressionMatch match = tagRe.match(reply->url().path());
  if (!match.hasMatch()) {
    fail(QStringLiteral("Could not read the latest release version."), false);
    return;
  }
  const QString latest = match.captured(1);
  const auto current = parseVersion(ergotimeVersion());
  const auto remote = parseVersion(latest);
  if (!current.has_value() || !remote.has_value()) {
    fail(QStringLiteral("Could not compare this build with %1.").arg(latest),
         false);
    return;
  }
  UpdateResult result;
  result.ok = true;
  result.version = latest;
  result.newer = compareVersion(*remote, *current) > 0;
  result.message =
      result.newer
          ? QStringLiteral("ErgoTime %1 is available.").arg(latest)
          : QStringLiteral("ErgoTime %1 is up to date.").arg(ergotimeVersion());
  phase_ = Phase::Idle;
  emit checkFinished(result);
}

void UpdateClient::download(const QString &version) {
  if (phase_ != Phase::Idle) {
    return;
  }
  const QString asset = releaseAssetName();
  if (asset.isEmpty()) {
    phase_ = Phase::Download;
    fail(QStringLiteral("There is no release build for this system."), false);
    return;
  }
  if (!canReplaceInstall()) {
    phase_ = Phase::Download;
    fail(QStringLiteral("ErgoTime cannot replace %1.").arg(targetPath()),
         false);
    return;
  }
  canceling_ = false;
  tooLarge_ = false;
  fetchingSums_ = true;
  pendingVersion_ = version;
  expectedHash_.clear();
  discard();
  phase_ = Phase::Download;
  const QUrl url(kReleases + QStringLiteral("/download/v") + version +
                 QStringLiteral("/SHA256SUMS"));
  fetch(url, false, 0, [this](QNetworkReply *reply) { gotChecksums(reply); });
}

void UpdateClient::gotChecksums(QNetworkReply *reply) {
  const QByteArray body = reply->readAll();
  if (body.size() > kMaxChecksumBytes) {
    tooLarge_ = true;
    fail(QStringLiteral("The checksum file is too large."), false);
    return;
  }
  const QString asset = releaseAssetName();
  expectedHash_ = checksumFor(body, asset);
  if (expectedHash_.size() != 64) {
    fail(QStringLiteral("This release has no published checksum for %1. It "
                        "was not installed.")
             .arg(asset),
         false);
    return;
  }
  fetchingSums_ = false;
  tooLarge_ = false;
  const QUrl url(kReleases + QStringLiteral("/download/v") + pendingVersion_ +
                 QLatin1Char('/') + asset);
  fetch(url, false, 0, [this](QNetworkReply *reply) { gotAsset(reply); });
}

void UpdateClient::gotAsset(QNetworkReply *reply) {
  const QByteArray body = reply->readAll();
  if (body.size() > kMaxAssetBytes || body.isEmpty()) {
    fail(QStringLiteral("The download was empty or larger than 64 MB. It was "
                        "not installed."),
         false);
    return;
  }
  const QString got =
      QString::fromLatin1(
          QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex())
          .toLower();
  if (got != expectedHash_) {
    fail(QStringLiteral("The download did not match the published checksum. "
                        "It was not installed."),
         false);
    return;
  }
  const QString path = stagedBeside(targetPath());
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    fail(QStringLiteral("Could not write %1.").arg(path), false);
    return;
  }
  if (file.write(body) != body.size()) {
    file.remove();
    fail(QStringLiteral("Could not write %1.").arg(path), false);
    return;
  }
  file.close();
  file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                      QFileDevice::ExeOwner | QFileDevice::ReadGroup |
                      QFileDevice::ExeGroup | QFileDevice::ReadOther |
                      QFileDevice::ExeOther);
  stagedPath_ = path;
  expectedHash_.clear();
  UpdateResult result;
  result.ok = true;
  result.newer = true;
  result.version = pendingVersion_;
  result.stagedPath = path;
  result.message = QStringLiteral("ErgoTime %1 is ready.").arg(pendingVersion_);
  phase_ = Phase::Idle;
  emit downloadFinished(result);
}

bool UpdateClient::commitForRestart(QString *error) {
  const auto setError = [error](const QString &text) {
    if (error != nullptr) {
      *error = text;
    }
  };
  if (stagedPath_.isEmpty() || !QFileInfo::exists(stagedPath_)) {
    setError(QStringLiteral("The downloaded update is missing."));
    return false;
  }
  const QString target = targetPath();
  const QString launch = launchPath();
  const qint64 pid = QCoreApplication::applicationPid();
  const QString helperPath =
      QDir(QDir::tempPath())
          .filePath(QStringLiteral("ergotime-update-%1.%2")
                        .arg(pid)
#ifdef Q_OS_WIN
                        .arg(QStringLiteral("ps1"))
#else
                        .arg(QStringLiteral("sh"))
#endif
          );

#ifdef Q_OS_WIN
  if (!writeTextFile(helperPath, windowsHelperScript())) {
    setError(QStringLiteral("Could not write the update helper."));
    return false;
  }
  const QStringList args{QStringLiteral("-NoProfile"),
                         QStringLiteral("-WindowStyle"),
                         QStringLiteral("Hidden"),
                         QStringLiteral("-ExecutionPolicy"),
                         QStringLiteral("Bypass"),
                         QStringLiteral("-File"),
                         helperPath,
                         QString::number(pid),
                         stagedPath_,
                         target};
  if (!QProcess::startDetached(QStringLiteral("powershell.exe"), args)) {
    setError(
        QStringLiteral("Could not start the helper that relaunches ErgoTime."));
    return false;
  }
  stagedPath_.clear();
  return true;
#else
  QFile::setPermissions(stagedPath_,
                        QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                            QFileDevice::ExeOwner | QFileDevice::ReadGroup |
                            QFileDevice::ExeGroup | QFileDevice::ReadOther |
                            QFileDevice::ExeOther);
  // rename(2) replaces the destination. The running process keeps the old
  // inode, so the new file can be written before this process exits.
  const QByteArray from = QFile::encodeName(stagedPath_);
  const QByteArray to = QFile::encodeName(target);
  if (::rename(from.constData(), to.constData()) != 0) {
    setError(QStringLiteral("Could not replace %1.").arg(target));
    return false;
  }
  stagedPath_.clear();
  if (!writeTextFile(helperPath, unixHelperScript())) {
    setError(QStringLiteral("ErgoTime %1 is installed at %2. Quit and start "
                            "it again.")
                 .arg(pendingVersion_, launch));
    return false;
  }
  const QStringList args{helperPath, QString::number(pid), launch};
  if (!QProcess::startDetached(QStringLiteral("/bin/sh"), args)) {
    setError(QStringLiteral("ErgoTime %1 is installed at %2. Quit and start "
                            "it again.")
                 .arg(pendingVersion_, launch));
    return false;
  }
  return true;
#endif
}
