#include "frontend/Controller.h"

#include "core/Dirs.h"
#include "core/Errors.h"
#include "core/Mentions.h"
#include "core/Preferences.h"
#include "core/Reasoning.h"
#include "core/Tool.h"
#include "core/ToolReport.h"
#include "frontend/Commands.h"
#include "frontend/Duration.h"
#include "frontend/Greetings.h"
#include "frontend/Replay.h"
#include "frontend/Runtime.h"
#include "frontend/Worktrees.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace Smith {

namespace {

QString windowText(std::optional<int> contextSize) {
  return contextSize ? QLocale(QLocale::English).toString(*contextSize) + "-token context" : QString("context size unknown");
}

// How much of the context a review's diff may take, in characters (about three a token).
constexpr double REVIEW_SHARE = 0.4;
constexpr int REVIEW_CHARS_UNKNOWN = 60000;

const QString REVIEW_ASK =
    "Look for bugs, edge cases the change misses, error handling, security problems, and code that doesn't fit the code around it. Read "
    "the surrounding code where that helps; leave style alone unless it hurts clarity. For each problem give the file and line, what's "
    "wrong and what to change, the most serious first. If nothing needs changing, say so. This turn is a review: don't change files or "
    "run commands.";

// "/commit <message> -- <files>": the message, and the files after the last " -- ".
struct CommitArgs {
  QString message;
  QStringList files;
  // There was a "--": the files are named, possibly none.
  bool named = false;
};

// A path as /commit takes it: in double quotes when it has a space or a quote.
QString quotePath(const QString& path) {
  if (!path.isEmpty() && !path.contains(' ') && !path.contains('"')) {
    return path;
  }
  return '"' + QString(path).replace('"', "\\\"") + '"';
}

QStringList splitPaths(const QString& text) {
  QStringList paths;
  QString current;
  bool quoted = false;
  bool started = false;
  for (int i = 0; i < text.size(); i++) {
    const QChar c = text[i];
    if (quoted) {
      if (c == '\\' && i + 1 < text.size() && text[i + 1] == '"') {
        current += '"';
        i++;
      } else if (c == '"') {
        quoted = false;
      } else {
        current += c;
      }
    } else if (c == '"') {
      quoted = true;
      started = true;
    } else if (c.isSpace()) {
      if (started) {
        paths << current;
        current.clear();
        started = false;
      }
    } else {
      current += c;
      started = true;
    }
  }
  if (started) {
    paths << current;
  }
  return paths;
}

CommitArgs parseCommitArgs(const QString& arg) {
  const QString text = arg.trimmed();
  CommitArgs args;
  int split = -1;
  int skip = 0;
  if (text == "--" || text.startsWith("-- ")) {
    split = 0;
    skip = 2;
  } else if ((split = int(text.lastIndexOf(" -- "))) >= 0) {
    skip = 4;
  } else if (text.endsWith(" --")) {
    split = int(text.size()) - 3;
    skip = 3;
  }
  if (split < 0) {
    args.message = text;
    return args;
  }
  args.named = true;
  args.message = text.left(split).trimmed();
  args.files = splitPaths(text.mid(split + skip));
  return args;
}

// The uncommitted files among `all` the agent changed this session (paths relative to the repository's top).
QStringList changedBySession(const std::shared_ptr<Agent>& agent, const QString& top, const WorktreeChanges& all) {
  QSet<QString> changed;
  for (const ChangedFile& file : agent->sessionChanges().files) {
    changed.insert(QDir(top).relativeFilePath(file.file));
  }
  QStringList files;
  for (const FileChange& file : all.files) {
    if (changed.contains(file.path)) {
      files << file.path;
    }
  }
  return files;
}

QStringList fileLines(const WorktreeChanges& changes) {
  QStringList lines;
  for (const FileChange& file : changes.files) {
    lines << QString("  %1 %2  %3").arg(file.status).arg(file.path, file.binary ? QString("binary") : QString("+%1 −%2").arg(file.added).arg(file.removed));
  }
  return lines;
}

} // namespace

ControllerOptions controllerOptions(const std::shared_ptr<Runtime>& runtime) {
  ControllerOptions options;
  options.createAgent = [runtime](const AgentHooks& hooks, const std::optional<AgentSettings>& current) { return runtime->createAgent(hooks, current); };
  options.project = runtime->project();
  options.switchProject = [runtime](const QString& folder) { return runtime->switchProject(folder); };
  options.server = runtime->server();
  options.endpoints = runtime->config().endpoints;
  options.configFile = runtime->config().file;
  options.rememberedModel = &Runtime::rememberedModel;
  options.sandbox = runtime->sandbox();
  options.sessions = runtime->sessions();
  options.savePreferences = [runtime](const PreferenceUpdate& update) { runtime->savePreferences(update); };
  options.jobs = runtime->jobs();
  options.resumed = runtime->resumedHistory();
  options.resumedLastUsed = runtime->resumedLastUsed();
  options.warnings = runtime->warnings();
  return options;
}

Controller::Controller(QObject* pParent) : QObject(pParent) {
  // The agent calls these from its own threads.
  m_hooks.onEvent = [this](const AgentEvent& event) { QMetaObject::invokeMethod(this, [this, event]() { onEvent(event); }, Qt::QueuedConnection); };
  m_hooks.approve = [this](const ApprovalRequest& request) { return m_prompts.approve(request); };
  m_hooks.ask = [this](const Question& question) { return m_prompts.ask(question); };
  m_prompts.refuseWhen([this]() { return m_turns.interrupted(); });
  connect(&m_turns, &TurnRunner::changed, this, &Controller::changed);
}

