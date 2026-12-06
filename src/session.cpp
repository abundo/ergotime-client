#include "session.hpp"

#include <QCoreApplication>
#include <QDebug>
#include <QSocketNotifier>

#include <csignal>

#if defined(ERGOTIME_HAS_DBUS)
#include <QDBusConnection>
#endif

#if defined(Q_OS_WIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if !defined(Q_OS_WIN)
#include <fcntl.h>
#include <unistd.h>
#endif

#if defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#endif

namespace {

#if !defined(Q_OS_WIN)
volatile sig_atomic_t g_wakeFd = -1;

void handleStopSignal(int) {
  const int fd = static_cast<int>(g_wakeFd);
  if (fd < 0) {
    return;
  }
  const char byte = 1;
  const ssize_t wrote = ::write(fd, &byte, 1);
  (void)wrote;
}
#endif

#if defined(Q_OS_MACOS)
io_connect_t g_powerRoot = MACH_PORT_NULL;
IONotificationPortRef g_powerPort = nullptr;
io_object_t g_powerNotifier = 0;
long g_powerAck = 0;
bool g_powerAckPending = false;

void macPowerCallback(void *refCon, io_service_t, natural_t messageType,
                      void *messageArgument) {
  auto *self = static_cast<SessionEvents *>(refCon);
  const long ack = reinterpret_cast<long>(messageArgument);
  switch (messageType) {
  case kIOMessageCanSystemSleep:
  case kIOMessageCanSystemPowerOff:
    // Do not veto, and do not exit on the question. The "will" message is
    // what saves the report.
    if (g_powerRoot != MACH_PORT_NULL) {
      IOAllowPowerChange(g_powerRoot, ack);
    }
    break;
  case kIOMessageSystemWillSleep:
  case kIOMessageSystemWillPowerOff:
    g_powerAck = ack;
    g_powerAckPending = true;
    if (self != nullptr) {
      self->notifyEnding();
    }
    break;
  default:
    break;
  }
}
#endif

} // namespace

SessionEvents::SessionEvents(QObject *parent) : QObject(parent) {
  if (qApp != nullptr) {
    qApp->installNativeEventFilter(this);
  }
  installLogind();
  installSignalWake();
  installMacPower();
  qInfo() << "session: watching shutdown and suspend";
}

SessionEvents::~SessionEvents() {
  if (qApp != nullptr) {
    qApp->removeNativeEventFilter(this);
  }
#if !defined(Q_OS_WIN)
  g_wakeFd = -1;
  if (wakeWrite_ >= 0) {
    ::close(wakeWrite_);
    wakeWrite_ = -1;
  }
  if (wakeRead_ >= 0) {
    ::close(wakeRead_);
    wakeRead_ = -1;
  }
  struct sigaction sa{};
  sa.sa_handler = SIG_DFL;
  sigemptyset(&sa.sa_mask);
  ::sigaction(SIGTERM, &sa, nullptr);
  ::sigaction(SIGHUP, &sa, nullptr);
#endif
#if defined(Q_OS_MACOS)
  if (g_powerNotifier != 0) {
    IODeregisterForSystemPower(&g_powerNotifier);
    g_powerNotifier = 0;
  }
  if (g_powerPort != nullptr) {
    CFRunLoopRemoveSource(CFRunLoopGetMain(),
                          IONotificationPortGetRunLoopSource(g_powerPort),
                          kCFRunLoopCommonModes);
    IONotificationPortDestroy(g_powerPort);
    g_powerPort = nullptr;
  }
  if (g_powerRoot != MACH_PORT_NULL) {
    IOServiceClose(g_powerRoot);
    g_powerRoot = MACH_PORT_NULL;
  }
#endif
}

