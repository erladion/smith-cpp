// The Controller both apps drive: messages and turns, the queues, plan mode,
// commands and sessions, against the fake server, with no UI at all.

#include "FakeServer.h"
#include "TestUtil.h"

#include "core/History.h"
#include "core/Sandbox.h"
#include "core/tools/Tools.h"
#include "frontend/Controller.h"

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
  void newSessionStartsOver();
  void againStartsOverWithTheFirstMessage();
  void renamesOtherSessions();
  void reviewsWithoutChangingAnything();
  void commitsWithASuggestedMessage();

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
  options.createAgent = [server, cwd](const AgentHooks& hooks, const std::optional<AgentSettings>&) {
    AgentOptions agent;
    agent.server = server;
    agent.model = "fake";
    agent.cwd = cwd;
    agent.tools = defaultTools();
    agent.systemPrompt = "test";
    agent.onEvent = hooks.onEvent;
    agent.approve = hooks.approve;
    agent.ask = hooks.ask;
    return std::make_shared<Agent>(agent);
  };
  options.project.cwd = cwd;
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

void TestController::commitsWithASuggestedMessage() {
  IsolatedGit isolated;
  const QString repo = m_pDir->file("commit-repo");
  makeRepo(repo, {{"login.ts", "check(password)\n"}});
  make(repo);
  m_pController->submit("/commit");
  QTRY_VERIFY(idle());
  QCOMPARE(texts().last(), QString("Nothing to commit: there are no uncommitted changes."));

  write(repo + "/login.ts", "check(password) && password\n");
  m_pFake->setScript({FakeServer::plain("Reject empty passwords")});
  m_pController->submit("/commit");
  QTRY_VERIFY(!m_seen.restored.isEmpty() && idle());
  QCOMPARE(m_seen.restored.last(), QString("/commit Reject empty passwords"));
  QVERIFY_MATCH(texts().last(), "^To commit on main: 1 file changed \\(\\+1 −1\\)\n  M login\\.ts");
  // The style to match: the repository's recent subjects.
  QVERIFY_MATCH(QJsonDocument(m_pFake->requests().last()).toJson(), "Recent commit subjects in this repository:\\\\nStart");

  m_pController->submit("/commit Reject empty passwords");
  QTRY_VERIFY(idle() && texts().last().startsWith("Committed"));
  QVERIFY_MATCH(texts().last(), "^Committed [0-9a-f]+ on main: Reject empty passwords\\.$");
  QCOMPARE(git(repo, {"log", "-1", "--format=%s"}).trimmed(), QString("Reject empty passwords"));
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
