#pragma once

#include "settings.hpp"
#include "store.hpp"
#include "sync.hpp"
#include "tracker.hpp"
#include "update.hpp"

#include <QDate>
#include <QMainWindow>
#include <QSystemTrayIcon>

#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class QCheckBox;
class QDateEdit;
class QDateTimeEdit;
class QLabel;
class QListWidget;
class QMenu;
class QProgressDialog;
class QPushButton;
class QSplitter;
class QTableWidget;
class SessionEvents;

// Sends Qt log messages to the log pane. Call once, before the first qInfo.
void installLogSink();

class MainWindow : public QMainWindow {
  Q_OBJECT
public:
  MainWindow(Settings &settings, Store &store, Engine &engine, Tracker &tracker,
             QWidget *parent = nullptr);
  ~MainWindow() override;

  void syncNow();
  void syncCatalogNow();
  void startProject(qint64 id);
  void quitApp();
  void spawn(std::function<void()> fn);
  void joinWorkers();

protected:
  void closeEvent(QCloseEvent *event) override;

private:
  void buildUi();
  void refreshAppearance();
  void refreshCatalog();
  // commentsFrom supplies the cell text. Otherwise a running report keeps
  // the text already on screen.
  void fillCommentTable(qint64 customerId, qint64 anchorId,
                        const Report *commentsFrom = nullptr);
  void applyEditedRunningReport(const Report &saved);
  void reassignRunningCustomer(qint64 customerId);
  void selectCustomer(qint64 customerId);
  void pushDraft();
  void beginTracking();
  void applyStartAdjustment();
  // Started follows startDateBaseline_ until the user picks another day.
  // A different day asks before it is kept. Time edits do not ask.
  void confirmStartDateChange();
  void refreshReports();
  void refreshSyncStatus();
  // One dialog per flagged report. Not now is remembered until the conflict
  // is gone. A sync that finishes while a dialog is open is offered after it.
  void offerConflicts();
  void beginUpdateCheck(bool interactive);
  void onUpdateChecked(UpdateResult result);
  void onUpdateDownloaded(UpdateResult result);
  void closeUpdateProgress();
  void rebuildTray();
  void saveLayout();
  // OS shutdown, logout, or suspend. Saves the running report. When auto
  // sync is on, tries one sync and gives up after a few seconds.
  void endForOs();
  void appendLogLine(const QString &time, const QString &level,
                     const QString &text);
  void copyLogSelection();
  void setTrackerState(TrackerState state);
  qint64 selectedId(QListWidget *list) const;
  QDate selectedDay() const;

  Settings &settings_;
  Store &store_;
  Engine &engine_;
  Tracker &tracker_;
  UpdateClient *update_ = nullptr;

  QSplitter *splitter_ = nullptr;
  QSplitter *trackSplitter_ = nullptr;
  QSplitter *logSplitter_ = nullptr;
  QListWidget *customers_ = nullptr;
  QPushButton *startBtn_ = nullptr;
  QPushButton *stopBtn_ = nullptr;
  QDateTimeEdit *startEdit_ = nullptr;
  QTableWidget *comment_ = nullptr;
  QLabel *stateLabel_ = nullptr;
  QLabel *lengthLabel_ = nullptr;
  QLabel *idleLabel_ = nullptr;
  QTableWidget *table_ = nullptr;
  QTableWidget *logTable_ = nullptr;
  QCheckBox *logAutoscroll_ = nullptr;
  QPushButton *logClear_ = nullptr;
  QCheckBox *autoSync_ = nullptr;
  QDateEdit *dateEdit_ = nullptr;
  QLabel *weekday_ = nullptr;

  QSystemTrayIcon *tray_ = nullptr;
  QMenu *trayMenu_ = nullptr;
  QProgressDialog *updateProgress_ = nullptr;

  std::mutex workersMu_;
  std::vector<std::thread> workers_;
  SessionEvents *session_ = nullptr;
  bool quitting_ = false;
  bool osEnding_ = false;
  bool listsLocked_ = false;
  bool customerPickGuard_ = false;
  qint64 lockedCust_ = 0;
  qint64 lockedProj_ = 0;
  bool commentEdit_ = false;
  // True once the user edits the start field while tracking is inactive.
  // Until then the field follows the clock and Start uses the current second.
  bool startTimeEdited_ = false;
  QDate startDateBaseline_;
  bool dateConfirmOpen_ = false;
  QString lastSyncLine_;
  bool offeringConflicts_ = false;
  bool startupUpdateQueued_ = false;
  bool updateInteractive_ = false;
  bool offerConflictsAgain_ = false;
  std::vector<qint64> conflictLater_;
};
