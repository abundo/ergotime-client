#pragma once

#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

class QNetworkReply;

// Result of a GitHub release check or a verified download. version is X.Y.Z
// with no leading v. stagedPath is set only after the file matches SHA256SUMS.
struct UpdateResult {
  bool ok = false;
  bool newer = false;
  bool canceled = false;
  QString version;
  QString message;
  QString stagedPath;
};

// Fetches abundo/ergotime-client release assets. This is not the sync
// protocol. The window calls it and draws the dialogs.
class UpdateClient : public QObject {
  Q_OBJECT
public:
  explicit UpdateClient(QObject *parent = nullptr);

  bool busy() const;
  // False on a CPU that has no published release asset.
  bool supportedSystem() const;
  // False when this CPU has no published asset, or the install directory
  // cannot be written. installPath is the file that would be replaced.
  bool canReplaceInstall() const;
  QString installPath() const;

  void checkLatest();
  void download(const QString &version);
  void cancel();
  void discard();
  // On Linux and macOS the new file is already in place when this returns
  // true. On Windows the helper replaces the running executable after exit.
  bool commitForRestart(QString *error);

signals:
  void checkFinished(UpdateResult result);
  void downloadFinished(UpdateResult result);
  void downloadProgress(qint64 received, qint64 total);

private:
  enum class Phase { Idle, Check, Download };

  void fail(const QString &message, bool canceled);
  void fetch(const QUrl &url, bool head, int hops,
             std::function<void(QNetworkReply *)> ok);
  void gotLatest(QNetworkReply *reply);
  void gotChecksums(QNetworkReply *reply);
  void gotAsset(QNetworkReply *reply);

  class QNetworkAccessManager *nam_ = nullptr;
  class QNetworkReply *reply_ = nullptr;
  Phase phase_ = Phase::Idle;
  bool canceling_ = false;
  bool tooLarge_ = false;
  bool fetchingSums_ = false;
  QString pendingVersion_;
  QString expectedHash_;
  QString stagedPath_;
};
