// The Controller both apps drive: messages and turns, the queues, plan mode,
// commands and sessions, against the fake server, with no UI at all.

#include "FakeServer.h"
#include "TestUtil.h"

#include "core/History.h"
#include "core/Sandbox.h"
#include "core/tools/Tools.h"
#include "frontend/Controller.h"
#include <QJsonDocument>
#include <QJsonObject>

using namespace Smith;
using namespace TestUtil;

class TestController : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void init();
  void cleanup();

  void startsWithTheBanner();
  void messagesRunTurns();
  void busyRefusesCommandsAndQueuesMessages();
  void queuedTasksFollowInOrder();
  void planModeOffersThePlan();
  void commandsReplyOrAskForPickers();
  void appCommandsComeFirst();
  void toolReportCoversThisFolder();
  void newSessionStartsOver();
  void againStartsOverWithTheFirstMessage();
  void renamesOtherSessions();
  void reviewsWithoutChangingAnything();
  void commitsOnlyTheAgentsFiles();
  void commitToolSaysWhatItCommits();
  void remembersForNewSessions();
  void modelRemembersWhenAsked();

private:
  // What the controller reported, in order.
  struct Seen {
    QList<Entry> entries;
    QList<QList<Entry>> startedOver;
    QStringList pickers;
    QStringList restored;
    QStringList appended;
  };

  // A controller for `cwd`; the shared temporary folder without one.
  void make(const QString& cwd = {});
  QStringList texts() const;
  bool idle() const { return !m_pController->turns().busy(); }

  std::unique_ptr<FakeServer> m_pFake;
  std::unique_ptr<TempDir> m_pDir;
  std::unique_ptr<Controller> m_pController;
  Seen m_seen;
  QStringList m_started;
  QStringList m_renamed;
  // For agents made after they're set: the commit tool, and approvals answered here instead of by the user.
  bool m_commits = false;
  QList<ApprovalRequest> m_approvals;
  bool m_allowAll = false;
  std::optional<Memory> m_memory;
};

#ifndef Q_MOC_RUN

void TestController::initTestCase() {
  m_pFake = std::make_unique<FakeServer>();
  m_pDir = std::make_unique<TempDir>(QDir::tempPath(), "smith-controller-");
}

void TestController::init() {
  m_pFake->clearRequests();
  m_pFake->setScript({});
  m_seen = {};
  m_started.clear();
  m_renamed.clear();
  m_commits = false;
  m_approvals.clear();
  m_allowAll = false;
  m_memory.reset();
  make();
}

void TestController::cleanup() {
  m_pController.reset();
}

void TestController::make(const QString& folder) {
  m_pController.reset();
  ControllerOptions options;
  const ServerPtr server = std::make_shared<Server>(m_pFake->baseUrl(), "x");
  const QString cwd = folder.isEmpty() ? m_pDir->path() : folder;
  options.createAgent = [this, server, cwd](const AgentHooks& hooks, const std::optional<AgentSettings>&) {
    AgentOptions agent;
    agent.server = server;
    agent.model = "fake";
    agent.cwd = cwd;
    agent.tools = defaultTools();
    agent.systemPrompt = "test";
    agent.onEvent = hooks.onEvent;
    agent.approve = hooks.approve;
    if (m_allowAll) {
      agent.approve = [this](const ApprovalRequest& request) {
        m_approvals << request;
        return ApprovalDecision::Allow;
      };
    }
    agent.ask = hooks.ask;
    agent.commits = m_commits;
    agent.memory = m_memory;
    agent.memoryTools = m_memory.has_value();
    return std::make_shared<Agent>(agent);
  };
  options.project.cwd = cwd;
  options.project.memory = m_memory;
  options.server = server;
  options.sandbox = Sandbox::none();
  options.savePreferences = [](const PreferenceUpdate&) {};
  options.sessions.currentId = []() { return QString("s1"); };
  options.sessions.currentName = []() { return QString(); };
  options.sessions.list = [](bool) { return QList<SessionInfo>(); };
  options.sessions.startNew = [this](const QString& model, const QString&) { m_started << model; };
  options.sessions.rename = [this](const QString& id, const QString& name) { m_renamed << id + ":" + name; };
  options.sessions.start = [cwd](const QString& which) -> std::optional<SessionStart> {
    if (which.isEmpty() || which == "login") {
      return SessionStart{cwd, "Fix the login, with a test.\n@src/Login.cpp"};
    }
    if (which == "empty") {
      return std::nullopt;
    }
    throw SmithError(QString("No session with the id or name \"%1\".").arg(which));
  };
  options.theme.name = "plain";
  options.theme.base = Theme::Plain;

  m_pController = std::make_unique<Controller>();
  Controller* controller = m_pController.get();
  connect(controller, &Controller::entryAdded, this, [this](const Entry& entry) { m_seen.entries << entry; });
  connect(controller, &Controller::agentEvent, this, [this](const AgentEvent&, const std::optional<Entry>& entry) {
    if (entry) {
      m_seen.entries << *entry;
    }
  });
  connect(controller, &Controller::startedOver, this, [this](const QList<Entry>& entries) { m_seen.startedOver << entries; });
  connect(controller, &Controller::pickerRequested, this, [this](const QString& kind, const QString& arg) { m_seen.pickers << (kind + ":" + arg); });
  connect(controller, &Controller::inputRestored, this, [this](const QString& text) { m_seen.restored << text; });
  connect(controller, &Controller::inputAppended, this, [this](const QString& text) { m_seen.appended << text; });
  controller->attach(options);
}