Controller::~Controller() {
  close();
}

void Controller::attach(ControllerOptions options) {
  const ThemeSpec theme = m_options.theme;
  m_options = std::move(options);
  if (m_options.theme.name.isEmpty()) {
    m_options.theme = theme;
  }
  m_pServer = m_options.server;
  m_project = m_options.project;
  m_pAgent = m_options.createAgent(m_hooks, std::nullopt);
  if (m_options.jobs) {
    connect(m_options.jobs.get(), &BackgroundJobs::changed, this, &Controller::changed, Qt::QueuedConnection);
  }
  Q_EMIT changed();
}

void Controller::close() {
  if (m_closed) {
    return;
  }
  m_closed = true;
  m_turns.interrupt();
  m_prompts.close();
  m_turns.close();
}

// ---- the transcript ----

void Controller::start() {
  QList<Entry> entries{banner(!m_options.resumed.isEmpty(), m_options.resumedLastUsed)};
  for (const QString& warning : m_options.warnings) {
    entries.append(Entry::notice(NoticeLevel::Warn, warning));
  }
  entries.append(historyToEntries(m_options.resumed, m_project.tools));
  Q_EMIT startedOver(entries);
  Q_EMIT sessionsChanged();
  Q_EMIT projectChanged();
  refreshModels();
}

Entry Controller::banner(bool resumed, const std::optional<QDateTime>& lastUsed) const {
  const SessionControl& sessions = m_options.sessions;
  GreetingContext context;
  context.resumed = resumed;
  context.lastUsed = lastUsed;
  if (!resumed && sessions.list) {
    // A folder no other session has worked in gets its own welcome.
    const QString current = sessions.currentId();
    context.newFolder = true;
    for (const SessionInfo& info : sessions.list(false)) {
      if (info.id != current) {
        context.newFolder = false;
      }
    }
  }
  const QString id = sessions.currentId ? sessions.currentId() : QString();
  const QString name = sessions.currentName ? sessions.currentName() : QString();
  Entry entry;
  entry.kind = Entry::Kind::Banner;
  entry.model = m_pAgent->model();
  entry.server = m_pServer->label();
  entry.cwd = m_project.cwd;
  entry.session = name.isEmpty() ? id : name + " · " + id;
  entry.resumed = resumed;
  entry.sandboxActive = m_options.sandbox->active();
  entry.sandboxDescription = m_options.sandbox->describe(m_project.cwd);
  entry.instructions = m_project.instructions;
  for (const Skill& skill : m_project.skills) {
    entry.skills << skill.name;
  }
  entry.tools = m_project.customTools;
  if (matrix()) {
    entry.greeting = greeting(context);
  }
  return entry;
}

void Controller::startOver(bool resumed, const std::optional<QDateTime>& lastUsed, const QList<Entry>& entries) {
  QList<Entry> all{banner(resumed, lastUsed)};
  // Background jobs belong to the conversation that started them.
  const int stopped = m_options.jobs ? m_options.jobs->clear() : 0;
  if (stopped) {
    all.append(Entry::notice(NoticeLevel::Info, QString("Stopped %1 from the previous session.").arg(plural(stopped, "background job"))));
  }
  m_turns.forgetContext();
  Q_EMIT startedOver(all + entries);
  Q_EMIT sessionsChanged();
  Q_EMIT projectChanged();
  Q_EMIT changed();
}

void Controller::print(const Entry& entry) {
  Q_EMIT entryAdded(entry);
}

void Controller::notice(NoticeLevel level, const QString& text, bool monospace) {
  print(Entry::notice(level, text, monospace));
}

void Controller::onEvent(const AgentEvent& event) {
  if (m_closed) {
    return;
  }
  const std::optional<Entry> entry = m_turns.apply(event);
  Q_EMIT agentEvent(event, entry);
  Q_EMIT changed();
}

// ---- messages ----

void Controller::submit(const QString& value) {
  const QString text = value.trimmed();
  if (text.isEmpty() || !attached()) {
    return;
  }
  if (m_turns.busy()) {
    if (text.startsWith('/')) {
      notice(NoticeLevel::Warn, "Commands work once the agent is done. Your command is still in the input box.");
      Q_EMIT inputRestored(value);
    } else if (m_turns.agentRunning()) {
      // Delivered at the agent's next step, with what it attaches.
      const Attachments refs = reportAttachments(text);
      m_pAgent->queue(text, refs.images, refs.files);
    } else {
      Q_EMIT inputRestored(value);
    }
    Q_EMIT changed();
    return;
  }
  if (text.startsWith('/')) {
    runCommand(text);
    return;
  }
  sendMessage(text);
}

void Controller::sendMessage(const QString& text) {
  print(Entry::simple(Entry::Kind::User, text));
  const Attachments refs = reportAttachments(text);
  const std::shared_ptr<Agent> agent = m_pAgent;
  const QList<Image> images = refs.images;
  const QList<AttachedFile> files = refs.files;
  const bool planning = agent->planning();
  runTurn(
      planning ? "Planning…" : "Thinking…", [agent, text, images, files](const CancelPtr& cancel) { agent->send(text, cancel, images, files); },
      [this, planning]() { afterUserTurn(planning); }, true);
}

