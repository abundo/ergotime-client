#pragma once

#include <QAbstractNativeEventFilter>
#include <QObject>

// Tells the window when the OS is shutting down, logging out, or suspending.
// The window saves the running report and exits. This object does not touch
// the store or the network.
class SessionEvents : public QObject, public QAbstractNativeEventFilter {
  Q_OBJECT
public:
  explicit SessionEvents(QObject *parent = nullptr);
  ~SessionEvents() override;

  bool nativeEventFilter(const QByteArray &eventType, void *message,
                         qintptr *result) override;

  // macOS will not sleep until the process allows it. Other platforms have
  // nothing to release. Call this after the report is saved, before exit.
  void allowOsToProceed();

  // Platform code calls this on the GUI thread when shutdown or suspend starts.
  void notifyEnding();

signals:
  void ending();

private slots:
  void onPrepare(bool active);

private:
  void onWake();
  void installLogind();
  void installSignalWake();
  void installMacPower();

  int wakeRead_ = -1;
  int wakeWrite_ = -1;
};
