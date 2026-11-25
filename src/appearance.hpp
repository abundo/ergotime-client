#pragma once

#include "settings.hpp"

#include <QFont>

// Remember the desktop font and style on the first call, then apply cfg.
// An empty theme, style, or font leaves that part on the desktop default.
void applyAppearance(const Config &cfg);

QFont desktopFont();
int desktopPointSize();
