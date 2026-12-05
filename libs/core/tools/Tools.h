#pragma once

#include "core/Skills.h"
#include "core/Tool.h"

#include <functional>
#include <memory>

namespace Smith {

class BackgroundJobs;

// Shown as the approval reason when a read-only tool reads outside the project.
inline const QString OUTSIDE = QStringLiteral("Reads outside the project folder.");

ToolDef readFileTool();
ToolDef writeFileTool();
ToolDef editFileTool();
// Deleting and moving files, recorded so /undo can put them back.
ToolDef deleteFileTool();
ToolDef moveFileTool();
ToolDef listFilesTool();
ToolDef grepTool();
ToolDef globTool();

struct CommandAccess;

// Runs `command` with bash in the sandbox until it ends or `timeoutMs` passes,
// as bash does: the output, an error for a non-zero exit, a note when the
// sandbox looks to blame. `access` gives it more than commands get.
ToolResult runShellCommand(const QString& command, int timeoutMs, const ToolContext& ctx, const CommandAccess& access);

// `bash`; with `jobs`, it can also start commands in the background.
ToolDef bashTool(const std::shared_ptr<BackgroundJobs>& jobs = {});
// bash_output and bash_kill, for commands bash started in the background.
ToolList jobTools(const std::shared_ptr<BackgroundJobs>& jobs);

// The `skill` tool, for the skills found at startup.
ToolDef skillTool(const QList<Skill>& skills);

// The file, search and shell tools; bash can run commands in the background as `jobs` when given.
ToolList defaultTools(const std::shared_ptr<BackgroundJobs>& jobs = {});

// The `task` tool: hands an investigation, or with `workers` a piece of work, to a sub-agent and returns its report.
struct TaskInput {
  QString description;
  QString prompt;
  // The sub-agent may change files and run commands.
  bool write = false;
};
ToolDef taskTool(std::function<ToolResult(const TaskInput&, const ToolContext&)> run, bool workers = false);

// The `ask_user` tool.
struct Question {
  QString question;
  // Suggested answers; the user can also type their own.
  QStringList options;
};

// The user's answer: one of the options (by index) or their own words; Dismissed if they dismissed it.
struct Answer {
  enum class Kind { Dismissed, Option, Text };
  Kind kind = Kind::Dismissed;
  int option = 0;
  QString text;
};

inline const QString ASK_TOOL = QStringLiteral("ask_user");
inline const QString BASH_TOOL = QStringLiteral("bash");

ToolDef askTool(std::function<Answer(const Question&, const ToolContext&)> ask);

inline const QString SCREENSHOT_TOOL = QStringLiteral("screenshot");

// `screenshot`: starts a program on its own screen (Xvfb) in the sandbox,
// waits until it has drawn, and returns the picture. Needs Xvfb where
// commands run. `copies` gives the folder (on this machine) to keep a copy
// of each picture in, numbered; none if it's empty or not given.
ToolDef screenshotTool(std::function<QString()> copies = {});

inline const QString COMMIT_TOOL = QStringLiteral("commit");

// A file as it was before the agent first changed it; no content: it didn't exist.
struct Original {
  std::optional<QByteArray> content;
};

// What the commit tool needs from the agent. Files are absolute paths.
struct CommitHooks {
  // The file before the agent's file tools first changed it this session; nullopt if they haven't.
  std::function<std::optional<Original>(const QString& file)> original;
  // The files were committed as they are now.
  std::function<void(const QStringList& files)> committed;
};

// The `commit` tool: commits the files the model names, and only those, on
// the user's machine (the sandbox's .git is read-only). The approval prompt
// lists them, and always asks about one the agent didn't change itself or
// that already had changes of the user's.
ToolDef commitTool(CommitHooks hooks);

class Memory;

inline const QString REMEMBER_TOOL = QStringLiteral("remember");
inline const QString FORGET_TOOL = QStringLiteral("forget");

// `remember` and `forget`, for the project's memory (Memory.h). The model is
// told to use them only when the user asks; each call asks the user first.
ToolList memoryTools(const Memory& memory);

} // namespace Smith