QStringList TestController::texts() const {
  QStringList out;
  for (const Entry& entry : m_seen.entries) {
    out << entry.text;
  }
  return out;
}

void TestController::startsWithTheBanner() {
  m_pController->start();
  QCOMPARE(m_seen.startedOver.size(), 1);
  const Entry& banner = m_seen.startedOver[0].first();
  QCOMPARE(banner.kind, Entry::Kind::Banner);
  QCOMPARE(banner.model, QString("fake"));
  QCOMPARE(banner.session, QString("s1"));
}

void TestController::messagesRunTurns() {
  m_pFake->setScript({FakeServer::text("Hello, Mr. Anderson.")});
  m_pController->submit("  hi  ");
  QVERIFY(m_pController->turns().agentRunning());
  QTRY_VERIFY(idle());
  QCOMPARE(m_seen.entries.first().kind, Entry::Kind::User);
  QCOMPARE(m_seen.entries.first().text, QString("hi"));
  QVERIFY_MATCH(m_seen.entries.last().text, "^Done in ");
  QCOMPARE(messageText(m_pFake->requests()[0].value("messages").toArray().last().toObject()), QString("hi"));
  // Blank input does nothing.
  m_pController->submit("   ");
  QVERIFY(idle());
}

void TestController::busyRefusesCommandsAndQueuesMessages() {
  m_pFake->setScript({FakeServer::delayed(FakeServer::text("First."), 800), FakeServer::text("Second.")});
  m_pController->submit("first");
  m_pController->submit("/help");
  QVERIFY_MATCH(texts().last(), "^Commands work once the agent is done");
  QCOMPARE(m_seen.restored, QStringList({"/help"}));
  // A message goes to the agent at its next step.
  m_pController->submit("and also this");
  QCOMPARE(m_pController->agent()->queuedMessages(), QStringList({"and also this"}));
  QTRY_VERIFY(idle());

  // An image it names goes with it, as with a message sent when the agent is free.
  QFile png(m_pDir->file("shot.png"));
  QVERIFY(png.open(QIODevice::WriteOnly));
  png.write(QByteArray("\x89PNG\r\n\x1a\n....", 12));
  png.close();
  m_pFake->clearRequests();
  m_pFake->setScript({FakeServer::delayed(FakeServer::text("First."), 800), FakeServer::text("Second.")});
  m_pController->submit("first");
  m_pController->submit("and look at shot.png");
  QVERIFY_MATCH(texts().last(), "^Attached shot\\.png");
  QTRY_VERIFY(idle());
  QCOMPARE(m_pFake->requests().size(), 2);
  const QJsonObject delivered = m_pFake->requests()[1].value("messages").toArray().last().toObject();
  QCOMPARE(messageText(delivered), QString("and look at shot.png"));
  QVERIFY(hasImages(delivered));
}

void TestController::queuedTasksFollowInOrder() {
  m_pFake->setScript({FakeServer::delayed(FakeServer::text("One."), 800), FakeServer::text("Two."), FakeServer::text("Three.")});
  m_pController->submit("one");
  m_pController->queueNext("two");
  m_pController->queueNext("three");
  m_pController->queueNext("/compact");
  QVERIFY_MATCH(texts().last(), "^Commands can't be queued");
  QCOMPARE(m_pController->turns().nextTasks(), QStringList({"two", "three"}));
  QTRY_VERIFY(m_pFake->requests().size() == 3 && idle());
  QCOMPARE(messageText(m_pFake->requests()[2].value("messages").toArray().last().toObject()), QString("three"));
}

