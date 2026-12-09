#include "mainwindow.hpp"

#include "appearance.hpp"
#include "dialogs.hpp"
#include "session.hpp"
#include "ui_mainwindow.h"
#include "version.hpp"

#include <QAction>
#include <QApplication>
#include <QCalendarWidget>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateEdit>
#include <QDateTimeEdit>
#include <QDebug>
#include <QFontDatabase>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QProgressDialog>
#include <QPushButton>
#include <QScrollBar>
#include <QSessionManager>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QThread>
#include <QTimeZone>
#include <QTimer>

#include <algorithm>
#include <cstdlib>
#include <thread>

namespace {

QIcon stateIcon(TrackerState state) {
  QColor color = QColor(QStringLiteral("#9aa0a6"));
  if (state == TrackerState::Active) {
    color = QColor(QStringLiteral("#1e8e3e"));
  } else if (state == TrackerState::Idle) {
    color = QColor(QStringLiteral("#f9ab00"));
  }
  QPixmap pix(32, 32);
  pix.fill(Qt::transparent);
  QPainter p(&pix);
  p.setRenderHint(QPainter::Antialiasing);
  p.setBrush(color);
  p.setPen(Qt::NoPen);
  p.drawEllipse(2, 2, 28, 28);
  return QIcon(pix);
}

void addItem(QListWidget *list, const QString &text, qint64 id) {
  auto *item = new QListWidgetItem(text);
  item->setData(Qt::UserRole, static_cast<qlonglong>(id));
  list->addItem(item);
}

qint64 itemId(QListWidgetItem *item) {
  if (!item) {
    return 0;
  }
  return item->data(Qt::UserRole).toLongLong();
}

QDateTime wholeSecond(QDateTime t) {
  if (!t.isValid()) {
    return {};
  }
  const QTime time = t.time();
  t.setTime(QTime(time.hour(), time.minute(), time.second()));
  return t;
}

constexpr int kMaxLogLines = 500;

QString logLevelName(QtMsgType type) {
  switch (type) {
  case QtDebugMsg:
    return QStringLiteral("DEBUG");
  case QtInfoMsg:
    return QStringLiteral("INFO");
  case QtWarningMsg:
    return QStringLiteral("WARNING");
  case QtCriticalMsg:
    return QStringLiteral("CRITICAL");
  case QtFatalMsg:
    return QStringLiteral("FATAL");
  }
  return QStringLiteral("INFO");
}

QString flattenLogText(QString text) {
  text.replace(QLatin1Char('\r'), QLatin1Char(' '));
  text.replace(QLatin1Char('\n'), QLatin1Char(' '));
  return text;
}

// Queues log lines onto the GUI thread. Worker threads (sync) also call qInfo.
class LogSink : public QObject {
public:
  static LogSink *instance() {
    static auto *sink = new LogSink(QCoreApplication::instance());
    return sink;
  }

  void post(const QString &time, const QString &level, const QString &text) {
    QTimer::singleShot(0, this, [this, time, level, text]() {
      if (!consumer_) {
        pending_.append(Pending{time, level, text});
        while (pending_.size() > kMaxLogLines) {
          pending_.removeFirst();
        }
        return;
      }
      consumer_(time, level, text);
    });
  }

  void setConsumer(
      std::function<void(const QString &, const QString &, const QString &)>
          fn) {
    consumer_ = std::move(fn);
    if (!consumer_) {
      return;
    }
    const QList<Pending> queued = pending_;
    pending_.clear();
    for (const Pending &line : queued) {
      consumer_(line.time, line.level, line.text);
    }
  }

private:
  explicit LogSink(QObject *parent) : QObject(parent) {}

  struct Pending {
    QString time;
    QString level;
    QString text;
  };

  std::function<void(const QString &, const QString &, const QString &)>
      consumer_;
  QList<Pending> pending_;
};

QtMessageHandler previousLogHandler = nullptr;

void ergotimeMessageHandler(QtMsgType type, const QMessageLogContext &context,
                            const QString &msg) {
  if (previousLogHandler) {
    previousLogHandler(type, context, msg);
  }
  const QDateTime now = QDateTime::currentDateTime();
  const QString time =
      now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODateWithMs);
  LogSink::instance()->post(time, logLevelName(type), msg);
}

} // namespace

void installLogSink() {
  LogSink::instance();
  previousLogHandler = qInstallMessageHandler(ergotimeMessageHandler);
}

MainWindow::MainWindow(Settings &settings, Store &store, Engine &engine,
                       Tracker &tracker, QWidget *parent)
    : QMainWindow(parent), settings_(settings), store_(store), engine_(engine),
      tracker_(tracker) {
  update_ = new UpdateClient(this);
  connect(update_, &UpdateClient::checkFinished, this,
          &MainWindow::onUpdateChecked);
  connect(update_, &UpdateClient::downloadFinished, this,
          &MainWindow::onUpdateDownloaded);
  connect(update_, &UpdateClient::downloadProgress, this,
          [this](qint64 got, qint64 total) {
            if (updateProgress_ == nullptr) {
              return;
            }
            if (total <= 0) {
              updateProgress_->setRange(0, 0);
              return;
            }
            updateProgress_->setRange(0, 1000);
            const qint64 scaled = (got * 1000) / total;
            updateProgress_->setValue(scaled > 1000 ? 1000
                                                    : static_cast<int>(scaled));
          });
  setWindowIcon(stateIcon(TrackerState::Inactive));
  buildUi();

  connect(&tracker_, &Tracker::stateChanged, this,
          [this](TrackerState s) { setTrackerState(s); });
  connect(&tracker_, &Tracker::statusChanged, this, [this](const Status &st) {
    lengthLabel_->setText(
        QStringLiteral("Duration: %1").arg(formatDurationHms(st.lengthMs)));
    idleLabel_->setText(
        QStringLiteral("Idle: %1").arg(formatDurationHms(st.idleMs)));
  });
  connect(&tracker_, &Tracker::reportSaved, this, [this](const Report &) {
    if (osEnding_) {
      return;
    }
    refreshReports();
    if (settings_.get().autoSync) {
      syncNow();
    }
  });
  connect(&tracker_, &Tracker::errorOccurred, this,
          [this](const QString &msg) { qWarning() << msg; });
  connect(&engine_, &Engine::finished, this, [this](const SyncResult &) {
    refreshSyncStatus();
    // A running report is saved every minute and may sync then. Rebuilding
    // the customer list and comment table would drop the comment being typed
    // and make Qt commit an editor whose row is already gone.
    if (!listsLocked_) {
      refreshCatalog();
    }
    refreshReports();
    offerConflicts();
  });

  const Config cfg = settings_.get();
  if (!cfg.windowGeometry.isEmpty()) {
    restoreGeometry(cfg.windowGeometry);
  }
  if (!cfg.splitterState.isEmpty()) {
    splitter_->restoreState(cfg.splitterState);
  }
  if (!cfg.trackSplitterState.isEmpty()) {
    trackSplitter_->restoreState(cfg.trackSplitterState);
  }
  if (!cfg.logSplitterState.isEmpty()) {
    logSplitter_->restoreState(cfg.logSplitterState);
  }
  refreshCatalog();
  dateEdit_->setDate(QDate::currentDate());
  refreshSyncStatus();
  setTrackerState(TrackerState::Inactive);
  session_ = new SessionEvents(this);
  connect(
      session_, &SessionEvents::ending, this, [this] { endForOs(); },
      Qt::DirectConnection);
  connect(
      qApp, &QGuiApplication::commitDataRequest, this,
      [this](QSessionManager &manager) {
        manager.setRestartHint(QSessionManager::RestartNever);
        endForOs();
      },
      Qt::DirectConnection);
  show();
  engine_.startPeriodic();
  if (cfg.autoSync) {
    syncNow();
  }
  QTimer::singleShot(0, this, [this] { offerConflicts(); });
}

