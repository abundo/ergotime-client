#pragma once

#include "settings.hpp"
#include "store.hpp"

#include <QObject>
#include <QString>

#include <atomic>
#include <mutex>
#include <optional>
#include <thread>

struct SyncResult {
  bool ok = false;
  QString message;
  int unsyncedLeft = 0;
  int conflictsLeft = 0;
  int pushedCreates = 0;
  int pushedUpdates = 0;
  int pushedDeletes = 0;
  int pulled = 0;
  int conflicts = 0;
  int linkedOrphans = 0;
  bool skipped = false;
};

class Engine : public QObject {
  Q_OBJECT
public:
  Engine(Store &store, Settings &settings, QObject *parent = nullptr);
  ~Engine() override;

  void startPeriodic();
  void stopPeriodic();
  void restartPeriodic();

  SyncResult sync();
  // The server row kept for a conflict. Loads it when this computer has not
  // stored one yet, and remembers it for the choice dialog.
  std::optional<Report> loadConflictCopy(const Report &local);
  // Best-effort sync used when the computer is shutting down. The wait is
  // capped so logout is not held for a full network timeout.
  SyncResult syncForShutdown();
  SyncResult syncCatalog();

signals:
  void finished(SyncResult result);

private:
  void pullCatalog();
  struct PushStats {
    int creates = 0;
    int updates = 0;
    int deletes = 0;
    int failed = 0;
    QString error;
  };
  struct PullStats {
    int pulled = 0;
    int conflicts = 0;
    int linked = 0;
    int repaired = 0;
  };
  SyncResult runSync(int timeoutMs);
  int requestTimeoutMs() const;
  PushStats pushOps();
  PullStats pullReports();
  PullStats repairKnownReports();
  // maxPages caps a repair walk. Zero means keep going until the server
  // runs out of rows.
  PullStats pullFrom(qint64 afterSeq, bool repair, int maxPages);
  Report serverReport(const Report &local) const;

  Store &store_;
  Settings &settings_;
  std::mutex syncMu_;
  std::mutex lifeMu_;
  std::thread periodic_;
  std::atomic<bool> stop_{false};
  int failStreak_ = 0;
  int timeoutOverride_ = 0;
};