Attachments Controller::reportAttachments(const QString& text) {
  // Files it mentions with @, and image files it names, go along with it.
  const Attachments refs = attachmentsIn(text, m_project.cwd);
  if (!refs.attached.isEmpty()) {
    notice(NoticeLevel::Info, "Attached " + refs.attached.join(", ") + ".");
  }
  for (const QString& problem : refs.problems) {
    notice(NoticeLevel::Warn, problem);
  }
  return refs;
}

void Controller::afterUserTurn(bool planning) {
  const TurnStats& turn = m_turns.lastTurn();
  print(Entry::simple(Entry::Kind::Meta, turnSummary(turn.reason, turn.elapsedMs, turn.toolCalls)));
  if (turn.reason == "interrupted" && matrix()) {
    print(Entry::simple(Entry::Kind::Quote, INTERRUPTED));
  }
  Q_EMIT sessionsChanged();
  // The next queued task, if this one went well; else they wait in the input box.
  QStringList putBack;
  if (const std::optional<QString> next = m_turns.afterTurn(putBack)) {
    QMetaObject::invokeMethod(this, [this, task = *next]() { submit(task); }, Qt::QueuedConnection);
    return;
  }
  if (!putBack.isEmpty()) {
    notice(NoticeLevel::Warn, putBackText(putBack.size()));
    Q_EMIT inputAppended(putBack.join("\n\n"));
  }
  if (planning && turn.reason == "stop" && m_pAgent->planning()) {
    Q_EMIT pickerRequested("plan", {});
  }
}

void Controller::queueNext(const QString& value) {
  const QString text = value.trimmed();
  if (text.isEmpty() || !m_turns.agentRunning()) {
    return;
  }
  if (text.startsWith('/')) {
    notice(NoticeLevel::Warn, "Commands can't be queued. Yours is still in the input box, for when the agent is done.");
    Q_EMIT inputRestored(value);
    return;
  }
  m_turns.queueNext(text);
}

QString Controller::takeNext(int index) {
  return m_turns.takeNext(index);
}

void Controller::interrupt() {
  m_prompts.dismiss();
  m_turns.interrupt();
}

void Controller::carryOutPlan() {
  if (busy()) {
    return;
  }
  if (m_pAgent->planning()) {
    setPlanning(false);
  }
  submit(GO_AHEAD);
}

void Controller::runTurn(const QString& activity, std::function<void(const CancelPtr&)> work, std::function<void()> then, bool timed) {
  m_turns.runTurn(
      activity, m_pServer->baseUrl(), std::move(work),
      [this, then](const QString& error) {
        Q_EMIT turnEnded();
        if (!error.isEmpty()) {
          notice(NoticeLevel::Error, error);
        }
        // Messages the agent never got (interrupted, error, step limit) go back into the input.
        const QStringList undelivered = m_pAgent->takeQueued();
        if (!undelivered.isEmpty()) {
          notice(NoticeLevel::Warn, "Your queued message wasn't delivered, so it's back in the input box.");
          Q_EMIT inputAppended(undelivered.join("\n\n"));
        }
        if (then) {
          then();
        }
      },
      timed);
}

void Controller::runTask(const QString& activity, std::function<std::function<void()>()> work) {
  m_turns.runTask(activity, m_pServer ? m_pServer->baseUrl() : QString(), std::move(work),
                  [this](const QString& error) { notice(NoticeLevel::Error, error); });
}

void Controller::launch(std::function<void()> work, std::function<void()> finished) {
  m_turns.launch(std::move(work), std::move(finished));
}

// ---- commands ----