MainWindow::~MainWindow() {
  LogSink::instance()->setConsumer({});
  joinWorkers();
}

void MainWindow::spawn(std::function<void()> fn) {
  std::lock_guard lock(workersMu_);
  std::vector<std::thread> live;
  for (auto &t : workers_) {
    if (t.joinable()) {
      live.push_back(std::move(t));
    }
  }
  workers_.swap(live);
  workers_.emplace_back(std::move(fn));
}

void MainWindow::joinWorkers() {
  std::vector<std::thread> local;
  {
    std::lock_guard lock(workersMu_);
    local.swap(workers_);
  }
  for (auto &t : local) {
    if (t.joinable()) {
      t.join();
    }
  }
}

void MainWindow::buildUi() {
  Ui::MainWindow form;
  form.setupUi(this);
  // The .ui geometry marks the window as already placed. Clear that so the
  // window manager places a first run. A saved geometry is restored after
  // this returns.
  resize(820, 700);
  setAttribute(Qt::WA_Moved, false);
  setWindowTitle(QStringLiteral("ErgoTime %1").arg(ergotimeVersion()));

  splitter_ = form.splitter;
  trackSplitter_ = form.trackSplitter;
  logSplitter_ = form.logSplitter;
  splitter_->setStretchFactor(0, 1);
  splitter_->setStretchFactor(1, 2);
  logSplitter_->setStretchFactor(0, 3);
  logSplitter_->setStretchFactor(1, 1);
  logSplitter_->setSizes({320, 160});
  trackSplitter_->setStretchFactor(0, 1);
  trackSplitter_->setStretchFactor(1, 2);
  customers_ = form.customers;
  startBtn_ = form.startButton;
  stopBtn_ = form.stopButton;
  startEdit_ = form.startEdit;
  comment_ = form.commentTable;
  stateLabel_ = form.stateLabel;
  lengthLabel_ = form.lengthLabel;
  idleLabel_ = form.idleLabel;
  table_ = form.reportsTable;
  logTable_ = form.logTable;
  logAutoscroll_ = form.logAutoscroll;
  logClear_ = form.logClear;
  autoSync_ = form.autoSync;
  dateEdit_ = form.dateEdit;
  weekday_ = form.weekdayLabel;
  autoSync_->setChecked(settings_.get().autoSync);
  startEdit_->setDateTime(QDateTime::currentDateTime());
  startDateBaseline_ = startEdit_->date();
  configureProjectCommentTable(comment_);
  for (int col = 0; col < 6; ++col) {
    table_->horizontalHeader()->setSectionResizeMode(
        col, QHeaderView::ResizeToContents);
  }
  table_->horizontalHeader()->setSectionResizeMode(6, QHeaderView::Stretch);
  logTable_->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  logTable_->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::ResizeToContents);
  logTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
  logTable_->verticalHeader()->setSectionResizeMode(
      QHeaderView::ResizeToContents);
  refreshAppearance();
  auto *copyLog = new QShortcut(QKeySequence::Copy, logTable_);
  copyLog->setContext(Qt::WidgetWithChildrenShortcut);
  connect(copyLog, &QShortcut::activated, this, &MainWindow::copyLogSelection);
  connect(logClear_, &QPushButton::clicked, this,
          [this] { logTable_->setRowCount(0); });
  LogSink::instance()->setConsumer(
      [this](const QString &time, const QString &level, const QString &text) {
        appendLogLine(time, level, text);
      });

  connect(form.actionSyncNow, &QAction::triggered, this, &MainWindow::syncNow);
  connect(form.actionQuit, &QAction::triggered, this, &MainWindow::quitApp);
  connect(form.actionSettings, &QAction::triggered, this, [this] {
    auto updated =
        showSettingsDialog(this, settings_.get(), [this](const Config &draft) {
          applyAppearance(draft);
          refreshAppearance();
        });
    if (!updated) {
      return;
    }
    try {
      settings_.update(*updated);
    } catch (const std::exception &ex) {
      QMessageBox::critical(this, QStringLiteral("Settings"),
                            QString::fromUtf8(ex.what()));
      return;
    }
    applyAppearance(*updated);
    refreshAppearance();
    tracker_.setIdleTimeoutMs(updated->idleTimeoutMs());
    engine_.restartPeriodic();
    qInfo() << "Settings saved";
  });
  connect(form.actionCheckUpdates, &QAction::triggered, this,
          [this] { beginUpdateCheck(true); });
  connect(form.actionAbout, &QAction::triggered, this, [this] {
    QMessageBox::about(
        this, QStringLiteral("About ErgoTime"),
        QStringLiteral(
            "<h3>ErgoTime %1</h3><p>Desktop time tracker with offline "
            "support and server sync.</p>"
            "<p>C++ / Qt 6 client. License: GPLv3</p>")
            .arg(ergotimeVersion()));
  });
  connect(form.actionAboutQt, &QAction::triggered, qApp,
          &QApplication::aboutQt);

  tray_ = new QSystemTrayIcon(stateIcon(TrackerState::Inactive), this);
  tray_->setToolTip(windowTitle());
  trayMenu_ = new QMenu(this);
  tray_->setContextMenu(trayMenu_);
  tray_->show();
  connect(tray_, &QSystemTrayIcon::activated, this,
          [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::Trigger ||
                reason == QSystemTrayIcon::DoubleClick) {
              show();
              raise();
              activateWindow();
            }
          });

  connect(customers_, &QListWidget::currentRowChanged, this, [this](int) {
    if (customerPickGuard_) {
      return;
    }
    const qint64 id = selectedId(customers_);
    if (!listsLocked_) {
      fillCommentTable(id, 0);
      return;
    }
    if (id == lockedCust_) {
      return;
    }
    if (id <= 0) {
      selectCustomer(lockedCust_);
      return;
    }
    reassignRunningCustomer(id);
  });
  connect(startBtn_, &QPushButton::clicked, this, [this] { beginTracking(); });
  connect(startEdit_, &QDateTimeEdit::dateTimeChanged, this, [this] {
    if (tracker_.state() != TrackerState::Active) {
      startTimeEdited_ = true;
    }
  });
  connect(startEdit_, &QDateTimeEdit::editingFinished, this, [this] {
    if (dateConfirmOpen_) {
      return;
    }
    confirmStartDateChange();
    applyStartAdjustment();
  });
  auto *startClock = new QTimer(this);
  startClock->setInterval(1000);
  connect(startClock, &QTimer::timeout, this, [this] {
    if (tracker_.state() == TrackerState::Active || startTimeEdited_ ||
        startEdit_->hasFocus()) {
      return;
    }
    if (auto *cal = startEdit_->calendarWidget(); cal && cal->isVisible()) {
      return;
    }
    const QSignalBlocker block(startEdit_);
    startEdit_->setDateTime(QDateTime::currentDateTime());
    startDateBaseline_ = startEdit_->date();
  });
  startClock->start();
  connect(stopBtn_, &QPushButton::clicked, this, [this] {
    commitOpenCommentEditor(comment_);
    pushDraft();
    tracker_.stop();
  });
  connect(form.syncCatalogButton, &QPushButton::clicked, this,
          &MainWindow::syncCatalogNow);
  connect(form.syncReportsButton, &QPushButton::clicked, this,
          &MainWindow::syncNow);
  connect(autoSync_, &QCheckBox::toggled, this, [this](bool on) {
    Config cfg = settings_.get();
    if (cfg.autoSync == on) {
      return;
    }
    cfg.autoSync = on;
    try {
      settings_.update(cfg);
    } catch (const std::exception &ex) {
      qWarning() << ex.what();
      return;
    }
    if (on) {
      syncNow();
    }
  });
  connect(form.prevDayButton, &QPushButton::clicked, this,
          [this] { dateEdit_->setDate(dateEdit_->date().addDays(-1)); });
  connect(form.todayButton, &QPushButton::clicked, this,
          [this] { dateEdit_->setDate(QDate::currentDate()); });
  connect(form.nextDayButton, &QPushButton::clicked, this,
          [this] { dateEdit_->setDate(dateEdit_->date().addDays(1)); });
  connect(dateEdit_, &QDateEdit::dateChanged, this, [this](const QDate &day) {
    weekday_->setText(QLocale().dayName(day.dayOfWeek()));
    refreshReports();
  });
  connect(form.createButton, &QPushButton::clicked, this, [this] {
    // Start from the customer on screen. The combo's first row is whichever
    // name sorts first, which is often a different customer.
    Report hint;
    if (tracker_.state() == TrackerState::Active && lockedCust_ > 0) {
      hint.customerId = lockedCust_;
    } else {
      hint.customerId = selectedId(customers_);
    }
    const int row = comment_->currentRow();
    if (row >= 0 && comment_->item(row, 0)) {
      hint.projectId = comment_->item(row, 0)->data(Qt::UserRole).toLongLong();
    }
    if (showReportDialog(this, store_, &hint, selectedDay())) {
      refreshReports();
      if (settings_.get().autoSync) {
        syncNow();
      }
    }
  });
  auto editCurrent = [this] {
    const auto *item = table_->item(table_->currentRow(), 0);
    if (!item) {
      return;
    }
    const qint64 id = item->data(Qt::UserRole).toLongLong();
    if (id <= 0) {
      return;
    }
    try {
      auto report = store_.getReport(id);
      if (!report) {
        return;
      }
      if (showReportDialog(this, store_, &*report, selectedDay())) {
        if (const Report *running = tracker_.report();
            running && running->id == id) {
          auto saved = store_.getReport(id);
          if (!saved || saved->deleted) {
            tracker_.abandon();
          } else {
            applyEditedRunningReport(*saved);
          }
        }
        refreshReports();
        if (settings_.get().autoSync) {
          syncNow();
        }
      }
    } catch (const std::exception &ex) {
      QMessageBox::critical(this, QStringLiteral("Edit report"),
                            QString::fromUtf8(ex.what()));
    }
  };
  connect(form.editButton, &QPushButton::clicked, this, editCurrent);
  connect(table_, &QTableWidget::itemDoubleClicked, this, editCurrent);
  connect(comment_, &QTableWidget::itemChanged, this, [this] {
    if (!commentEdit_) {
      pushDraft();
    }
  });
  connect(comment_, &QTableWidget::currentCellChanged, this,
          [this](int, int, int, int) {
            if (!commentEdit_) {
              pushDraft();
            }
          });
  refreshAppearance();
}

