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

// Move the comment table onto customerId. The same project is kept, then a
// project with the same name, then that customer's default project.
Report commentsMovedToCustomer(Store &store, QTableWidget *table,
                               qint64 customerId);

// server is null when that copy could not be loaded. Use this under a column
// keeps that copy. UseServer is not returned when server is null.
enum class ConflictChoice { KeepLocal, UseServer, Later };
ConflictChoice showConflictDialog(QWidget *parent, Store &store,
                                  const Report &local, const Report *server);

// Project column stays one line. The comment column edits as several lines.
void configureProjectCommentTable(QTableWidget *table);

// Write an open comment editor back onto its cell. QPlainTextEdit keeps
// focus on its viewport, so moving focus to the table does not commit.
void commitOpenCommentEditor(QTableWidget *table);