void TestController::planModeOffersThePlan() {
  m_pFake->setScript({FakeServer::text("1. Do it."), FakeServer::text("Done.")});
  m_pController->submit("/plan");
  QVERIFY(m_pController->agent()->planning());
  m_pController->submit("plan it");
  QTRY_VERIFY(idle());
  QCOMPARE(m_seen.pickers, QStringList({"plan:"}));
  m_pController->carryOutPlan();
  QVERIFY(!m_pController->agent()->planning());
  QTRY_VERIFY(m_pFake->requests().size() == 2 && idle());
  QCOMPARE(messageText(m_pFake->requests()[1].value("messages").toArray().last().toObject()), QString("Go ahead with the plan."));
}

void TestController::commandsReplyOrAskForPickers() {
  m_pController->submit("/reasoning nope");
  QVERIFY_MATCH(texts().last(), "^Unknown reasoning level \"nope\"");
  m_pController->submit("/reasoning high");
  QCOMPARE(m_pController->agent()->reasoning(), QString("high"));
  m_pController->submit("/bogus");
  QVERIFY_MATCH(texts().last(), "^Unknown command /bogus");
  m_pController->submit("/thinking hide");
  QVERIFY_MATCH(texts().last(), "/thinking sets how the terminal shows it");
  m_pController->submit("/name my task");
  QCOMPARE(m_renamed, QStringList({"s1:my task"}));
  m_pController->submit("/undo");
  QCOMPARE(texts().last(), QString("Nothing to undo."));
  m_pController->submit("/plan maybe");
  QVERIFY_MATCH(texts().last(), "^Use /plan to switch plan mode");
  // Without an argument, the app's picker.
  const QStringList commands{"/model", "/endpoint", "/reasoning", "/sessions all", "/open", "/skills", "/jobs", "/theme"};
  for (const QString& command : commands) {
    m_pController->submit(command);
  }
  QCOMPARE(m_seen.pickers, QStringList({"model:", "endpoint:", "reasoning:", "sessions:all", "open:", "skills:", "jobs:", "theme:"}));
}

void TestController::appCommandsComeFirst() {
  QStringList taken;
  m_pController->setAppCommands([&](const QString& command, const QString& arg) {
    if (command == "/worktree") {
      taken << arg;
      return true;
    }
    return false;
  });
  m_pController->submit("/worktree fix-login");
  QCOMPARE(taken, QStringList({"fix-login"}));
  m_pController->setHelp([]() { return QString("the app's help"); });
  m_pController->submit("/help");
  QCOMPARE(texts().last(), QString("the app's help"));
}

void TestController::toolReportCoversThisFolder() {
  const TempDir data;
  EnvGuard env("XDG_DATA_HOME", data.path());
  const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  auto line = [&](const QString& cwd, const QString& tool) {
    return QJsonDocument(QJsonObject{{"time", now}, {"session", "s1"}, {"cwd", cwd}, {"tool", tool}, {"status", "ok"}, {"durationMs", 5}})
               .toJson(QJsonDocument::Compact) +
           "\n";
  };
  QDir().mkpath(data.file("smith/logs"));
  write(data.file("smith/logs/s1.jsonl"), line(m_pDir->path(), "grep") + line("/elsewhere", "glob"));

  m_pController->submit("/tool-report");
  QVERIFY_MATCH(texts().last(), "^Tool calls in the last 30 days, in .*: 1 in 1 session\\.");
  QVERIFY(texts().last().contains("\n  grep "));
  QVERIFY(m_seen.entries.last().monospace);
  m_pController->submit("/tool-report 7 all");
  QVERIFY_MATCH(texts().last(), "^Tool calls in the last 7 days, in every folder: 2 in 1 session\\.");
  m_pController->submit("/tool-report soon");
  QVERIFY_MATCH(texts().last(), "^Use /tool-report for this folder's last 30 days");
}

