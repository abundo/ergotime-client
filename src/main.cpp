#include "appearance.hpp"
#include "mainwindow.hpp"

#include "version.hpp"

#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QLockFile>
#include <QMessageBox>

#include <exception>
#include <iostream>

int main(int argc, char *argv[]) {
  QApplication app(argc, argv);
  QApplication::setApplicationName(QStringLiteral("ErgoTime"));
  QApplication::setApplicationVersion(ergotimeVersion());
  QApplication::setOrganizationName(QStringLiteral("Abundo AB"));
  QApplication::setOrganizationDomain(QStringLiteral("abundo.se"));
  QApplication::setDesktopFileName(QStringLiteral("ergotime"));
  QApplication::setQuitOnLastWindowClosed(false);
  installLogSink();

  try {
    Settings settings;
    applyAppearance(settings.get());
    const Config cfg = settings.get();
    qInfo() << "config" << cfg.configPath << "db" << cfg.database;
    if (!QDir().mkpath(cfg.dataDir)) {
      throw std::runtime_error("create data dir failed");
    }
    // One process per data directory. SQLite lets a second process open the
    // same file, and both would track and sync. A dead process does not keep
    // the lock: the file records its pid, and a stale lock is taken at once.
    QLockFile single(cfg.dataDir + QStringLiteral("/ergotime.lock"));
    single.setStaleLockTime(0);
    if (!single.tryLock(0)) {
      const QString text =
          single.error() == QLockFile::LockFailedError
              ? QStringLiteral(
                    "ErgoTime is already running.\n"
                    "Close that window, or the icon in the tray, before "
                    "starting another.")
              : QStringLiteral("ErgoTime could not lock %1.").arg(cfg.dataDir);
      QMessageBox::warning(nullptr, QStringLiteral("ErgoTime"), text);
      return 0;
    }
    Store store(cfg.database);
    Engine engine(store, settings);
    Tracker tracker(store, cfg.idleTimeoutMs());
    MainWindow window(settings, store, engine, tracker);
    const int code = app.exec();
    return code;
  } catch (const std::exception &ex) {
    std::cerr << "fatal: " << ex.what() << '\n';
    return 1;
  }
}