void Controller::runCommand(const QString& text) {
  static const QRegularExpression whitespace(R"(\s+)");
  QStringList parts = text.split(whitespace, Qt::SkipEmptyParts);
  const QString command = parts.takeFirst();
  const QString arg = parts.join(' ');
  if (m_appCommands && m_appCommands(command, arg)) {
    return;
  }
  if (command == "/exit" || command == "/quit") {
    Q_EMIT quitRequested();
  } else if (command == "/help") {
    notice(NoticeLevel::Info, m_help ? m_help() : commandHelp());
  } else if (command == "/again") {
    again(arg);
  } else if (command == "/new" || command == "/clear") {
    newSession(arg);
  } else if (command == "/sessions" || command == "/resume") {
    Q_EMIT pickerRequested("sessions", arg == "all" ? QString("all") : QString());
  } else if (command == "/name") {
    nameSession(arg);
  } else if (command == "/open") {
    Q_EMIT pickerRequested("open", {});
  } else if (command == "/endpoint") {
    if (arg.isEmpty()) {
      Q_EMIT pickerRequested("endpoint", {});
    } else {
      setEndpoint(arg);
    }
  } else if (command == "/model") {
    if (arg.isEmpty()) {
      Q_EMIT pickerRequested("model", {});
    } else {
      setModel(arg);
    }
  } else if (command == "/reasoning") {
    if (arg.isEmpty()) {
      Q_EMIT pickerRequested("reasoning", {});
    } else {
      setReasoning(arg);
    }
  } else if (command == "/thinking") {
    // The terminal takes it first; anywhere else the reasoning is folded away already.
    notice(NoticeLevel::Info, "Here the model's reasoning is always folded away. /thinking sets how the terminal shows it.");
  } else if (command == "/theme") {
    if (arg.isEmpty()) {
      pickTheme();
    } else {
      setTheme(arg);
    }
  } else if (command == "/plan") {
    if (!arg.isEmpty() && arg != "on" && arg != "off") {
      notice(NoticeLevel::Error, "Use /plan to switch plan mode, or /plan on or /plan off.");
    } else {
      setPlanning(arg.isEmpty() ? !m_pAgent->planning() : arg == "on");
    }
  } else if (command == "/diff") {
    showChanges();
  } else if (command == "/network") {
    if (arg == "on" || arg == "off") {
      setNetwork(arg == "on");
    } else if (m_options.sandbox->active()) {
      notice(NoticeLevel::Info, QString("Network is %1 for sandboxed commands. Use /network on or /network off.").arg(m_options.sandbox->network() ? "on" : "off"));
    } else {
      setNetwork(true);
    }
  } else if (command == "/permissions") {
    notice(NoticeLevel::Info, managePermissions(*m_pAgent->allowed(), arg));
  } else if (command == "/tool-report") {
    showToolReport(arg);
  } else if (command == "/undo") {
    undo();
  } else if (command == "/skills") {
    Q_EMIT pickerRequested("skills", {});
  } else if (command == "/jobs") {
    const QStringList words = arg.split(' ', Qt::SkipEmptyParts);
    if (words.value(0) == "stop" && words.size() > 1) {
      stopJob(words[1]);
    } else if (arg.isEmpty()) {
      Q_EMIT pickerRequested("jobs", {});
    } else {
      notice(NoticeLevel::Error, "Use /jobs to list background jobs, /jobs stop <id> or /jobs stop all to stop them.");
    }
  } else if (command == "/compact") {
    compact();
  } else if (command == "/review") {
    review(arg);
  } else if (command == "/commit") {
    commit(arg);
  } else if (command == "/remember") {
    remember(arg);
  } else if (command == "/memory") {
    showMemory();
  } else if (command == "/forget") {
    forget(arg);
  } else if (command == "/redpill") {
    // Not listed in /help.
    Q_EMIT redPill();
  } else {
    notice(NoticeLevel::Error, QString("Unknown command %1. Type /help for the list.").arg(command));
  }
}

void Controller::showToolReport(const QString& arg) {
  ToolReportScope scope;
  scope.folder = m_project.cwd;
  for (const QString& word : arg.split(' ', Qt::SkipEmptyParts)) {
    bool isNumber = false;
    const int days = word.toInt(&isNumber);
    if (word == "all") {
      scope.folder.clear();
    } else if (isNumber && days > 0) {
      scope.days = days;
    } else {
      notice(NoticeLevel::Error, "Use /tool-report for this folder's last 30 days, /tool-report 7 for the last 7, and add all for every folder.");
      return;
    }
  }
  notice(NoticeLevel::Info, toolReport(scope), true);
}

void Controller::setPlanning(bool on) {
  if (busy()) {
    return;
  }
  if (on == m_pAgent->planning()) {
    notice(NoticeLevel::Info, QString("Plan mode is already %1.").arg(on ? "on" : "off"));
    return;
  }
  m_pAgent->setPlanning(on);
  notice(NoticeLevel::Info, planModeText(on));
  Q_EMIT changed();
}

void Controller::setNetwork(bool on) {
  if (!attached()) {
    return;
  }
  const auto sandbox = m_options.sandbox;
  if (!sandbox->active()) {
    notice(NoticeLevel::Warn, QString("There is no sandbox, so commands already have full network access (%1).").arg(sandbox->reason()));
    return;
  }
  if (sandbox->network() == on) {
    notice(NoticeLevel::Info, QString("Network is already %1 for sandboxed commands.").arg(on ? "on" : "off"));
    return;
  }
  sandbox->setNetwork(on);
  const QString restart = sandbox->type() == SandboxType::Container
                              ? " The container was removed for that; the next command starts a new one, without what was installed in the old one."
                              : QString();
  notice(NoticeLevel::Info, QString("Sandboxed commands now have network %1.%2").arg(on ? "on" : "off", restart));
  Q_EMIT changed();
}

void Controller::setTheme(const QString& name) {
  QString problem;
  const std::optional<ThemeSpec> theme = findTheme(name, &problem);
  if (!theme) {
    notice(NoticeLevel::Error, problem);
    return;
  }
  m_options.theme = *theme;
  if (m_options.savePreferences) {
    m_options.savePreferences(PreferenceUpdate{{}, {}, {}, theme->name});
  } else {
    // Before there's a runtime (the desktop app starting).
    PreferenceChange change;
    change.theme = theme->name;
    savePreferences(change);
  }
  Q_EMIT themeChanged();
  notice(NoticeLevel::Info, QString("Theme: %1.%2").arg(theme->name, m_themeNote ? m_themeNote(*theme) : QString()));
}

void Controller::pickTheme() {
  for (const QString& problem : listThemes().problems) {
    notice(NoticeLevel::Warn, problem);
  }
  Q_EMIT pickerRequested("theme", {});
}

void Controller::showChanges() {
  if (!attached()) {
    return;
  }
  for (const Entry& entry : changesEntries(m_pAgent->sessionChanges(), m_project.cwd)) {
    print(entry);
  }
}

