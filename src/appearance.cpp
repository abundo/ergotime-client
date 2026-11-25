#include "appearance.hpp"

#include "groupboxstyle.hpp"

#include <QApplication>
#include <QEvent>
#include <QEventLoop>
#include <QGuiApplication>
#include <QPalette>
#include <QProxyStyle>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QWidget>

namespace {

int pointSizeOf(const QFont &font) {
  if (font.pointSize() > 0) {
    return font.pointSize();
  }
  if (font.pixelSize() > 0) {
    return qMax(6, qRound(font.pixelSize() * 72.0 / 96.0));
  }
  return 10;
}

struct Desktop {
  QFont font;
  int pointSize = 10;
  QString styleKey;
};

Desktop &desktop() {
  static Desktop saved;
  static bool ready = false;
  if (!ready) {
    saved.font = QApplication::font();
    saved.pointSize = pointSizeOf(saved.font);
    saved.styleKey = QApplication::style()->objectName();
    if (saved.styleKey.isEmpty()) {
      saved.styleKey = QStringLiteral("Fusion");
    }
    ready = true;
  }
  return saved;
}

void notifyWidgets(QEvent::Type type) {
  // setFont and setPalette only deliver this event when a class name is
  // passed. The default call passes null, and QObject::inherits(nullptr)
  // is false, so the widgets would keep the old font or palette.
  QEvent event(type);
  const QWidgetList widgets = QApplication::allWidgets();
  for (QWidget *widget : widgets) {
    QApplication::sendEvent(widget, &event);
  }
}

QPalette fusionPalette(bool dark) {
  // Same colors as Qt's fusion palette. Used when the desktop ignores a
  // requested light or dark scheme.
  const QColor windowText = dark ? QColor(240, 240, 240) : Qt::black;
  const QColor backGround = dark ? QColor(50, 50, 50) : QColor(239, 239, 239);
  const QColor light = backGround.lighter(150);
  const QColor mid = backGround.darker(130);
  const QColor midLight = mid.lighter(110);
  const QColor base = dark ? backGround.darker(140) : Qt::white;
  const QColor darkColor = backGround.darker(150);
  const QColor text = dark ? windowText : Qt::black;
  const QColor highlight(48, 140, 198);
  const QColor highlightedText = dark ? windowText : Qt::white;
  const QColor disabledText =
      dark ? QColor(130, 130, 130) : QColor(190, 190, 190);
  const QColor shadow = darkColor.darker(135);
  QColor placeholder = text;
  placeholder.setAlpha(128);

  QPalette palette(windowText, backGround, light, darkColor, mid, text, base);
  palette.setBrush(QPalette::Midlight, midLight);
  palette.setBrush(QPalette::Button, backGround);
  palette.setBrush(QPalette::Shadow, shadow);
  palette.setBrush(QPalette::HighlightedText, highlightedText);
  palette.setBrush(QPalette::Disabled, QPalette::Text, disabledText);
  palette.setBrush(QPalette::Disabled, QPalette::WindowText, disabledText);
  palette.setBrush(QPalette::Disabled, QPalette::ButtonText, disabledText);
  palette.setBrush(QPalette::Disabled, QPalette::Base, backGround);
  palette.setBrush(QPalette::Disabled, QPalette::Dark,
                   QColor(209, 209, 209).darker(110));
  palette.setBrush(QPalette::Disabled, QPalette::Shadow, shadow.lighter(150));
  palette.setBrush(QPalette::Active, QPalette::Highlight, highlight);
  palette.setBrush(QPalette::Inactive, QPalette::Highlight, highlight);
  palette.setBrush(QPalette::Disabled, QPalette::Highlight,
                   QColor(145, 145, 145));
  palette.setBrush(QPalette::Active, QPalette::Accent, highlight);
  palette.setBrush(QPalette::Inactive, QPalette::Accent, highlight);
  palette.setBrush(QPalette::Disabled, QPalette::Accent, QColor(145, 145, 145));
  palette.setBrush(QPalette::PlaceholderText, placeholder);
  if (dark) {
    palette.setBrush(QPalette::Link, highlight);
  }
  return palette;
}

void clearApplicationPalette() {
  QPalette palette;
  palette.setResolveMask(0);
  QApplication::setPalette(palette);
}

QString canonicalStyleKey(const QString &requested) {
  const QStringList keys = QStyleFactory::keys();
  for (const QString &key : keys) {
    if (key.compare(requested, Qt::CaseInsensitive) == 0) {
      return key;
    }
  }
  return {};
}

void applyStyle(const QString &requested) {
  QString key = requested.isEmpty() ? desktop().styleKey : requested;
  key = canonicalStyleKey(key);
  if (key.isEmpty()) {
    key = canonicalStyleKey(desktop().styleKey);
  }
  if (key.isEmpty()) {
    key = canonicalStyleKey(QStringLiteral("Fusion"));
  }
  if (key.isEmpty()) {
    return;
  }

  QString applied;
  if (auto *proxy = qobject_cast<QProxyStyle *>(QApplication::style())) {
    if (QStyle *base = proxy->baseStyle()) {
      applied = base->objectName();
    }
  }
  if (applied.compare(key, Qt::CaseInsensitive) == 0) {
    return;
  }

  QStyle *base = QStyleFactory::create(key);
  if (base == nullptr) {
    return;
  }
  auto *proxy = new GroupBoxTitleStyle(base);
  proxy->setObjectName(base->objectName());
  QApplication::setStyle(proxy);
}

void applyScheme(const QString &scheme) {
  static QString applied;
  static bool fallback = false;

  if (scheme == applied) {
    return;
  }
  Qt::ColorScheme wanted = Qt::ColorScheme::Unknown;
  if (scheme == QLatin1String("dark")) {
    wanted = Qt::ColorScheme::Dark;
  } else if (scheme == QLatin1String("light")) {
    wanted = Qt::ColorScheme::Light;
  }
  QGuiApplication::styleHints()->setColorScheme(wanted);
  // The desktop applies the scheme on a posted theme-change event.
  QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
  const bool needFallback =
      wanted != Qt::ColorScheme::Unknown &&
      QGuiApplication::styleHints()->colorScheme() != wanted;
  if (needFallback) {
    QApplication::setPalette(fusionPalette(wanted == Qt::ColorScheme::Dark));
  } else if (fallback || !applied.isEmpty()) {
    clearApplicationPalette();
  }
  if (QStyle *style = QApplication::style()) {
    style->polish(qApp);
    const QWidgetList widgets = QApplication::allWidgets();
    for (QWidget *widget : widgets) {
      style->polish(widget);
    }
  }
  notifyWidgets(QEvent::ApplicationPaletteChange);
  applied = scheme;
  fallback = needFallback;
}

void applyFont(const Config &cfg) {
  static bool overridden = false;
  const bool customSize = cfg.uiFontPointSize >= 6 && cfg.uiFontPointSize <= 48;
  const bool custom = !cfg.uiFontFamily.isEmpty() || customSize;
  if (!custom) {
    if (!overridden) {
      return;
    }
    QApplication::setFont(desktop().font);
    notifyWidgets(QEvent::ApplicationFontChange);
    overridden = false;
    return;
  }
  QFont font = desktop().font;
  if (!cfg.uiFontFamily.isEmpty()) {
    font.setFamily(cfg.uiFontFamily);
  }
  font.setPointSize(customSize ? cfg.uiFontPointSize : desktop().pointSize);
  if (QApplication::font() == font && overridden) {
    return;
  }
  QApplication::setFont(font);
  notifyWidgets(QEvent::ApplicationFontChange);
  overridden = true;
}

} // namespace

QFont desktopFont() { return desktop().font; }

int desktopPointSize() { return desktop().pointSize; }

void applyAppearance(const Config &cfg) {
  desktop();
  applyStyle(cfg.uiStyle.trimmed());
  QString scheme = cfg.uiColorScheme.trimmed().toLower();
  if (scheme != QLatin1String("light") && scheme != QLatin1String("dark")) {
    scheme.clear();
  }
  applyScheme(scheme);
  applyFont(cfg);
}
