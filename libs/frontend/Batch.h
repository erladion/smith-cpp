#pragma once

// Batches: a file of tasks run one after another, unattended, each in a task
// worktree of its own with a session of its own, then a report of how each
// went. Nothing is landed: the work waits on the task branches for review.
//
// The file is Markdown. Each "## name" heading starts a task, named as for
// /worktree; the text under it is the prompt. Text before the first heading
// goes with every task (e.g. "Run make check before you finish").

#include "core/Cancel.h"
#include "frontend/Worktrees.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

namespace Smith {

class Runtime;

struct BatchTask {
  QString name;
  QString prompt;
  // Where its heading is in the file.
  int line = 0;
};

struct Batch {
  QString preamble;
  QList<BatchTask> tasks;
};

// Throws SmithError naming every problem (bad or repeated names, empty tasks).
Batch parseBatch(const QString& text);

// Throws SmithError unless `repo` is in a git repository with no worktree for any of the tasks yet.
void checkBatch(const QString& repo, const Batch& batch);

struct BatchResult {
  BatchTask task;
  QString path;
  QString branch;
  QString session;
  // "stop", "max_steps", "length", "interrupted", "error", or "skipped" when it never started.
  QString outcome;
  QString error;
  qint64 elapsedMs = 0;
  int toolCalls = 0;
  WorktreeChanges changes;
  // Calls that changed files which run outside the sandbox later (build files, hooks…).
  QStringList runLater;
  // The agent's last answer.
  QString answer;
};

struct BatchOptions {
  // Stops the task under way; the ones after it are skipped.
  CancelPtr cancel;
  // A line about `task`'s progress (it started, a tool ran, it ended).
  std::function<void(const QString& task, const QString& line)> progress;
};

// Runs the tasks from the runtime's project, allowing every tool call (so
// only with a sandbox, outside tests). The runtime is back in that project
// afterwards.
QList<BatchResult> runBatch(const std::shared_ptr<Runtime>& runtime, const Batch& batch, const BatchOptions& options);

// The report, in Markdown: a table of the tasks, then each one's details.
QString batchReport(const QString& title, const QString& setup, qint64 elapsedMs, const QList<BatchResult>& results);

} // namespace Smith
