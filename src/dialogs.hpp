#pragma once

#include "domain.hpp"
#include "settings.hpp"
#include "store.hpp"

#include <QWidget>

#include <functional>
#include <optional>

class QTableWidget;

// Returns nullopt when the user cancels. preview runs when the appearance
// controls change, and again with the original config if the dialog is
// cancelled after a preview.
std::optional<Config>
showSettingsDialog(QWidget *parent, const Config &cfg,
                   const std::function<void(const Config &)> &preview = {});

// Row heights follow the current font. Call this after the font changes.
void refitCommentRowHeights(QTableWidget *table);

// Returns true when a report was saved or deleted.
bool showReportDialog(QWidget *parent, Store &store, const Report *existing,
                      const QDate &defaultDate);

// server is null when that copy could not be loaded. UseServer is not
// returned in that case.
enum class ConflictChoice { KeepLocal, UseServer, Later };
ConflictChoice showConflictDialog(QWidget *parent, Store &store,
                                  const Report &local, const Report *server);

// Project column stays one line. The comment column edits as several lines.
void configureProjectCommentTable(QTableWidget *table);

// Write an open comment editor back onto its cell. QPlainTextEdit keeps
// focus on its viewport, so moving focus to the table does not commit.
void commitOpenCommentEditor(QTableWidget *table);