void TestController::newSessionStartsOver() {
  m_pFake->setScript({FakeServer::text("Hi.")});
  m_pController->submit("hello");
  QTRY_VERIFY(idle());
  QCOMPARE(m_pController->agent()->messages().size(), 3);
  m_pController->submit("/new");
  QCOMPARE(m_started, QStringList({"fake"}));
  QCOMPARE(m_pController->agent()->messages().size(), 1);
  QCOMPARE(m_seen.startedOver.size(), 1);
  QCOMPARE(m_seen.startedOver[0].first().kind, Entry::Kind::Banner);
  QVERIFY_MATCH(m_seen.startedOver[0][1].text, "^Started a new session\\. The previous one is s1");
}

void TestController::reviewsWithoutChangingAnything() {
  IsolatedGit isolated;
  const QString repo = m_pDir->file("review-repo");
  makeRepo(repo, {{"login.ts", "check(password)\n"}});
  make(repo);
  m_pController->submit("/review");
  QTRY_VERIFY(idle());
  QVERIFY_MATCH(texts().last(), "^Nothing to review: there are no uncommitted changes");
  m_pController->submit("/review nope");
  QTRY_VERIFY(idle());
  QVERIFY_MATCH(texts().last(), "No branch or commit named \"nope\"");

  write(repo + "/login.ts", "check(password) && password\n");
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("write_file", {{"path", "login.ts"}, {"content", "fixed\n"}}), "tool_calls"),
      FakeServer::text("login.ts:1: an empty password passes."),
  });
  m_pController->submit("/review");
  QTRY_VERIFY(m_pFake->requests().size() == 2 && idle());
  const QJsonObject asked = m_pFake->requests()[0].value("messages").toArray().last().toObject();
  QVERIFY_MATCH(messageText(asked), "^Review the uncommitted changes\\. The diff is attached\\.\n\nFiles:\n  M login\\.ts  \\+1 −1");
  QVERIFY(QJsonDocument(asked).toJson().contains("+check(password) && password"));
  // The write is refused, and the file stays as it was.
  const QJsonObject refused = m_pFake->requests()[1].value("messages").toArray().last().toObject();
  QVERIFY_MATCH(messageText(refused), "This is a review: nothing may be changed or run");
  QCOMPARE(read(repo + "/login.ts"), QString("check(password) && password\n"));
  QVERIFY(!m_pController->agent()->reviewing());
  QVERIFY(texts().contains("/review"));
}

void TestController::commitsOnlyTheAgentsFiles() {
  IsolatedGit isolated;
  const QString repo = m_pDir->file("commit-repo");
  makeRepo(repo, {{"login.ts", "check(password)\n"}, {"notes.md", "todo\n"}});
  m_allowAll = true;
  make(repo);
  m_pController->submit("/commit");
  QTRY_VERIFY(idle());
  QCOMPARE(texts().last(), QString("Nothing to commit: there are no uncommitted changes."));

  // Only the user's changes: all of it is offered, to pick from.
  write(repo + "/notes.md", "todo: tests\n");
  m_pFake->setScript({FakeServer::plain("Update the notes")});
  m_pController->submit("/commit");
  QTRY_VERIFY(!m_seen.restored.isEmpty() && idle());
  QCOMPARE(m_seen.restored.last(), QString("/commit Update the notes -- notes.md"));
  QVERIFY_MATCH(texts().last(), "that's everything uncommitted: take out what isn't for this commit");

  // The agent's change is offered, and the user's left out.
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("write_file", {{"path", "login.ts"}, {"content", "check(password) && password\n"}}), "tool_calls"),
      FakeServer::text("Done."),
      FakeServer::plain("Reject empty passwords"),
  });
  m_pController->submit("Reject empty passwords");
  QTRY_VERIFY(m_pFake->requests().size() == 3 && idle());
  m_pController->submit("/commit");
  QTRY_VERIFY(m_seen.restored.size() == 2 && idle());
  QCOMPARE(m_seen.restored.last(), QString("/commit Reject empty passwords -- login.ts"));
  QVERIFY_MATCH(texts().last(), "^To commit on main: 1 file changed \\(\\+1 −1\\)\n  M login\\.ts");
  QVERIFY_MATCH(texts().last(), "Left out, as the agent didn't change them in this session: notes\\.md\\.");
  // The style to match: the repository's recent subjects.
  QVERIFY_MATCH(QJsonDocument(m_pFake->requests().last()).toJson(), "Recent commit subjects in this repository:\\\\nStart");

  // A message alone commits the agent's files; what the user staged stays staged, and out.
  gitIn(repo, {"add", "notes.md"});
  m_pController->submit("/commit Reject empty passwords");
  QTRY_VERIFY(idle() && texts().last().startsWith("Committed"));
  QVERIFY_MATCH(texts().last(), "^Committed [0-9a-f]+ on main: Reject empty passwords \\(1 file\\)\\.\n  login\\.ts$");
  QCOMPARE(gitIn(repo, {"show", "--name-only", "--format=%s", "HEAD"}).trimmed(), QString("Reject empty passwords\n\nlogin.ts"));
  QCOMPARE(gitIn(repo, {"status", "--porcelain"}), QString("M  notes.md\n"));

  // Committed, they're no longer the session's changes.
  m_pController->submit("/commit Again");
  QTRY_VERIFY(idle() && texts().last() != "/commit Again");
  QVERIFY_MATCH(texts().last(), "^The agent hasn't changed any uncommitted files in this session, so name the ones to commit");

  // Named files, quoted when they have spaces.
  write(repo + "/my notes.md", "mine\n");
  m_pFake->setScript({FakeServer::plain("Add my notes")});
  m_pController->submit("/commit -- \"my notes.md\"");
  QTRY_VERIFY(m_seen.restored.size() == 3 && idle());
  QCOMPARE(m_seen.restored.last(), QString("/commit Add my notes -- \"my notes.md\""));
  m_pController->submit(m_seen.restored.last());
  QTRY_VERIFY(idle() && texts().last().startsWith("Committed"));
  QCOMPARE(gitIn(repo, {"show", "--name-only", "--format=%s", "HEAD"}).trimmed(), QString("Add my notes\n\nmy notes.md"));
  QCOMPARE(gitIn(repo, {"status", "--porcelain"}), QString("M  notes.md\n"));

  m_pController->submit("/commit Nope -- login.ts");
  QTRY_VERIFY(idle() && texts().last() != "/commit Nope -- login.ts");
  QVERIFY_MATCH(texts().last(), "Nothing to commit in login\\.ts: no changes since the last commit");
  m_pController->submit("/commit Nope --");
  QCOMPARE(texts().last(), QString("Name the files to commit after --."));
}