void MainWindow::refreshAppearance() {
  QFont logFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  if (const int points = QApplication::font().pointSize(); points > 0) {
    logFont.setPointSize(points);
  }
  logTable_->setFont(logFont);
  refitCommentRowHeights(comment_);
  table_->resizeRowsToContents();
  logTable_->resizeRowsToContents();
  customers_->doItemsLayout();
  rebuildTray();
}

void MainWindow::closeEvent(QCloseEvent *event) {
  if (quitting_) {
    saveLayout();
    event->accept();
    return;
  }
  event->ignore();
  hide();
}

void MainWindow::saveLayout() {
  settings_.saveWindowLayout(saveGeometry(), splitter_->saveState(),
                             trackSplitter_->saveState(),
                             logSplitter_->saveState());
}

void MainWindow::endForOs() {
  if (osEnding_) {
    return;
  }
  osEnding_ = true;
  quitting_ = true;
  qInfo() << "OS shutdown or suspend: saving the running report and exiting";
  try {
    commitOpenCommentEditor(comment_);
    pushDraft();
    if (tracker_.state() == TrackerState::Active && startEdit_ != nullptr) {
      const QDateTime start = floorMinute(startEdit_->dateTime());
      const QDateTime now = wholeSecond(QDateTime::currentDateTime());
      if (start.isValid() && start <= now) {
        tracker_.setStart(start);
      }
    }
    tracker_.stop();
    saveLayout();
  } catch (const std::exception &ex) {
    qWarning() << "OS shutdown save failed" << ex.what();
  }
  // A sync already running holds the lock and is left alone. Otherwise, when
  // auto sync is on, try once. The wait is a few seconds, then the process
  // still leaves. Logout is not held for a full network timeout.
  if (settings_.get().autoSync) {
    try {
      const SyncResult res = engine_.syncForShutdown();
      qInfo() << "shutdown sync" << res.message;
    } catch (const std::exception &ex) {
      qWarning() << "shutdown sync failed" << ex.what();
    }
  }
  if (session_ != nullptr) {
    session_->allowOsToProceed();
  }
  // quit() destroys the window after the event loop, and that waits out a
  // sync already in progress. The report is already committed, so leave
  // without running destructors.
  std::_Exit(0);
}

