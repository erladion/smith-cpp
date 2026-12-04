#include "frontend/Batch.h"

#include "core/Agent.h"
#include "core/Dirs.h"
#include "core/Errors.h"
#include "core/Tool.h"
#include "frontend/Duration.h"
#include "frontend/Runtime.h"

#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>

namespace Smith {

namespace {

// Enough of the last answer for a report read in the morning.
constexpr int ANSWER_CHARS = 1500;

QString shortOutcome(const BatchResult& result) {
  if (result.outcome == "stop") {
    return "Done";
  }
  if (result.outcome == "max_steps") {
    return "Step limit";
  }
  if (result.outcome == "length") {
    return "Cut off";
  }
  if (result.outcome == "interrupted") {
    return "Interrupted";
  }
  if (result.outcome == "skipped") {
    return "Not run";
  }
  return "Error";
}

QString quoted(const QString& text) {
  QStringList lines;
  for (const QString& line : text.split('\n')) {
    lines << (line.isEmpty() ? QString(">") : "> " + line);
  }
  return lines.join('\n');
}

QString lastAnswer(const Messages& messages) {
  for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
    if (messageRole(*it) == "assistant") {
      const QString text = messageText(*it).trimmed();
      if (!text.isEmpty()) {
        return text;
      }
    }
  }
  return {};
}

} // namespace

Batch parseBatch(const QString& text) {
  static const QRegularExpression heading(R"(^##\s+(.*?)\s*$)");
  static const QRegularExpression fence(R"(^\s*(```|~~~))");
  Batch batch;
  QStringList preamble;
  QStringList body;
  bool inFence = false;
  auto finish = [&]() {
    if (!batch.tasks.isEmpty()) {
      batch.tasks.last().prompt = body.join('\n').trimmed();
    }
    body.clear();
  };
  const QStringList lines = text.split('\n');
  for (int i = 0; i < lines.size(); i++) {
    const QString& line = lines[i];
    if (fence.match(line).hasMatch()) {
      inFence = !inFence;
    }
    const QRegularExpressionMatch match = inFence ? QRegularExpressionMatch() : heading.match(line);
    if (match.hasMatch()) {
      finish();
      batch.tasks.append(BatchTask{match.captured(1), {}, i + 1});
    } else if (batch.tasks.isEmpty()) {
      preamble << line;
    } else {
      body << line;
    }
  }
  finish();
  batch.preamble = preamble.join('\n').trimmed();

  QStringList problems;
  QSet<QString> seen;
  for (const BatchTask& task : batch.tasks) {
    try {
      checkTaskName(task.name);
    } catch (const std::exception& error) {
      problems << QString("line %1: %2").arg(task.line).arg(errorMessage(error));
    }
    if (seen.contains(task.name)) {
      problems << QString("line %1: there's already a task named \"%2\".").arg(task.line).arg(task.name);
    }
    seen.insert(task.name);
    if (task.prompt.isEmpty()) {
      problems << QString("line %1: \"%2\" says nothing to do.").arg(task.line).arg(task.name);
    }
  }
  if (batch.tasks.isEmpty()) {
    problems << "There are no tasks: each one starts with a \"## name\" heading, the prompt under it.";
  }
  if (!problems.isEmpty()) {
    throw SmithError("The batch file has problems:\n  " + problems.join("\n  "));
  }
  return batch;
}

void checkBatch(const QString& repo, const Batch& batch) {
  mainCheckout(repo);
  QStringList problems;
  for (const Worktree& worktree : listWorktrees(repo)) {
    for (const BatchTask& task : batch.tasks) {
      if (worktree.task == task.name) {
        problems << QString("\"%1\" has a worktree already (%2): land or drop it, or name the task differently.").arg(task.name, tildify(worktree.path));
      }
    }
  }
  if (!problems.isEmpty()) {
    throw SmithError(problems.join('\n'));
  }
}