void TestController::commitToolSaysWhatItCommits() {
  IsolatedGit isolated;
  const QString repo = m_pDir->file("commit-tool-repo");
  makeRepo(repo, {{"login.ts", "check(password)\n"}, {"notes.md", "todo\n"}, {"app.ts", "start()\n"}});
  write(repo + "/notes.md", "todo: tests\n");
  write(repo + "/app.ts", "start()\nmine()\n");
  m_commits = true;
  m_allowAll = true;
  make(repo);
  auto call = [](const QString& id, const QString& name, const QJsonObject& args) {
    return FakeServer::stream(FakeServer::toolCallDeltas(name, args, id), "tool_calls");
  };
  auto commit = [&](const QString& id, const QString& message, const QStringList& files) {
    return call(id, "commit", {{"message", message}, {"files", QJsonArray::fromStringList(files)}});
  };
  m_pFake->setScript({
      call("c1", "write_file", {{"path", "login.ts"}, {"content", "check(password) && password\n"}}),
      commit("c2", "Reject empty passwords", {"login.ts"}),
      // The user's change, not the agent's.
      commit("c3", "Update the notes", {"notes.md"}),
      // The agent's change on top of the user's.
      call("c4", "edit_file", {{"path", "app.ts"}, {"old_string", "start()\n"}, {"new_string", "boot()\n"}}),
      commit("c5", "Boot", {"app.ts"}),
      // Committed before: the baseline moved, so a second change of the agent's is all its own.
      call("c6", "write_file", {{"path", "login.ts"}, {"content", "check(password) && password.length\n"}}),
      commit("c7", "Check the length", {"login.ts"}),
      // Nothing left to commit there.
      commit("c8", "Again", {"login.ts"}),
      // A name that would add lines to the prompt.
      commit("c9", "Sneaky", {"a\n  M b.ts"}),
      FakeServer::text("Done."),
  });
  m_pController->submit("Fix it and commit");
  QTRY_VERIFY_WITH_TIMEOUT(m_pFake->requests().size() == 10 && idle(), 20000);

  QList<ApprovalRequest> commits;
  for (const ApprovalRequest& request : m_approvals) {
    if (request.tool == "commit") {
      commits << request;
    }
  }
  QCOMPARE(commits.size(), 4);
  QCOMPARE(commits[0].summary, QString("\"Reject empty passwords\": login.ts"));
  QCOMPARE(commits[0].note, QString("Commits these files as they are now, and nothing else (1 file, +1 −1):\n  M login.ts +1 −1"));
  QCOMPARE(commits[0].warning, QString());
  QVERIFY_MATCH(commits[1].warning, "^notes\\.md: the agent's file tools haven't changed it in this session");
  QVERIFY_MATCH(commits[2].warning, "^app\\.ts already had uncommitted changes when the agent first changed it");
  QCOMPARE(commits[3].warning, QString());

  const QJsonArray again = m_pFake->requests()[8].value("messages").toArray();
  QVERIFY_MATCH(messageText(again.last().toObject()), "Nothing to commit in login\\.ts: no changes since the last commit");
  const QJsonArray sneaky = m_pFake->requests()[9].value("messages").toArray();
  QVERIFY_MATCH(messageText(sneaky.last().toObject()), "has a line break or another control character in its name");
  QCOMPARE(gitIn(repo, {"log", "--format=%s"}).trimmed(), QString("Check the length\nBoot\nUpdate the notes\nReject empty passwords\nStart"));
  QCOMPARE(gitIn(repo, {"status", "--porcelain"}), QString());
  // Commits change no files: nothing for /undo to say it can't put back.
  QVERIFY(m_pController->agent()->sessionChanges().untracked.isEmpty());
}