void Controller::undo() {
  if (busy()) {
    return;
  }
  const std::optional<UndoResult> result = m_pAgent->undo();
  if (!result) {
    notice(NoticeLevel::Info, "Nothing to undo.");
    return;
  }
  print(undoNotice(*result, m_project.cwd));
  Q_EMIT inputRestored(result->prompt);
  Q_EMIT changed();
}

void Controller::compact() {
  if (busy()) {
    return;
  }
  m_turns.setCompacting(true);
  const std::shared_ptr<Agent> agent = m_pAgent;
  runTurn("Compacting…", [agent](const CancelPtr& cancel) { agent->compactNow(cancel); });
}

void Controller::review(const QString& ref) {
  if (busy()) {
    return;
  }
  const QString cwd = m_project.cwd;
  runTask("Reading the changes…", [this, cwd, ref]() -> std::function<void()> {
    const QString base = ref.isEmpty() ? QString("HEAD") : forkPoint(cwd, ref);
    const WorktreeChanges changes = changesSince(cwd, base);
    return [this, ref, base, changes]() {
      const QString what = ref.isEmpty() ? QString("the uncommitted changes")
                                         : QString("everything since this branch left %1 (%2), committed or not").arg(ref, base.left(7));
      if (changes.files.isEmpty()) {
        notice(NoticeLevel::Info, ref.isEmpty() ? QString("Nothing to review: there are no uncommitted changes. /review <branch> reviews "
                                                          "everything since this branch left another one.")
                                                : QString("Nothing to review: nothing differs from where this branch left %1.").arg(ref));
        return;
      }
      const std::optional<int> limit = m_pAgent->contextLimit();
      const int budget = limit ? int(*limit * REVIEW_SHARE * 3) : REVIEW_CHARS_UNKNOWN;
      const bool cut = changes.diff.size() > budget;
      QString text = QString("Review %1. The diff is attached.\n\nFiles:\n%2\n\n").arg(what, fileLines(changes).join('\n'));
      if (cut) {
        text += "The diff is too long to attach whole, so it stops partway: read the files it doesn't reach.\n\n";
      }
      text += REVIEW_ASK;
      const QList<AttachedFile> files{AttachedFile{"changes.diff", cut ? changes.diff.left(budget) : changes.diff, cut}};
      print(Entry::simple(Entry::Kind::User, ref.isEmpty() ? QString("/review") : "/review " + ref));
      notice(NoticeLevel::Info, QString("Reviewing %1: %2.").arg(what, changeSummary(changes)));
      const std::shared_ptr<Agent> agent = m_pAgent;
      runTurn(
          "Reviewing…", [agent, text, files](const CancelPtr& cancel) { agent->review(text, cancel, files); },
          [this]() { afterUserTurn(false); }, true);
    };
  });
}

void Controller::commit(const QString& arg) {
  if (busy()) {
    return;
  }
  const CommitArgs args = parseCommitArgs(arg);
  const QString cwd = m_project.cwd;
  const std::shared_ptr<Agent> agent = m_pAgent;
  if (args.named && args.files.isEmpty()) {
    notice(NoticeLevel::Error, "Name the files to commit after --.");
    return;
  }
  if (!args.message.isEmpty()) {
    runTask("Committing…", [this, cwd, agent, args]() -> std::function<void()> {
      const QString top = gitTop(cwd);
      const QStringList files = args.named ? args.files : changedBySession(agent, top, changesSince(top, "HEAD"));
      if (files.isEmpty()) {
        throw SmithError("The agent hasn't changed any uncommitted files in this session, so name the ones to commit: /commit <message> -- "
                         "<files>. /commit alone lists what's uncommitted.");
      }
      const QString commit = commitFiles(top, args.message, files);
      QStringList absolute;
      for (const QString& file : files) {
        absolute << QDir::cleanPath(top + "/" + file);
      }
      agent->committed(absolute);
      const QString branch = currentBranch(top);
      return [this, commit, branch, args, files]() {
        const QString land = branch.startsWith(TASK_BRANCH_PREFIX) ? QString(" /land brings it to your branch.") : QString();
        notice(NoticeLevel::Info, QString("Committed %1%2: %3 (%4).%5\n%6")
                                      .arg(commit, branch.isEmpty() ? QString() : " on " + branch, args.message, plural(int(files.size()), "file"), land,
                                           "  " + files.join("\n  ")));
        Q_EMIT sessionsChanged();
      };
    });
    return;
  }
  // The model suggests a message; it goes in the input box with the files, to edit.
  const QString request = firstRequest(agent->messages());
  const CancelPtr closing = m_turns.closing();
  runTask("Reading the changes…", [this, cwd, agent, args, request, closing]() -> std::function<void()> {
    const QString top = gitTop(cwd);
    const WorktreeChanges all = changesSince(top, "HEAD");
    QStringList chosen = args.named ? args.files : changedBySession(agent, top, all);
    // Nothing of the agent's: everything uncommitted, for the user to pick from.
    const bool everything = !args.named && chosen.isEmpty();
    if (everything) {
      for (const FileChange& file : all.files) {
        chosen << file.path;
      }
    }
    const WorktreeChanges changes = chosen.isEmpty() ? WorktreeChanges{} : changesSince(top, "HEAD", chosen);
    QStringList unchanged;
    for (const QString& file : chosen) {
      if (std::none_of(changes.files.begin(), changes.files.end(), [&](const FileChange& change) { return change.path == QDir::cleanPath(file); })) {
        unchanged << file;
      }
    }
    if (!unchanged.isEmpty()) {
      throw SmithError(QString("Nothing to commit in %1: no changes since the last commit.").arg(unchanged.join(", ")));
    }
    QStringList left;
    for (const FileChange& file : all.files) {
      if (!chosen.contains(file.path)) {
        left << file.path;
      }
    }
    const Worktree checkout{top, currentBranch(top), {}, false, {}, 0};
    const QString suggested = changes.files.isEmpty() ? QString() : suggestCommitMessage(agent, checkout, changes, request, closing);
    return [this, changes, chosen, left, everything, suggested, checkout]() {
      if (changes.files.isEmpty()) {
        notice(NoticeLevel::Info, "Nothing to commit: there are no uncommitted changes.");
        return;
      }
      QString text = QString("To commit%1: %2\n%3")
                         .arg(checkout.branch.isEmpty() ? QString() : " on " + checkout.branch, changeSummary(changes), fileLines(changes).join('\n'));
      if (everything) {
        text += "\nThe agent hasn't changed any of these in this session, so that's everything uncommitted: take out what isn't for this commit.";
      } else if (!left.isEmpty()) {
        text += QString("\nLeft out, as the agent didn't change them in this session: %1. Add any after -- to commit them too.").arg(left.join(", "));
      }
      text += "\nThe command is in the input box: edit the message, or the files after --, then press enter.";
      notice(NoticeLevel::Info, text);
      QStringList quoted;
      for (const QString& file : chosen) {
        quoted << quotePath(file);
      }
      Q_EMIT inputRestored(QString("/commit %1 -- %2").arg(suggested, quoted.join(' ')));
    };
  });
}