void MainWindow::appendLogLine(const QString &time, const QString &level,
                               const QString &text) {
  const bool follow = logAutoscroll_->isChecked();
  QScrollBar *bar = logTable_->verticalScrollBar();
  const int scroll = bar->value();
  const int row = logTable_->rowCount();
  logTable_->insertRow(row);
  const QString body = flattenLogText(text);
  const QString cells[] = {time, level, body};
  for (int column = 0; column < 3; ++column) {
    auto *item = new QTableWidgetItem(cells[column]);
    item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
    item->setToolTip(body);
    logTable_->setItem(row, column, item);
  }
  logTable_->resizeRowToContents(row);
  while (logTable_->rowCount() > kMaxLogLines) {
    logTable_->removeRow(0);
  }
  if (follow) {
    logTable_->scrollToBottom();
  } else {
    bar->setValue(scroll);
  }
}

void MainWindow::copyLogSelection() {
  const QModelIndexList selected = logTable_->selectionModel()->selectedRows();
  if (selected.isEmpty()) {
    return;
  }
  QList<int> rows;
  rows.reserve(selected.size());
  for (const QModelIndex &index : selected) {
    rows.append(index.row());
  }
  std::sort(rows.begin(), rows.end());
  QStringList lines;
  lines.reserve(rows.size());
  for (int row : rows) {
    const auto cell = [this, row](int column) {
      const QTableWidgetItem *item = logTable_->item(row, column);
      return item ? item->text() : QString();
    };
    lines.append(QStringLiteral("%1  %2  %3")
                     .arg(cell(0), cell(1).leftJustified(8), cell(2)));
  }
  QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

void MainWindow::beginUpdateCheck(bool interactive) {
  if (!interactive &&
      (!ergotimeIsReleaseBuild() || !settings_.get().checkForUpdates)) {
    return;
  }
  if (!ergotimeIsReleaseBuild()) {
    QMessageBox::information(
        this, QStringLiteral("Update"),
        QStringLiteral("This is a development build. Updates install only "
                       "into a release build."));
    return;
  }
  if (!update_->supportedSystem()) {
    if (interactive) {
      QMessageBox::warning(
          this, QStringLiteral("Update"),
          QStringLiteral("There is no release build for this system."));
    }
    return;
  }
  if (update_->busy()) {
    if (interactive) {
      QMessageBox::information(
          this, QStringLiteral("Update"),
          QStringLiteral("An update is already in progress."));
    }
    return;
  }
  updateInteractive_ = interactive;
  update_->checkLatest();
}

void MainWindow::closeUpdateProgress() {
  if (updateProgress_ == nullptr) {
    return;
  }
  QSignalBlocker block(updateProgress_);
  updateProgress_->hide();
  updateProgress_->deleteLater();
  updateProgress_ = nullptr;
}

void MainWindow::onUpdateChecked(UpdateResult result) {
  if (!result.ok) {
    if (updateInteractive_ && !result.canceled) {
      QMessageBox::warning(this, QStringLiteral("Update"), result.message);
    } else if (!result.canceled) {
      qInfo().noquote() << "Update:" << result.message;
    }
    return;
  }
  if (!result.newer) {
    if (updateInteractive_) {
      QMessageBox::information(this, QStringLiteral("Update"), result.message);
    }
    return;
  }
  qInfo().noquote() << "Update:" << result.message;
  if (!update_->canReplaceInstall()) {
    const QString text =
        QStringLiteral("ErgoTime %1 is available. This copy cannot replace %2.")
            .arg(result.version, update_->installPath());
    qInfo().noquote() << "Update:" << text;
    QMessageBox::warning(this, QStringLiteral("Update"), text);
    return;
  }
  if (!updateInteractive_) {
    const auto answer = QMessageBox::question(
        this, QStringLiteral("Update"),
        QStringLiteral("ErgoTime %1 is available. Download and install it?")
            .arg(result.version),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
    if (answer != QMessageBox::Yes) {
      return;
    }
  }
  closeUpdateProgress();
  updateProgress_ = new QProgressDialog(this);
  updateProgress_->setWindowTitle(QStringLiteral("Update"));
  updateProgress_->setLabelText(
      QStringLiteral("Downloading ErgoTime %1…").arg(result.version));
  updateProgress_->setCancelButtonText(QStringLiteral("Cancel"));
  updateProgress_->setRange(0, 0);
  updateProgress_->setMinimumDuration(0);
  updateProgress_->setAutoClose(false);
  updateProgress_->setAutoReset(false);
  updateProgress_->setWindowModality(Qt::WindowModal);
  connect(updateProgress_, &QProgressDialog::canceled, update_,
          &UpdateClient::cancel);
  updateProgress_->show();
  update_->download(result.version);
}

void MainWindow::onUpdateDownloaded(UpdateResult result) {
  closeUpdateProgress();
  if (result.canceled) {
    qInfo() << "Update: canceled";
    return;
  }
  if (!result.ok) {
    QMessageBox::warning(this, QStringLiteral("Update"), result.message);
    qWarning().noquote() << "Update:" << result.message;
    return;
  }
  QMessageBox box(this);
  box.setIcon(QMessageBox::Question);
  box.setWindowTitle(QStringLiteral("Update"));
  box.setText(QStringLiteral("ErgoTime %1 is ready. Restart to update?")
                  .arg(result.version));
  box.setInformativeText(QStringLiteral("The running report is saved first."));
  auto *restart = box.addButton(QStringLiteral("Restart to update"),
                                QMessageBox::AcceptRole);
  box.addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
  box.setDefaultButton(restart);
  box.exec();
  if (box.clickedButton() != restart) {
    update_->discard();
    return;
  }
  QString error;
  if (!update_->commitForRestart(&error)) {
    QMessageBox::warning(this, QStringLiteral("Update"), error);
    return;
  }
  quitApp();
}

void MainWindow::quitApp() {
  quitting_ = true;
  saveLayout();
  joinWorkers();
  QApplication::processEvents();
  engine_.stopPeriodic();
  tracker_.stop();
  if (settings_.get().autoSync) {
    try {
      const SyncResult res = engine_.sync();
      qInfo() << "exit sync" << res.message;
    } catch (const std::exception &ex) {
      qWarning() << "exit sync failed" << ex.what();
    }
  }
  qApp->quit();
}

void MainWindow::offerConflicts() {
  if (quitting_ || osEnding_) {
    return;
  }
  if (offeringConflicts_) {
    offerConflictsAgain_ = true;
    return;
  }
  offeringConflicts_ = true;
  do {
    offerConflictsAgain_ = false;
    std::vector<Report> rows;
    try {
      rows = store_.listConflictedReports();
    } catch (const std::exception &ex) {
      qWarning() << "list conflicts" << ex.what();
      break;
    }
    std::vector<qint64> still;
    still.reserve(rows.size());
    for (const Report &local : rows) {
      still.push_back(local.id);
      if (std::find(conflictLater_.begin(), conflictLater_.end(), local.id) !=
          conflictLater_.end()) {
        continue;
      }
      std::optional<Report> server;
      try {
        server = engine_.loadConflictCopy(local);
      } catch (const std::exception &ex) {
        qWarning() << "conflict copy" << ex.what();
      }
      const Report *serverPtr = server ? &*server : nullptr;
      const ConflictChoice choice =
          showConflictDialog(this, store_, local, serverPtr);
      try {
        if (choice == ConflictChoice::Later) {
          conflictLater_.push_back(local.id);
        } else if (choice == ConflictChoice::KeepLocal) {
          store_.resolveConflictLocal(local.id, server ? server->seq : 0);
          refreshReports();
          if (settings_.get().autoSync) {
            syncNow();
          }
        } else if (choice == ConflictChoice::UseServer) {
          const Report *running = tracker_.report();
          const bool tracking = running != nullptr && running->id == local.id;
          if (tracking) {
            tracker_.abandon();
          }
          if (!store_.resolveConflictServer(local.id) && tracking) {
            qWarning() << "server copy missing after the choice";
          }
          refreshReports();
        }
      } catch (const std::exception &ex) {
        QMessageBox::critical(this, QStringLiteral("Report conflict"),
                              QString::fromUtf8(ex.what()));
      }
    }
    std::vector<qint64> kept;
    for (qint64 id : conflictLater_) {
      if (std::find(still.begin(), still.end(), id) != still.end() &&
          std::find(kept.begin(), kept.end(), id) == kept.end()) {
        kept.push_back(id);
      }
    }
    conflictLater_ = std::move(kept);
  } while (offerConflictsAgain_);
  offeringConflicts_ = false;
  if (!startupUpdateQueued_ && !quitting_ && !osEnding_) {
    startupUpdateQueued_ = true;
    QTimer::singleShot(0, this, [this] { beginUpdateCheck(false); });
  }
}

void MainWindow::syncNow() {
  spawn([this] {
    try {
      engine_.sync();
    } catch (const std::exception &ex) {
      qWarning() << "sync failed" << ex.what();
    }
    QMetaObject::invokeMethod(
        this,
        [this] {
          refreshSyncStatus();
          // Same guard as Engine::finished. Rebuilding here while a comment
          // cell is open removes the editor's row, then Qt warns that
          // commitData ran for an editor that does not belong to the view.
          if (!listsLocked_) {
            refreshCatalog();
          }
          refreshReports();
          offerConflicts();
        },
        Qt::QueuedConnection);
  });
}

void MainWindow::syncCatalogNow() {
  spawn([this] {
    try {
      engine_.syncCatalog();
    } catch (const std::exception &ex) {
      qWarning() << "sync catalog failed" << ex.what();
    }
    QMetaObject::invokeMethod(
        this,
        [this] {
          refreshSyncStatus();
          if (!listsLocked_) {
            refreshCatalog();
          }
        },
        Qt::QueuedConnection);
  });
}

void MainWindow::startProject(qint64 id) {
  if (id <= 0) {
    return;
  }
  try {
    auto project = store_.getProject(id);
    if (!project) {
      return;
    }
    for (int i = 0; i < customers_->count(); ++i) {
      if (itemId(customers_->item(i)) == project->customerId) {
        customers_->setCurrentRow(i);
        break;
      }
    }
    fillCommentTable(project->customerId, id);
    beginTracking();
  } catch (const std::exception &ex) {
    QMessageBox::warning(this, QStringLiteral("Start"),
                         QString::fromUtf8(ex.what()));
  }
}

void MainWindow::beginTracking() {
  commitOpenCommentEditor(comment_);
  const qint64 custId = selectedId(customers_);
  std::vector<Project> projects;
  try {
    projects = store_.listProjects(custId, false);
  } catch (const std::exception &ex) {
    QMessageBox::warning(this, QStringLiteral("Start"),
                         QString::fromUtf8(ex.what()));
    return;
  }
  std::vector<ReportLine> rows;
  qint64 anchor = 0;
  const int current = comment_->currentRow();
  for (int i = 0; i < comment_->rowCount(); ++i) {
    const auto *name = comment_->item(i, 0);
    const auto *text = comment_->item(i, 1);
    if (!name) {
      continue;
    }
    ReportLine ln;
    ln.projectId = name->data(Qt::UserRole).toLongLong();
    ln.comment = text ? text->text() : QString();
    rows.push_back(ln);
    if (i == current) {
      anchor = ln.projectId;
    }
  }
  Report draft;
  if (!assignReportLines(draft, projects, rows, anchor)) {
    QMessageBox::warning(
        this, QStringLiteral("Start"),
        QStringLiteral("Select a customer that has a project."));
    return;
  }
  confirmStartDateChange();
  const QDateTime now = wholeSecond(QDateTime::currentDateTime());
  QDateTime start = floorMinute(now);
  if (startTimeEdited_) {
    start = floorMinute(startEdit_->dateTime());
  }
  if (!start.isValid() || start > now) {
    QMessageBox::warning(this, QStringLiteral("Start"),
                         QStringLiteral("Start time cannot be in the future."));
    return;
  }
  tracker_.start(draft, start);
  if (draft.customerId > 0) {
    settings_.touchRecentCustomer(draft.customerId);
    refreshCatalog();
  }
}

void MainWindow::pushDraft() {
  if (tracker_.state() != TrackerState::Active) {
    return;
  }
  const qint64 custId = listsLocked_ ? lockedCust_ : selectedId(customers_);
  std::vector<Project> projects;
  try {
    projects = store_.listProjects(custId, false);
  } catch (const std::exception &) {
    return;
  }
  std::vector<ReportLine> rows;
  qint64 anchor = 0;
  const int current = comment_->currentRow();
  for (int i = 0; i < comment_->rowCount(); ++i) {
    const auto *name = comment_->item(i, 0);
    const auto *text = comment_->item(i, 1);
    if (!name) {
      continue;
    }
    ReportLine ln;
    ln.projectId = name->data(Qt::UserRole).toLongLong();
    ln.comment = text ? text->text() : QString();
    rows.push_back(ln);
    if (i == current) {
      anchor = ln.projectId;
    }
  }
  Report draft;
  if (!assignReportLines(draft, projects, rows, anchor)) {
    return;
  }
  tracker_.setDraft(draft);
}

void MainWindow::confirmStartDateChange() {
  if (dateConfirmOpen_) {
    return;
  }
  const QDate edited = startEdit_->date();
  if (!startDateBaseline_.isValid() || edited == startDateBaseline_) {
    return;
  }
  dateConfirmOpen_ = true;
  const auto answer = QMessageBox::question(
      this, QStringLiteral("Change start date?"),
      QStringLiteral("The start date changed from %1 to %2.\n\n"
                     "Was that intended?")
          .arg(startDateBaseline_.toString(Qt::ISODate),
               edited.toString(Qt::ISODate)),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  dateConfirmOpen_ = false;
  if (answer == QMessageBox::Yes) {
    startDateBaseline_ = edited;
    return;
  }
  QDateTime dt = startEdit_->dateTime();
  dt.setDate(startDateBaseline_);
  const QSignalBlocker block(startEdit_);
  startEdit_->setDateTime(dt);
}

void MainWindow::applyStartAdjustment() {
  if (tracker_.state() != TrackerState::Active) {
    return;
  }
  const Report *running = tracker_.report();
  if (!running) {
    return;
  }
  QDateTime start = floorMinute(startEdit_->dateTime());
  const QDateTime current = running->start.toLocalTime();
  if (start.date() == current.date() &&
      start.time().hour() == current.time().hour() &&
      start.time().minute() == current.time().minute()) {
    return;
  }
  const QDateTime now = wholeSecond(QDateTime::currentDateTime());
  if (!start.isValid() || start > now) {
    QMessageBox::warning(this, QStringLiteral("Start"),
                         QStringLiteral("Start time cannot be in the future."));
    const QSignalBlocker block(startEdit_);
    startEdit_->setDateTime(current);
    startDateBaseline_ = current.date();
    return;
  }
  tracker_.setStart(start);
}

void MainWindow::setTrackerState(TrackerState state) {
  stateLabel_->setText(
      QStringLiteral("State: %1").arg(trackerStateName(state)));
  const bool active = state == TrackerState::Active;
  startBtn_->setEnabled(!active);
  stopBtn_->setEnabled(active);
  customers_->setEnabled(true);
  listsLocked_ = active;
  if (active) {
    if (const Report *running = tracker_.report()) {
      const QSignalBlocker block(startEdit_);
      startEdit_->setDateTime(running->start.toLocalTime());
      startDateBaseline_ = startEdit_->date();
    }
    lockedCust_ = selectedId(customers_);
    lockedProj_ = 0;
    if (comment_->currentRow() >= 0 &&
        comment_->item(comment_->currentRow(), 0)) {
      lockedProj_ = comment_->item(comment_->currentRow(), 0)
                        ->data(Qt::UserRole)
                        .toLongLong();
    }
  } else {
    lockedCust_ = 0;
    lockedProj_ = 0;
    startTimeEdited_ = false;
    {
      const QSignalBlocker block(startEdit_);
      startEdit_->setDateTime(QDateTime::currentDateTime());
      startDateBaseline_ = startEdit_->date();
    }
    lengthLabel_->setText(QStringLiteral("Duration: —"));
    idleLabel_->setText(QStringLiteral("Idle: —"));
    // Catalog refreshes were held while this report was running.
    refreshCatalog();
  }
  const QIcon icon = stateIcon(state);
  setWindowIcon(icon);
  tray_->setIcon(icon);
  tray_->setToolTip(
      QStringLiteral("ErgoTime — %1").arg(trackerStateName(state)));
  rebuildTray();
}

qint64 MainWindow::selectedId(QListWidget *list) const {
  return itemId(list->currentItem());
}

QDate MainWindow::selectedDay() const { return dateEdit_->date(); }

void MainWindow::refreshCatalog() {
  std::vector<Customer> custs;
  try {
    custs = store_.listCustomers(true);
  } catch (const std::exception &ex) {
    qWarning() << ex.what();
    return;
  }
  qint64 prev = selectedId(customers_);
  if (listsLocked_ && lockedCust_ > 0) {
    prev = lockedCust_;
  }
  customers_->blockSignals(true);
  customers_->clear();
  const auto recent = settings_.get().recentCustomerIds;
  int recentAdded = 0;
  for (qint64 id : recent) {
    for (const Customer &c : custs) {
      if (c.id == id) {
        addItem(customers_, c.name, c.id);
        recentAdded++;
        break;
      }
    }
  }
  if (recentAdded > 0 && recentAdded < static_cast<int>(custs.size())) {
    auto *sep = new QListWidgetItem(QStringLiteral("──────── All ────────"));
    sep->setFlags(Qt::NoItemFlags);
    customers_->addItem(sep);
  }
  for (const Customer &c : custs) {
    bool seen = false;
    for (qint64 id : recent) {
      if (id == c.id) {
        seen = true;
        break;
      }
    }
    if (!seen) {
      addItem(customers_, c.name, c.id);
    }
  }
  bool picked = false;
  if (prev > 0) {
    for (int i = 0; i < customers_->count(); ++i) {
      if (itemId(customers_->item(i)) == prev) {
        customers_->setCurrentRow(i);
        picked = true;
        break;
      }
    }
  }
  if (!picked) {
    for (int i = 0; i < customers_->count(); ++i) {
      if (itemId(customers_->item(i)) > 0) {
        customers_->setCurrentRow(i);
        break;
      }
    }
  }
  customers_->blockSignals(false);
  const qint64 shown =
      listsLocked_ && lockedCust_ > 0 ? lockedCust_ : selectedId(customers_);
  fillCommentTable(shown, listsLocked_ ? lockedProj_ : 0);
  rebuildTray();
}

void MainWindow::selectCustomer(qint64 customerId) {
  customerPickGuard_ = true;
  for (int i = 0; i < customers_->count(); ++i) {
    if (itemId(customers_->item(i)) == customerId) {
      customers_->setCurrentRow(i);
      break;
    }
  }
  customerPickGuard_ = false;
}

void MainWindow::reassignRunningCustomer(qint64 customerId) {
  if (tracker_.state() != TrackerState::Active || customerId <= 0 ||
      customerId == lockedCust_) {
    return;
  }
  auto customerName = [this](qint64 id) {
    for (int i = 0; i < customers_->count(); ++i) {
      QListWidgetItem *item = customers_->item(i);
      if (itemId(item) != id) {
        continue;
      }
      if (!item->text().isEmpty()) {
        return item->text();
      }
    }
    return QStringLiteral("customer %1").arg(id);
  };
  const auto answer = QMessageBox::question(
      this, QStringLiteral("Change customer?"),
      QStringLiteral("Change the customer from %1 to %2?\n\n"
                     "Comments move to the new customer's default project.")
          .arg(customerName(lockedCust_), customerName(customerId)),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if (answer != QMessageBox::Yes) {
    selectCustomer(lockedCust_);
    return;
  }
  commitOpenCommentEditor(comment_);
  Report moved = commentsMovedToCustomer(store_, comment_, customerId);
  std::vector<Project> projects;
  try {
    projects = store_.listProjects(customerId, false);
  } catch (const std::exception &ex) {
    QMessageBox::warning(this, QStringLiteral("Customer"),
                         QString::fromUtf8(ex.what()));
    selectCustomer(lockedCust_);
    return;
  }
  std::vector<ReportLine> rows;
  rows.reserve(projects.size());
  for (const Project &project : projects) {
    ReportLine line;
    line.projectId = project.id;
    for (const ReportLine &have : moved.lines) {
      if (have.projectId == project.id) {
        line.comment = have.comment;
        break;
      }
    }
    rows.push_back(line);
  }
  Report draft;
  if (!assignReportLines(draft, projects, rows, moved.projectId)) {
    QMessageBox::warning(
        this, QStringLiteral("Customer"),
        QStringLiteral("That customer has no project to put the time on."));
    selectCustomer(lockedCust_);
    return;
  }
  lockedCust_ = customerId;
  lockedProj_ = draft.projectId;
  tracker_.applyCustomer(draft);
  fillCommentTable(customerId, draft.projectId, &draft);
}

void MainWindow::applyEditedRunningReport(const Report &saved) {
  tracker_.setDraft(saved);
  tracker_.setStart(saved.start);
  if (const Report *running = tracker_.report()) {
    const QSignalBlocker block(startEdit_);
    startEdit_->setDateTime(running->start.toLocalTime());
    startDateBaseline_ = startEdit_->date();
  }
  lockedCust_ = saved.customerId;
  lockedProj_ = saved.projectId;
  customers_->blockSignals(true);
  for (int i = 0; i < customers_->count(); ++i) {
    if (itemId(customers_->item(i)) == saved.customerId) {
      customers_->setCurrentRow(i);
      break;
    }
  }
  customers_->blockSignals(false);
  fillCommentTable(saved.customerId, saved.projectId, &saved);
}

void MainWindow::fillCommentTable(qint64 customerId, qint64 anchorId,
                                  const Report *commentsFrom) {
  commentEdit_ = true;
  commitOpenCommentEditor(comment_);
  QHash<qint64, QString> previous;
  if (commentsFrom != nullptr) {
    for (const ReportLine &ln : commentsFrom->lines) {
      previous.insert(ln.projectId, ln.comment);
    }
    if (commentsFrom->lines.empty() && commentsFrom->projectId > 0) {
      previous.insert(commentsFrom->projectId, commentsFrom->comment);
    }
  } else if (listsLocked_) {
    for (int i = 0; i < comment_->rowCount(); ++i) {
      const auto *name = comment_->item(i, 0);
      const auto *text = comment_->item(i, 1);
      if (name) {
        previous.insert(name->data(Qt::UserRole).toLongLong(),
                        text ? text->text() : QString());
      }
    }
  }
  comment_->setRowCount(0);
  if (customerId > 0) {
    try {
      const auto projects = store_.listProjects(customerId, true);
      comment_->setRowCount(static_cast<int>(projects.size()));
      int select = 0;
      bool picked = false;
      for (int i = 0; i < static_cast<int>(projects.size()); ++i) {
        const Project &p = projects[static_cast<size_t>(i)];
        auto *name = new QTableWidgetItem(
            p.isDefault ? p.name + QStringLiteral(" (default)") : p.name);
        name->setData(Qt::UserRole, static_cast<qlonglong>(p.id));
        name->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        name->setTextAlignment(Qt::AlignLeft | Qt::AlignTop);
        comment_->setItem(i, 0, name);
        auto *text = new QTableWidgetItem(previous.value(p.id));
        text->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                       Qt::ItemIsEditable);
        text->setTextAlignment(Qt::AlignLeft | Qt::AlignTop);
        comment_->setItem(i, 1, text);
        if (!picked && anchorId > 0 && p.id == anchorId) {
          select = i;
          picked = true;
        } else if (!picked && anchorId <= 0 && p.isDefault) {
          select = i;
          picked = true;
        }
      }
      if (comment_->rowCount() > 0) {
        comment_->setCurrentCell(select, 1);
      }
    } catch (const std::exception &ex) {
      qWarning() << ex.what();
    }
  }
  commentEdit_ = false;
}

void MainWindow::refreshReports() {
  const QDate day = selectedDay();
  const QDateTime from(day, QTime(0, 0), QTimeZone::LocalTime);
  const QDateTime to = from.addDays(1);
  std::vector<Report> reports;
  try {
    reports = store_.listReportsBetween(from, to);
  } catch (const std::exception &ex) {
    qWarning() << ex.what();
    return;
  }
  const auto projNames = store_.projectNames();
  const auto custNames = store_.customerNames();
  auto nameOf = [](const std::vector<std::pair<qint64, QString>> &rows,
                   qint64 id) {
    for (const auto &[k, v] : rows) {
      if (k == id) {
        return v;
      }
    }
    return QString();
  };
  const int n = static_cast<int>(reports.size());
  table_->setRowCount(n > 0 ? n + 1 : 0);
  qint64 total = 0;
  const QDateTime now = QDateTime::currentDateTime();
  for (int i = 0; i < n; ++i) {
    const Report &r = reports[static_cast<size_t>(i)];
    const QString stop =
        r.stop ? r.stop->toLocalTime().toString(QStringLiteral("HH:mm"))
               : QStringLiteral("…");
    qint64 custId = r.customerId;
    if (custId <= 0) {
      custId = store_.projectCustomerLocalId(r.projectId);
    }
    QString cust = nameOf(custNames, custId);
    if (cust.isEmpty() && custId > 0) {
      cust = QStringLiteral("#%1").arg(custId);
    }
    QStringList projParts;
    const std::vector<ReportLine> lines =
        r.lines.empty() ? std::vector<ReportLine>{{r.projectId, r.comment}}
                        : r.lines;
    for (const ReportLine &ln : lines) {
      QString name = nameOf(projNames, ln.projectId);
      if (name.isEmpty()) {
        name = QStringLiteral("#%1").arg(ln.projectId);
      }
      projParts << name;
    }
    const QString proj = projParts.join(QStringLiteral(", "));
    QString commentText = r.comment;
    if (lines.size() > 1) {
      commentText.clear();
      for (size_t n = 0; n < lines.size(); ++n) {
        if (n > 0) {
          commentText += QStringLiteral("\n\n");
        }
        commentText += projParts.at(static_cast<int>(n));
        if (!lines[n].comment.trimmed().isEmpty()) {
          commentText += QLatin1Char('\n');
          commentText += lines[n].comment;
        }
      }
    } else if (!lines.empty()) {
      commentText = lines[0].comment;
    }
    const qint64 dur = r.durationMs(now);
    if (r.stop) {
      total += dur;
    }
    QString flags;
    if (r.conflict) {
      flags = QStringLiteral("conflict");
    } else if (r.serverId > 0) {
      flags = QStringLiteral("synced");
    }
    if (r.updated) {
      if (!flags.isEmpty()) {
        flags += QLatin1Char(' ');
      }
      flags += QStringLiteral("dirty");
    }
    auto *startItem = new QTableWidgetItem(
        r.start.toLocalTime().toString(QStringLiteral("HH:mm")));
    startItem->setData(Qt::UserRole, static_cast<qlonglong>(r.id));
    table_->setItem(i, 0, startItem);
    table_->setItem(i, 1, new QTableWidgetItem(stop));
    table_->setItem(i, 2, new QTableWidgetItem(cust));
    table_->setItem(i, 3, new QTableWidgetItem(proj));
    table_->setItem(i, 4, new QTableWidgetItem(formatDurationHm(dur)));
    table_->setItem(i, 5, new QTableWidgetItem(flags));
    auto *commentItem = new QTableWidgetItem(commentText);
    if (!commentText.isEmpty()) {
      commentItem->setToolTip(commentText);
    }
    table_->setItem(i, 6, commentItem);
  }
  if (n > 0) {
    table_->setItem(n, 0, new QTableWidgetItem(QStringLiteral("Total")));
    for (int col = 1; col < 7; ++col) {
      table_->setItem(
          n, col,
          new QTableWidgetItem(col == 4 ? formatDurationHm(total) : QString()));
    }
  }
}

void MainWindow::refreshSyncStatus() {
  QString line;
  try {
    const SyncStatus st = store_.syncStatus();
    if (!st.lastSyncAt.isValid()) {
      line = QStringLiteral("Sync: not run yet");
    } else {
      const QString when = st.lastSyncAt.toLocalTime().toString(
          QStringLiteral("yyyy-MM-dd HH:mm"));
      line = QStringLiteral("Sync: %1 at %2 (seq %3)")
                 .arg(st.lastOk ? st.lastMessage
                                : QStringLiteral("error: ") + st.lastMessage,
                      when)
                 .arg(st.lastSeq);
    }
  } catch (const std::exception &ex) {
    line = QString::fromUtf8(ex.what());
  }
  if (line == lastSyncLine_) {
    return;
  }
  lastSyncLine_ = line;
  qInfo().noquote() << line;
}

void MainWindow::rebuildTray() {
  if (!trayMenu_) {
    return;
  }
  trayMenu_->clear();
  try {
    for (const Customer &c : store_.listCustomers(true)) {
      const auto projs = store_.listProjects(c.id, true);
      if (projs.empty()) {
        continue;
      }
      auto *sub = trayMenu_->addMenu(c.name);
      for (const Project &p : projs) {
        sub->addAction(p.name, this, [this, id = p.id] { startProject(id); });
      }
    }
  } catch (const std::exception &ex) {
    qWarning() << ex.what();
  }
  trayMenu_->addSeparator();
  trayMenu_->addAction(QStringLiteral("Stop"), &tracker_, &Tracker::stop);
  trayMenu_->addSeparator();
  trayMenu_->addAction(QStringLiteral("Show window"), this, [this] {
    show();
    raise();
    activateWindow();
  });
  trayMenu_->addAction(QStringLiteral("Sync catalog"), this,
                       &MainWindow::syncCatalogNow);
  trayMenu_->addAction(QStringLiteral("Sync now"), this, &MainWindow::syncNow);
  trayMenu_->addSeparator();
  trayMenu_->addAction(QStringLiteral("Exit"), this, &MainWindow::quitApp);
}