bool SessionEvents::nativeEventFilter(const QByteArray &eventType,
                                      void *message, qintptr *result) {
#if defined(Q_OS_WIN)
  if (eventType != "windows_generic_MSG" &&
      eventType != "windows_dispatcher_MSG") {
    return false;
  }
  const auto *msg = static_cast<MSG *>(message);
  const bool suspend = msg->message == WM_POWERBROADCAST &&
                       (msg->wParam == PBT_APMSUSPEND
#ifdef PBT_APMQUERYSUSPEND
                        || msg->wParam == PBT_APMQUERYSUSPEND
#endif
                       );
  const bool shutdown = msg->message == WM_QUERYENDSESSION ||
                        (msg->message == WM_ENDSESSION && msg->wParam != FALSE);
  if (!suspend && !shutdown) {
    return false;
  }
  notifyEnding();
  if (result != nullptr) {
    *result = TRUE;
  }
  return true;
#else
  Q_UNUSED(eventType);
  Q_UNUSED(message);
  Q_UNUSED(result);
  return false;
#endif
}

void SessionEvents::allowOsToProceed() {
#if defined(Q_OS_MACOS)
  if (g_powerAckPending && g_powerRoot != MACH_PORT_NULL) {
    IOAllowPowerChange(g_powerRoot, g_powerAck);
    g_powerAckPending = false;
  }
#endif
}

void SessionEvents::notifyEnding() { emit ending(); }

void SessionEvents::onPrepare(bool active) {
  if (!active) {
    return;
  }
  notifyEnding();
}

void SessionEvents::onWake() {
#if !defined(Q_OS_WIN)
  char buf[64];
  while (::read(wakeRead_, buf, sizeof buf) > 0) {
  }
#endif
  notifyEnding();
}

void SessionEvents::installLogind() {
#if defined(ERGOTIME_HAS_DBUS)
  QDBusConnection bus = QDBusConnection::systemBus();
  if (!bus.isConnected()) {
    qWarning() << "session: system bus is not connected; logind shutdown and "
                  "suspend are not watched";
    return;
  }
  const QString service = QStringLiteral("org.freedesktop.login1");
  const QString path = QStringLiteral("/org/freedesktop/login1");
  const QString iface = QStringLiteral("org.freedesktop.login1.Manager");
  const bool shutdown =
      bus.connect(service, path, iface, QStringLiteral("PrepareForShutdown"),
                  this, SLOT(onPrepare(bool)));
  const bool sleep =
      bus.connect(service, path, iface, QStringLiteral("PrepareForSleep"), this,
                  SLOT(onPrepare(bool)));
  if (!shutdown || !sleep) {
    qWarning() << "session: could not subscribe to logind shutdown or suspend";
  }
#else
  // Windows and a Qt build without DBus use the native session events.
#endif
}

void SessionEvents::installSignalWake() {
#if !defined(Q_OS_WIN)
  int fds[2] = {-1, -1};
  if (::pipe(fds) != 0) {
    qWarning() << "session: cannot watch SIGTERM or SIGHUP";
    return;
  }
  for (int fd : fds) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
  }
  wakeRead_ = fds[0];
  wakeWrite_ = fds[1];
  g_wakeFd = wakeWrite_;
  struct sigaction sa{};
  sa.sa_handler = handleStopSignal;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  ::sigaction(SIGTERM, &sa, nullptr);
  ::sigaction(SIGHUP, &sa, nullptr);
  auto *wake = new QSocketNotifier(wakeRead_, QSocketNotifier::Read, this);
  connect(wake, &QSocketNotifier::activated, this,
          [this](QSocketDescriptor, QSocketNotifier::Type) { onWake(); });
#endif
}

void SessionEvents::installMacPower() {
#if defined(Q_OS_MACOS)
  g_powerRoot = IORegisterForSystemPower(this, &g_powerPort, macPowerCallback,
                                         &g_powerNotifier);
  if (g_powerRoot == MACH_PORT_NULL || g_powerPort == nullptr) {
    qWarning() << "session: cannot watch macOS sleep";
    return;
  }
  CFRunLoopAddSource(CFRunLoopGetMain(),
                     IONotificationPortGetRunLoopSource(g_powerPort),
                     kCFRunLoopCommonModes);
#endif
}