// ---- memory ----

namespace {

const QString MEMORY_OFF = "Memory is off: the config file (%1) has \"memory\": false.";

} // namespace

void Controller::remember(const QString& text) {
  if (!m_project.memory) {
    notice(NoticeLevel::Error, MEMORY_OFF.arg(tildify(m_options.configFile)));
    return;
  }
  if (text.trimmed().isEmpty()) {
    showMemory();
    return;
  }
  try {
    Memory memory = *m_project.memory;
    const QString entry = memory.prepare(text);
    if (!memory.add(text)) {
      notice(NoticeLevel::Info, "That's in memory already.");
      return;
    }
    notice(NoticeLevel::Info, QString("Remembered for %1: %2\nSessions started from now on (/new too) begin with it; this one doesn't know it yet.")
                                  .arg(tildify(memory.root()), entry));
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, errorMessage(error));
  }
}

void Controller::showMemory() {
  if (!m_project.memory) {
    notice(NoticeLevel::Info, MEMORY_OFF.arg(tildify(m_options.configFile)));
    return;
  }
  const Memory& memory = *m_project.memory;
  const QStringList entries = memory.entries();
  if (entries.isEmpty()) {
    notice(NoticeLevel::Info, QString("Nothing is remembered for %1 yet. /remember <text> saves something, or ask the model to remember it.")
                                  .arg(tildify(memory.root())));
    return;
  }
  QStringList lines{QString("Remembered for %1 (in %2):").arg(tildify(memory.root()), tildify(memory.file()))};
  for (int i = 0; i < entries.size(); i++) {
    lines << QString("  %1. %2").arg(i + 1).arg(entries[i]);
  }
  lines << "/forget <number> removes one. Each session starts with these, so they take up context on every request.";
  notice(NoticeLevel::Info, lines.join('\n'));
}

void Controller::forget(const QString& which) {
  if (!m_project.memory) {
    notice(NoticeLevel::Error, MEMORY_OFF.arg(tildify(m_options.configFile)));
    return;
  }
  const QString wanted = which.trimmed();
  if (wanted.isEmpty()) {
    notice(NoticeLevel::Error, "Say what to forget: /forget <number> (/memory numbers them), or a part of the entry's text.");
    return;
  }
  try {
    Memory memory = *m_project.memory;
    bool isNumber = false;
    const int number = wanted.toInt(&isNumber);
    const QString entry = memory.remove(isNumber ? number - 1 : memory.find(wanted));
    notice(NoticeLevel::Info, "Forgot: " + entry);
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, errorMessage(error));
  }
}

void Controller::stopJob(const QString& id) {
  const auto jobs = m_options.jobs;
  if (!jobs) {
    notice(NoticeLevel::Info, "Background jobs aren't available here.");
    return;
  }
  if (id == "all") {
    const int stopped = jobs->stopAll();
    notice(NoticeLevel::Info, stopped ? QString("Stopped %1.").arg(plural(stopped, "background job")) : QString("No background jobs are running."));
    Q_EMIT changed();
    return;
  }
  runTask("Stopping " + id + "…", [this, jobs, id]() -> std::function<void()> {
    const JobStatus status = jobs->stop(id);
    return [this, id, status]() { notice(NoticeLevel::Info, QString("Stopped %1 (%2).").arg(id, describeJob(status))); };
  });
}

// ---- what the agent talks to ----

void Controller::setModel(const QString& id) {
  if (busy() || id.isEmpty() || id == m_pAgent->model()) {
    return;
  }
  switchModel(id);
}