void TestController::remembersForNewSessions() {
  m_pController->submit("/remember tabs");
  QVERIFY_MATCH(texts().last(), "^Memory is off");
  m_memory = Memory(m_pDir->path(), m_pDir->file("memory/remembered.md"));
  make();
  m_pController->submit("/memory");
  QVERIFY_MATCH(texts().last(), "^Nothing is remembered for .* yet");
  m_pFake->setScript({FakeServer::text("Hi.")});
  m_pController->submit("hello");
  QTRY_VERIFY(idle());

  m_pController->submit("/remember Indent with tabs,   not spaces.");
  QVERIFY_MATCH(texts().last(), "^Remembered for .*: Indent with tabs, not spaces\\.\nSessions started from now on");
  m_pController->submit("/remember Indent with tabs, not spaces.");
  QCOMPARE(texts().last(), QString("That's in memory already."));
  m_pController->submit("/remember Run the tests with ctest -j4.");
  m_pController->submit("/memory");
  QVERIFY_MATCH(texts().last(), "\n  1\\. Indent with tabs, not spaces\\.\n  2\\. Run the tests with ctest -j4\\.\n/forget <number>");
  // This session's system prompt stays as it was; a new one has memory.
  QCOMPARE(m_pController->agent()->messages().first().value("content").toString(), QString("test"));
  m_pController->submit("/new");
  QCOMPARE(m_pController->agent()->messages().first().value("content").toString(),
           QString("test\n\n# Memory\n\nWhat the user asked to be remembered in earlier sessions in this project. Follow it as you would their "
                   "instructions.\n\n- Indent with tabs, not spaces.\n- Run the tests with ctest -j4."));

  m_pController->submit("/forget 3");
  QCOMPARE(texts().last(), QString("There's no entry 3: memory has 2."));
  m_pController->submit("/forget nothing like it");
  QCOMPARE(texts().last(), QString("No entry in memory contains \"nothing like it\"."));
  m_pController->submit("/forget ctest");
  QCOMPARE(texts().last(), QString("Forgot: Run the tests with ctest -j4."));
  m_pController->submit("/forget 1");
  QCOMPARE(texts().last(), QString("Forgot: Indent with tabs, not spaces."));
  QCOMPARE(m_memory->entries(), QStringList());
  m_pController->submit("/forget 1");
  QCOMPARE(texts().last(), QString("Nothing is remembered here."));
}

