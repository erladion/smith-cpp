#pragma once

#include "core/ToolLog.h"

#include <QDateTime>
#include <QList>
#include <QString>

namespace Smith {

// Which logged calls a tool report covers.
struct ToolReportScope {
  int days = 30;
  // Only calls made in this folder or below it; empty for every folder.
  QString folder;
};

// A call read back from a tool log.
struct LoggedCall {
  QString session;
  QString cwd;
  ToolRun run;
  // The log kept only part of the output.
  bool cut = false;
};

// The calls in the logs in `dir` that fall in the scope, in the order each session made them.
QList<LoggedCall> readToolLogs(const QString& dir, const ToolReportScope& scope, const QDateTime& now = QDateTime::currentDateTimeUtc());

// How the tools fared: failures, bad arguments, refusals, wasted calls and
// bash commands a tool could have run. Errors are grouped by their shape,
// with paths, numbers and quoted text replaced, so code and file names stay out.
QString toolReport(const QList<LoggedCall>& calls, const ToolReportScope& scope);

// toolReport for the logs in the data folder.
QString toolReport(const ToolReportScope& scope);

// An error output's shape: what's left of its first line once paths,
// numbers and quoted text are replaced. Shell commands are known by the
// marker Smith adds after their output ("[Exit code 2]").
QString errorShape(const QString& output);

} // namespace Smith