void Controller::switchModel(const QString& id) {
  const ServerPtr server = m_pServer;
  runTask(QString("Checking %1…").arg(id), [this, server, id, closing = m_turns.closing()]() -> std::function<void()> {
    const std::optional<int> contextSize = server->contextSize(id, closing);
    return [this, server, id, contextSize]() {
      m_pAgent->setModel(id, contextSize);
      m_options.savePreferences(PreferenceUpdate{server, id, {}});
      notice(NoticeLevel::Info, QString("Switched to %1 (%2).").arg(id, windowText(contextSize)));
    };
  });
}

void Controller::setReasoning(const QString& level) {
  if (busy()) {
    return;
  }
  if (!isReasoningLevel(level)) {
    notice(NoticeLevel::Error, QString("Unknown reasoning level \"%1\". Use one of: %2.").arg(level, REASONING_LEVELS.join(", ")));
    return;
  }
  if (level == m_pAgent->reasoning()) {
    return;
  }
  m_pAgent->setReasoning(level);
  m_options.savePreferences(PreferenceUpdate{m_pServer, {}, level});
  notice(NoticeLevel::Info, QString("Reasoning: %1 (%2).").arg(level, reasoningHint(level)));
  Q_EMIT changed();
}

void Controller::setEndpoint(const QString& name, const QString& preferredModel) {
  if (busy()) {
    return;
  }
  const Endpoint* found = nullptr;
  QStringList known;
  for (const Endpoint& endpoint : m_options.endpoints) {
    known << endpoint.name;
    if (endpoint.name == name) {
      found = &endpoint;
    }
  }
  if (!found) {
    notice(NoticeLevel::Error, QString("Unknown endpoint \"%1\". Configured: %2.").arg(name, known.isEmpty() ? QString("none") : known.join(", ")));
    return;
  }
  if (name == m_pServer->name() && preferredModel.isEmpty()) {
    return;
  }
  const Endpoint chosen = *found;
  const auto remembered = m_options.rememberedModel;
  runTask(QString("Connecting to %1…").arg(name), [this, chosen, preferredModel, remembered, closing = m_turns.closing()]() -> std::function<void()> {
    const ServerPtr next = Server::fromEndpoint(chosen);
    const QString model = next->chooseModel({preferredModel, remembered ? remembered(next->baseUrl()) : QString()}, closing);
    const std::optional<int> contextSize = next->contextSize(model, closing);
    return [this, next, model, contextSize]() {
      m_pAgent->setModel(model, contextSize, next);
      m_pServer = next;
      m_models.clear();
      Q_EMIT modelsChanged();
      refreshModels();
      m_options.savePreferences(PreferenceUpdate{next, model, {}});
      notice(NoticeLevel::Info, QString("Connected to %1, using %2 (%3).").arg(next->label(), model, windowText(contextSize)));
    };
  });
}

void Controller::refreshModels(bool fresh) {
  if (!m_pServer) {
    return;
  }
  const ServerPtr server = m_pServer;
  auto models = std::make_shared<QList<ModelInfo>>();
  launch(
      [server, models, fresh, closing = m_turns.closing()]() {
        try {
          *models = server->listModels(fresh, closing);
        } catch (const std::exception&) {
          // Completion and the picker then offer only the current model.
        }
      },
      [this, server, models]() {
        if (server == m_pServer) {
          m_models = *models;
          Q_EMIT modelsChanged();
        }
      });
}

// ---- sessions and projects ----

std::optional<QList<Entry>> Controller::enterProject(const QString& folder) {
  ProjectView next;
  try {
    next = m_options.switchProject(folder);
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, errorMessage(error));
    return std::nullopt;
  }
  const AgentSettings current{m_pServer, m_pAgent->model(), m_pAgent->reasoning(), m_pAgent->contextLimit(), m_pAgent->planning()};
  m_project = next;
  m_pAgent = m_options.createAgent(m_hooks, current);
  QList<Entry> notes;
  for (const QString& warning : next.warnings) {
    notes.append(Entry::notice(NoticeLevel::Warn, warning));
  }
  if (next.cwd == homeDir() || next.cwd == "/") {
    notes.append(Entry::notice(NoticeLevel::Warn, QString("The project is now %1: the agent can change anything under it.").arg(next.cwd)));
  }
  return notes;
}

bool Controller::newSession(const QString& folder, const QList<Entry>& extra) {
  if (busy()) {
    return false;
  }
  const QString previous = m_options.sessions.currentId();
  QList<Entry> notes;
  if (!folder.isEmpty()) {
    const std::optional<QList<Entry>> entered = enterProject(folder);
    if (!entered) {
      return false;
    }
    notes = *entered;
  } else {
    m_pAgent->loadConversation({});
  }
  m_options.sessions.startNew(m_pAgent->model(), m_pServer->name());
  const QString where = folder.isEmpty() ? QString() : " in " + tildify(m_project.cwd);
  notes.prepend(Entry::notice(NoticeLevel::Info,
                              QString("Started a new session%1. The previous one is %2; /sessions lists this folder's sessions.").arg(where, previous)));
  startOver(false, std::nullopt, notes + extra);
  return true;
}