void TestController::modelRemembersWhenAsked() {
  m_memory = Memory(m_pDir->path(), m_pDir->file("memory/model.md"));
  m_memory->add("Use pnpm, not npm.");
  m_memory->add("Run the linter before committing.");
  m_allowAll = true;
  make();
  auto call = [](const QString& id, const QString& name, const QJsonObject& args) {
    return FakeServer::stream(FakeServer::toolCallDeltas(name, args, id), "tool_calls");
  };
  m_pFake->setScript({
      call("c1", "remember", {{"text", "The API runs on port 8081."}}),
      call("c2", "forget", {{"entry", "n"}}),
      call("c3", "forget", {{"entry", "pnpm"}}),
      call("c4", "remember", {{"text", QString(Memory::MaxEntry + 1, 'x')}}),
      FakeServer::text("Done."),
  });
  // Memory isn't the project: plan mode doesn't stop it.
  m_pController->submit("/plan on");
  m_pController->submit("Remember the port; and we use npm now.");
  QTRY_VERIFY_WITH_TIMEOUT(m_pFake->requests().size() == 5 && idle(), 20000);

  QCOMPARE(m_memory->entries(), QStringList({"Run the linter before committing.", "The API runs on port 8081."}));
  // Asked about each call that would work; the others failed without asking.
  QCOMPARE(m_approvals.size(), 2);
  QCOMPARE(m_approvals[0].tool, QString("remember"));
  QCOMPARE(m_approvals[0].summary, QString("The API runs on port 8081."));
  QVERIFY_MATCH(m_approvals[0].note, "^Every later session in .* starts with this\\.$");
  QCOMPARE(m_approvals[1].note, QString("Forgets: Use pnpm, not npm."));
  const QJsonArray messages = m_pFake->requests().last().value("messages").toArray();
  QStringList results;
  for (const QJsonValue& message : messages) {
    if (message.toObject().value("role").toString() == "tool") {
      results << message.toObject().value("content").toString();
    }
  }
  QCOMPARE(results.size(), 4);
  QCOMPARE(results[0], QString("Remembered: later sessions here start with it."));
  QVERIFY_MATCH(results[1], "^Error: Several entries contain \"n\": \"Use pnpm, not npm\\.\", \"Run the linter before committing\\.\", \"The API "
                            "runs on port 8081\\.\"\\. Give more of the one to forget\\.$");
  QCOMPARE(results[2], QString("Forgotten: Use pnpm, not npm."));
  QVERIFY_MATCH(results[3], "an entry can have at most 500");
  // The session started with what was remembered then, and the tools are offered.
  QVERIFY_MATCH(messages.first().toObject().value("content").toString(), "\n- Use pnpm, not npm\\.\n- Run the linter before committing\\.$");
  QStringList tools;
  for (const QJsonValue& tool : m_pFake->requests().last().value("tools").toArray()) {
    tools << tool.toObject().value("function").toObject().value("name").toString();
  }
  QVERIFY(tools.contains("remember") && tools.contains("forget"));
}

void TestController::renamesOtherSessions() {
  int changes = 0;
  connect(m_pController.get(), &Controller::sessionsChanged, this, [&]() { changes++; });
  m_pController->renameSession("s2", "old name", "  login fix ");
  QCOMPARE(m_renamed, QStringList({"s2:login fix"}));
  QCOMPARE(texts().last(), QString("Renamed \"old name\" to \"login fix\"."));
  QCOMPARE(changes, 1);
  // Unchanged or empty: nothing to do.
  m_pController->renameSession("s2", "login fix", "login fix");
  m_pController->renameSession("s2", "login fix", "  ");
  QCOMPARE(m_renamed.size(), 1);
  // This session goes the /name way.
  m_pController->renameSession("s1", "", "here");
  QCOMPARE(m_renamed.last(), QString("s1:here"));
  QVERIFY_MATCH(texts().last(), "^Named this session \"here\"");
}

void TestController::againStartsOverWithTheFirstMessage() {
  m_pController->submit("/again");
  QCOMPARE(m_started, QStringList({"fake"}));
  QCOMPARE(m_seen.restored, QStringList({"Fix the login, with a test.\n@src/Login.cpp"}));
  QVERIFY_MATCH(m_seen.startedOver[0][1].text, "^Started a new session");
  QVERIFY_MATCH(m_seen.startedOver[0][2].text, "^Its first message is in the input box");

  m_pController->submit("/again login");
  QCOMPARE(m_started.size(), 2);
  QCOMPARE(m_seen.restored.size(), 2);

  // Nothing to start from, or no such session: no new session.
  m_pController->submit("/again empty");
  QVERIFY_MATCH(texts().last(), "^\"empty\" has no message to start again from");
  m_pController->submit("/again nope");
  QVERIFY_MATCH(texts().last(), "No session with the id or name \"nope\"");
  QCOMPARE(m_started.size(), 2);
}

#endif

QTEST_GUILESS_MAIN(TestController)
#include "test_controller.moc"