QList<BatchResult> runBatch(const std::shared_ptr<Runtime>& runtime, const Batch& batch, const BatchOptions& options) {
  const QString repo = runtime->projectCwd();
  const AgentSettings settings{runtime->server(), runtime->model(), runtime->reasoning(), runtime->contextSize(), false};
  auto progress = [&](const QString& task, const QString& line) {
    if (options.progress) {
      options.progress(task, line);
    }
  };
  QList<BatchResult> results;
  for (int index = 0; index < batch.tasks.size(); index++) {
    const BatchTask& task = batch.tasks[index];
    BatchResult result;
    result.task = task;
    if (cancelled(options.cancel)) {
      result.outcome = "skipped";
      results.append(result);
      continue;
    }
    QElapsedTimer clock;
    clock.start();
    std::optional<Worktree> worktree;
    try {
      const CreatedWorktree created = createTaskWorktree(repo, task.name);
      worktree = created.worktree;
      result.path = created.worktree.path;
      result.branch = created.worktree.branch;
      runtime->switchProject(result.path);
      runtime->sessions().startNew(settings.model, settings.server->name());
      runtime->session()->rename(task.name);
      result.session = runtime->session()->id();
      progress(task.name, QString("started (%1 of %2), on %3 from %4").arg(index + 1).arg(batch.tasks.size()).arg(result.branch, created.from));

      // Tools can run on threads of their own.
      QMutex lock;
      QString reason = "stop";
      AgentHooks hooks;
      hooks.onEvent = [&](const AgentEvent& event) {
        QMutexLocker guard(&lock);
        if (const auto* tool = std::get_if<Event::ToolEnd>(&event)) {
          result.toolCalls++;
          progress(task.name, QString("%1 %2 %3").arg(tool->isError ? "✗" : "✓", tool->name, tool->summary));
        } else if (const auto* notice = std::get_if<Event::Notice>(&event)) {
          progress(task.name, notice->text);
        } else if (const auto* done = std::get_if<Event::Done>(&event)) {
          reason = doneReasonName(done->reason);
        }
      };
      hooks.approve = [&](const ApprovalRequest& request) {
        if (!request.warning.isEmpty()) {
          QMutexLocker guard(&lock);
          result.runLater << QString("%1 %2").arg(request.tool, request.summary);
        }
        return ApprovalDecision::Allow;
      };
      const std::shared_ptr<Agent> agent = runtime->createAgent(hooks, settings);
      agent->send(batch.preamble.isEmpty() ? task.prompt : batch.preamble + "\n\n" + task.prompt, options.cancel);
      result.outcome = cancelled(options.cancel) ? QString("interrupted") : reason;
      result.answer = lastAnswer(agent->messages());
    } catch (const AbortError&) {
      result.outcome = "interrupted";
    } catch (const std::exception& error) {
      result.outcome = "error";
      result.error = describeError(error, settings.server ? settings.server->baseUrl() : QString());
    }
    result.elapsedMs = clock.elapsed();
    if (worktree) {
      try {
        result.changes = worktreeChanges(*worktree);
      } catch (const std::exception&) {
        // The report says what it can.
      }
    }
    progress(task.name, turnSummary(result.outcome, result.elapsedMs, result.toolCalls) + " · " + changeSummary(result.changes) +
                            (result.error.isEmpty() ? QString() : "\n" + result.error));
    results.append(result);
  }
  runtime->switchProject(repo);
  return results;
}

QString batchReport(const QString& title, const QString& setup, qint64 elapsedMs, const QList<BatchResult>& results) {
  int done = 0;
  for (const BatchResult& result : results) {
    done += result.outcome == "stop" ? 1 : 0;
  }
  QStringList out;
  out << "# " + title << "";
  out << QString("%1 · %2 · %3 of %4 done").arg(setup, formatDuration(elapsedMs)).arg(done).arg(results.size()) << "";
  out << "| Task | Outcome | Time | Changes |" << "|---|---|---|---|";
  for (const BatchResult& result : results) {
    out << QString("| %1 | %2 | %3 | %4 |")
               .arg(result.task.name, shortOutcome(result), result.outcome == "skipped" ? QString() : formatDuration(result.elapsedMs),
                    result.outcome == "skipped" ? QString() : changeSummary(result.changes));
  }
  for (const BatchResult& result : results) {
    out << "" << "## " + result.task.name << "";
    if (result.outcome == "skipped") {
      out << "Not run: the batch was stopped before it.";
      continue;
    }
    out << turnSummary(result.outcome, result.elapsedMs, result.toolCalls) + " · " + changeSummary(result.changes) + "  ";
    if (!result.path.isEmpty()) {
      out << QString("Worktree %1, branch %2, session %3").arg(tildify(result.path), result.branch, result.session);
    }
    if (!result.error.isEmpty()) {
      out << "" << "Error: " + result.error;
    }
    if (!result.runLater.isEmpty()) {
      out << "" << "**Changed files that run outside the sandbox later.** Check them before you build or run anything in the worktree:";
      for (const QString& call : result.runLater) {
        out << "- " + call;
      }
    }
    if (!result.changes.files.isEmpty()) {
      out << "" << "Files:" << "";
      for (const FileChange& file : result.changes.files) {
        out << QString("- %1 `%2` %3").arg(file.status).arg(file.path, file.binary ? QString("binary") : QString("+%1 −%2").arg(file.added).arg(file.removed));
      }
    }
    if (!result.answer.isEmpty()) {
      const bool cut = result.answer.size() > ANSWER_CHARS;
      out << "" << "The agent's last answer:" << "" << quoted(result.answer.left(ANSWER_CHARS) + (cut ? "…" : ""));
    }
  }
  out << "" << "---" << ""
      << "Nothing was landed. In the repository, /worktrees shows each task's diff and lands or drops it; in a task's worktree, smith -c "
         "continues its session.";
  return out.join('\n') + "\n";
}

} // namespace Smith