void Controller::again(const QString& which) {
  if (busy() || !m_options.sessions.start) {
    return;
  }
  std::optional<SessionStart> start;
  try {
    start = m_options.sessions.start(which);
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, errorMessage(error));
    return;
  }
  if (!start || start->message.trimmed().isEmpty()) {
    notice(NoticeLevel::Info, QString("%1 has no message to start again from.").arg(which.isEmpty() ? QString("This session") : "\"" + which + "\""));
    return;
  }
  // Its own folder, unless that's this one or gone.
  const bool elsewhere = !start->cwd.isEmpty() && start->cwd != m_project.cwd && QFileInfo(start->cwd).isDir();
  if (newSession(elsewhere ? start->cwd : QString(),
                 {Entry::notice(NoticeLevel::Info, "Its first message is in the input box: edit it, or press enter to send it as it is.")})) {
    Q_EMIT inputRestored(start->message);
  }
}

void Controller::resumeIn(const QString& folder, const QList<Entry>& extra) {
  for (const SessionInfo& session : m_options.sessions.list(true)) {
    if (session.cwd == folder) {
      if (session.id != m_options.sessions.currentId()) {
        openSession(session.id, folder, extra);
      }
      return;
    }
  }
  newSession(folder, extra);
}

void Controller::openSession(const QString& id, const QString& folder, const QList<Entry>& extra) {
  if (busy() || id == m_options.sessions.currentId()) {
    return;
  }
  QList<Entry> notes;
  if (!folder.isEmpty() && folder != m_project.cwd) {
    if (!pathExists(folder)) {
      notice(NoticeLevel::Error, QString("That session's folder, %1, doesn't exist anymore.").arg(folder));
      return;
    }
    const std::optional<QList<Entry>> entered = enterProject(folder);
    if (!entered) {
      return;
    }
    notes.append(Entry::notice(NoticeLevel::Info, QString("Now working in %1.").arg(tildify(folder))));
    notes.append(*entered);
  }
  OpenedSession opened;
  try {
    opened = m_options.sessions.open(id);
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, QString("Could not open session %1: %2").arg(id, errorMessage(error)));
    return;
  }
  m_pAgent->loadConversation(opened.messages);
  startOver(true, opened.lastUsed, notes + extra + historyToEntries(opened.messages, m_project.tools));

  // Continue on the endpoint and model the session last used, when they're available.
  bool configured = false;
  for (const Endpoint& endpoint : m_options.endpoints) {
    configured = configured || endpoint.name == opened.endpoint;
  }
  if (!opened.endpoint.isEmpty() && opened.endpoint != m_pServer->name() && configured) {
    setEndpoint(opened.endpoint, opened.model);
  } else if (!opened.model.isEmpty() && opened.model != m_pAgent->model()) {
    const ServerPtr server = m_pServer;
    const QString model = opened.model;
    runTask(QString("Checking %1…").arg(model), [this, server, model, closing = m_turns.closing()]() -> std::function<void()> {
      bool served = false;
      try {
        for (const ModelInfo& info : server->listModels(false, closing)) {
          served = served || info.id == model;
        }
      } catch (const std::exception&) {
        served = false;
      }
      return [this, served, model, server]() {
        if (served) {
          switchModel(model);
        } else {
          notice(NoticeLevel::Warn,
                 QString("This session used %1, which %2 doesn't serve; continuing with %3.").arg(model, server->label(), m_pAgent->model()));
        }
      };
    });
  }
}

void Controller::deleteSession(const QString& id, const QString& name) {
  try {
    m_options.sessions.remove(id);
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, "Could not delete the session: " + errorMessage(error));
    return;
  }
  notice(NoticeLevel::Info, QString("Deleted the session \"%1\" (%2), its tool log and screenshots.").arg(name.isEmpty() ? id : name, id));
  Q_EMIT sessionsChanged();
}

void Controller::nameSession(const QString& value) {
  const QString name = value.trimmed();
  if (name.isEmpty()) {
    const QString current = m_options.sessions.currentName();
    notice(NoticeLevel::Info, current.isEmpty() ? QString("This session has no name yet. /name <name> gives it one; until then, listings use its first message.")
                                                : QString("This session is named \"%1\". /name <new name> renames it.").arg(current));
    return;
  }
  try {
    m_options.sessions.rename(m_options.sessions.currentId(), name);
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, "Could not rename the session: " + errorMessage(error));
    return;
  }
  static const QRegularExpression whitespace(R"(\s)");
  const QString resume = whitespace.match(name).hasMatch() ? QString("smith --resume \"%1\"").arg(name) : "smith --resume " + name;
  notice(NoticeLevel::Info, QString("Named this session \"%1\". Resume it from anywhere with: %2").arg(name, resume));
  Q_EMIT sessionsChanged();
}

void Controller::renameSession(const QString& id, const QString& oldName, const QString& value) {
  const QString name = value.trimmed();
  if (name.isEmpty() || name == oldName) {
    return;
  }
  if (id == m_options.sessions.currentId()) {
    nameSession(name);
    return;
  }
  try {
    m_options.sessions.rename(id, name);
  } catch (const std::exception& error) {
    notice(NoticeLevel::Error, "Could not rename the session: " + errorMessage(error));
    return;
  }
  notice(NoticeLevel::Info, QString("Renamed \"%1\" to \"%2\".").arg(oldName, name));
  Q_EMIT sessionsChanged();
}

} // namespace Smith
