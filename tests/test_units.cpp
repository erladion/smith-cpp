// Port of the original test/units.test.ts.

#include "TestUtil.h"

#include "core/Agent.h"
#include "core/Context.h"
#include "core/Dirs.h"
#include "core/Errors.h"
#include "core/Preferences.h"
#include "core/Themes.h"
#include "core/Prompt.h"
#include "core/Images.h"
#include "core/LoopDetector.h"
#include "core/Memory.h"
#include "core/Mentions.h"
#include "core/FileList.h"
#include "core/Permissions.h"
#include "core/Picture.h"
#include "core/RunLater.h"
#include "core/Session.h"
#include "core/Think.h"
#include "core/Tool.h"
#include "core/ToolLog.h"
#include "core/ToolReport.h"
#include "core/Version.h"

#include <QMap>
#include <QProcess>
#include <QtEndian>

using namespace Smith;
using namespace TestUtil;

class TestUnits : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void cleanupTestCase();

  // ThinkTagParser
  void thinkHandlesTagsSplitAtEveryPosition();
  void thinkDropsStrayClosingTagAndKeepsLookAlikes();

  // context helpers
  void trimOldToolResultsKeepsRecentOutputs();
  void chooseTailNeverStartsOnToolMessage();
  void earlierSummariesAreSummarizedWhole();

  // sessions
  void sessionFilesArePrivate();
  void deletingASessionRemovesItsLogs();
  void toolLogAppendsPrivateLines();
  void errorShapesLeaveOutDetails();
  void toolReportCountsWhatWentWrong();
  void toolLogsAreReadByTimeAndFolder();
  void preferencesArePrivate();
  void themePickedIsRemembered();
  void sessionsHaveNames();
  void renamingASavedSession();
  void recordsReplacesAndReloads();
  void listingsShowFirstMessage();
  void listingsCountCompactedMessages();

  // loop detection
  void loopDetectorLeavesOrdinaryTextAlone();
  void loopDetectorSpotsRepetition();

  // connection errors
  void connectionErrorsShowCauseAndHint();
  void connectionErrorWithoutCause();
  void serverErrorsSayHowToGetUnstuck();

  // the rename
  void movesOldFoldersOnce();

  // long command output
  void truncateLogKeepsErrorLines();
  void promptSaysWhereCommandsRun();
  void memoryKeepsTheFileAsWritten();
  void screensBecomePngs();

  // smith --delete
  void deleteAsksFirst();

  // smith --version
  void versionNamesTheBuild();

  // run-later files
  void runLaterRecognisedByNameAndPlace();
  void runLaterSnapshots();
  void runLaterSeesGitFolders();
  void messagesNameTheirImages();
  void mentionedFilesGoAlong();
  void projectFilesSkipBuildFolders();
  void permissionRulesCoverCommands();
  void denyRulesFindTheCommandAnywhere();
  void rulesWithoutSandboxTakeOnlyPlainArguments();

private:
  std::unique_ptr<TempDir> m_pData;
  std::unique_ptr<EnvGuard> m_pDataEnv;
};

#ifndef Q_MOC_RUN

namespace {

struct ThinkResult {
  QString text;
  QString reasoning;
};

ThinkResult think(const QStringList& chunks) {
  ThinkTagParser parser;
  QList<Segment> segments;
  for (const QString& chunk : chunks) {
    segments << parser.push(chunk);
  }
  segments << parser.flush();
  ThinkResult result;
  for (const Segment& segment : segments) {
    (segment.kind == BlockKind::Text ? result.text : result.reasoning) += segment.text;
  }
  return result;
}

Message tool(const QString& id, const QString& content) {
  return toolMessage(id, content);
}

} // namespace

void TestUnits::initTestCase() {
  m_pData = std::make_unique<TempDir>(QDir::tempPath(), "agent-sessions-");
  m_pDataEnv = std::make_unique<EnvGuard>("XDG_DATA_HOME", m_pData->path());
}

void TestUnits::cleanupTestCase() {
  m_pDataEnv.reset();
  m_pData.reset();
}

void TestUnits::thinkHandlesTagsSplitAtEveryPosition() {
  const QString full = "<think>deep thoughts</think>final answer";
  for (int i = 1; i < full.size(); i++) {
    const ThinkResult result = think({full.left(i), full.mid(i)});
    QVERIFY2(result.text == "final answer" && result.reasoning == "deep thoughts", qPrintable(QString("split at %1").arg(i)));
  }
}

void TestUnits::thinkDropsStrayClosingTagAndKeepsLookAlikes() {
  ThinkResult result = think({"reasoning?</think>answer"});
  QCOMPARE(result.text, QString("reasoning?answer"));
  QCOMPARE(result.reasoning, QString());
  result = think({"a < b and <thing>"});
  QCOMPARE(result.text, QString("a < b and <thing>"));
  result = think({"ends with <thi"});
  QCOMPARE(result.text, QString("ends with <thi"));
  QCOMPARE(result.reasoning, QString());
}

void TestUnits::trimOldToolResultsKeepsRecentOutputs() {
  Messages messages;
  for (int i = 0; i < 5; i++) {
    messages << tool(QString("t%1").arg(i), QString("output %1 ").arg(i) + QString(500, 'z'));
  }
  const TrimResult trimmed = trimOldToolResults(messages, 3);
  QCOMPARE(trimmed.count, 2);
  QVERIFY_MATCH(messageText(trimmed.messages[0]), "removed to save context");
  QVERIFY_MATCH(messageText(trimmed.messages[4]), "^output 4");
}

void TestUnits::chooseTailNeverStartsOnToolMessage() {
  const QJsonArray calls{QJsonObject{{"id", "a"}, {"type", "function"}, {"function", QJsonObject{{"name", "bash"}, {"arguments", "{}"}}}}};
  const Messages messages = {
      userMessage("u"),
      Message{{"role", "assistant"}, {"content", QJsonValue::Null}, {"tool_calls", calls}},
      tool("a", QString(2000, 'r')),
      tool("b", "small"),
  };
  // Budget fits only the last tool message, which can't stand alone.
  QCOMPARE(chooseTail(messages, 10), int(messages.size()));
  QCOMPARE(chooseTail(messages, 10000), 0);
}

void TestUnits::earlierSummariesAreSummarizedWhole() {
  const QString summary = SUMMARY_PREFIX + QString(5000, 's') + "the middle of the summary" + QString(5000, 's') + "\n\n---\n\nNow the docs";
  const QString long_ = QString(5000, 'q') + "the middle of a question" + QString(5000, 'q');
  const QString transcript = renderTranscript({userMessage(summary), Message{{"role", "assistant"}, {"content", "OK"}}, userMessage(long_)}, 100000);
  QVERIFY(transcript.contains("the middle of the summary"));
  QVERIFY(transcript.contains("Now the docs"));
  QVERIFY(!transcript.contains("the middle of a question"));
}

void TestUnits::sessionFilesArePrivate() {
  auto session = Session::create("/private", "m", {});
  session->record(HistoryChange{HistoryChange::Type::Append, userMessage("secret stuff"), {}});
  QCOMPARE(mode(session->file()), QString("600"));
  QCOMPARE(mode(sessionsDir()), QString("700"));
  QCOMPARE(mode(QFileInfo(sessionsDir()).path()), QString("700"));

  // As an older version left them:
  chmod(session->file(), 0644);
  chmod(sessionsDir(), 0755);
  secureSessions();
  QCOMPARE(mode(session->file()), QString("600"));
  QCOMPARE(mode(sessionsDir()), QString("700"));

  // Reopening and writing also fixes a file's permissions.
  chmod(session->file(), 0644);
  Session::open(session->id()).session->record(HistoryChange{HistoryChange::Type::Append, Message{{"role", "assistant"}, {"content", "ok"}}, {}});
  QCOMPARE(mode(session->file()), QString("600"));
}

void TestUnits::deletingASessionRemovesItsLogs() {
  auto session = Session::create("/del", "m", {});
  session->record(HistoryChange{HistoryChange::Type::Append, userMessage("throwaway"), {}});
  const QString id = session->id();
  ToolLog([id]() { return id; }, []() { return QString("/del"); }).write(ToolRun{"2026-01-01T00:00:00.000Z", "bash", QJsonObject{}, {}, "ok", 1, "", {}});
  QVERIFY(exists(toolLogFile(id)));
  write(screenshotsDir(id) + "/1.png", "picture");
  QCOMPARE(deleteSession(id), QStringList({session->file(), toolLogFile(id), screenshotsDir(id)}));
  QVERIFY(!exists(session->file()) && !exists(toolLogFile(id)) && !exists(screenshotsDir(id)));
  QVERIFY_THROWS_MATCH(deleteSession(id), "No session");
  QVERIFY_THROWS_MATCH(deleteSession("../config"), "Not a session id");
}

void TestUnits::toolLogAppendsPrivateLines() {
  QString id = "s-one";
  ToolLog log([&id]() { return id; }, []() { return QString("/project"); });
  const ToolRun run{"2026-11-06T10:00:00.000Z", "bash", QJsonObject{{"command", "ls"}}, "allowed", "ok", 12, "a\nb", {}};
  log.write(run);
  ToolRun big = run;
  big.output = QString(20000, 'x') + "\n[Exit code 2]";
  log.write(big);
  id = "s-two";
  ToolRun grep = run;
  grep.tool = "grep";
  grep.approval.clear();
  grep.status = "invalid";
  log.write(grep);

  const QStringList lines = read(toolLogFile("s-one")).trimmed().split('\n');
  const QJsonObject first = QJsonDocument::fromJson(lines[0].toUtf8()).object();
  const QJsonObject expected{{"time", run.time}, {"session", "s-one"}, {"cwd", "/project"},     {"tool", "bash"},
                             {"input", QJsonObject{{"command", "ls"}}},       {"approval", "allowed"}, {"status", "ok"}, {"durationMs", 12},
                             {"output", "a\nb"}};
  QCOMPARE(first, expected);
  const QJsonObject second = QJsonDocument::fromJson(lines[1].toUtf8()).object();
  QVERIFY(second.value("output").toString().size() < 10100);
  QVERIFY(second.value("output").toString().endsWith("x\n[Exit code 2]"));
  QCOMPARE(second.value("outputChars").toInt(), big.output.size());
  const QJsonObject other = QJsonDocument::fromJson(read(toolLogFile("s-two")).toUtf8()).object();
  QCOMPARE(other.value("tool").toString(), QString("grep"));
  QVERIFY(!other.contains("approval"));
  QCOMPARE(mode(toolLogFile("s-one")), QString("600"));
  QCOMPARE(mode(QFileInfo(toolLogFile("s-one")).path()), QString("700"));
}

void TestUnits::errorShapesLeaveOutDetails() {
  QCOMPARE(errorShape("old_string occurs 3 times in src/app/Main.cpp. Include more surrounding text, or set replace_all."),
           QString("old_string occurs <n> times in <path>. Include more surrounding text, or set replace_all."));
  QCOMPARE(errorShape("\nMain.cpp doesn't exist."), QString("<file> doesn't exist."));
  QCOMPARE(errorShape("No match for \"int x = 5;\" or 'y' or `z`"), QString("No match for \"…\" or \"…\" or \"…\""));
  QCOMPARE(errorShape("a.cpp isn't UTF-8"), QString("<file> isn't UTF-8"));
  QCOMPARE(errorShape("Use a tool, e.g. grep, i.e. not bash"), QString("Use a tool, e.g. grep, i.e. not bash"));
  // A command's own output is left out: only how it ended counts.
  QCOMPARE(errorShape("main.cpp:3: error: secret_function\nmore\n\n[Exit code 2]"), QString("[Exit code 2]"));
  QCOMPARE(errorShape("out\n\n[Exit code 1]\nThis looks like the sandbox: /home/me/.ssh isn't there."),
           QString("[Exit code 1] This looks like the sandbox: <path> isn't there."));
  QCOMPARE(errorShape("out\n\n[Command timed out after 300000ms and was killed]"), QString("[Command timed out after <n>ms and was killed]"));
  QCOMPARE(errorShape(""), QString("(no message)"));
  QVERIFY(errorShape(QString(300, 'x')).size() <= 100);
}

void TestUnits::toolReportCountsWhatWentWrong() {
  QList<LoggedCall> calls;
  auto add = [&](const QString& session, const QString& tool, const QJsonObject& input, const QString& status, const QString& output,
                 const QString& approval = {}, qint64 ms = 10) {
    LoggedCall call;
    call.session = session;
    call.cwd = "/p";
    call.run = ToolRun{"2026-12-01T10:00:00.000Z", tool, input, approval, status, ms, output, {}};
    calls.append(call);
  };
  const QJsonObject edit{{"path", "a.cpp"}, {"old_string", "x"}, {"new_string", "y"}};
  const QString twice = "old_string occurs 2 times in a.cpp. Include more surrounding text, or set replace_all.";
  add("s1", "edit_file", edit, "error", twice);
  add("s1", "edit_file", edit, "error", twice);
  add("s1", "read_file", QJsonObject{{"path", "a.cpp"}}, "ok", "1\tx", "not needed", 4);
  add("s1", "read_file", QJsonObject{{"path", "a.cpp"}}, "ok", "1\tx", "not needed", 6);
  add("s1", "bash", QJsonObject{{"command", "cd build && cat log.txt"}}, "ok", "fine", "allowed", 1500);
  add("s1", "bash", QJsonObject{{"command", "sed -n '1,5p' secret.cpp"}}, "ok", "x", "allowed");
  add("s1", "bash", QJsonObject{{"command", "rg needle"}}, "ok", "x", "allowed");
  add("s1", "bash", QJsonObject{{"command", "make"}}, "error", "secret.cpp:1: oops\n\n[Exit code 2]", "allowed");
  add("s1", "write_file", QJsonObject{{"path", "b.cpp"}}, "invalid", "Invalid arguments:\n✖ Invalid input: expected string, received undefined\n  → at content");
  add("s1", "bash", QJsonObject{{"command", "rm -rf build"}}, "denied", "The user declined this tool call.", "denied");
  add("s2", "edit_file", edit, "denied", "Plan mode is on", "refused in plan mode");
  add("s2", "not_a_tool", {}, "invalid", "Unknown tool \"not_a_tool\". Available tools: bash.");

  const QString report = toolReport(calls, ToolReportScope{30, "/p"});
  QVERIFY2(report.startsWith("Tool calls in the last 30 days, in /p: 12 in 2 sessions."), qPrintable(report));
  QVERIFY2(QRegularExpression(R"(\n  edit_file\s+3\s+67%\s+-\s+33%\s+10 ms\n)").match(report).hasMatch(), qPrintable(report));
  QVERIFY2(QRegularExpression(R"(\n  bash\s+5\s+20%\s+-\s+20%\s+)").match(report).hasMatch(), qPrintable(report));
  QVERIFY2(report.contains("     2× old_string occurs <n> times in <file>. Include more surrounding text, or set replace_all."), qPrintable(report));
  QVERIFY2(report.contains("     1× [Exit code 2]"), qPrintable(report));
  QVERIFY2(report.contains("     1× content: missing (expected string) (write_file 1)"), qPrintable(report));
  QVERIFY2(report.contains("     1× there's no tool by that name (not_a_tool 1)"), qPrintable(report));
  QVERIFY2(report.contains("     1× you declined (bash 1)"), qPrintable(report));
  QVERIFY2(report.contains("     1× changes tried in plan mode (edit_file 1)"), qPrintable(report));
  QVERIFY2(report.contains("     1× the same call again right after it failed (edit_file 1)"), qPrintable(report));
  QVERIFY2(report.contains("     1× the same call as the one just before it (read_file 1)"), qPrintable(report));
  QVERIFY2(report.contains("bash commands that a tool also does: 3 of 5 bash calls"), qPrintable(report));
  QVERIFY2(report.contains("     2× cat, sed -n → read_file"), qPrintable(report));
  QVERIFY2(report.contains("     1× rg → grep"), qPrintable(report));
  for (const char* secret : {"a.cpp", "log.txt", "secret", "needle", "oops"}) {
    QVERIFY2(!report.contains(secret), secret);
  }
  QCOMPARE(toolReport({}, ToolReportScope{7, {}}), QString("No tool calls were logged in the last 7 days, in every folder."));
}

void TestUnits::toolLogsAreReadByTimeAndFolder() {
  const TempDir dir;
  const QDateTime now = QDateTime::fromString("2026-12-06T12:00:00.000Z", Qt::ISODateWithMs);
  auto line = [](const QString& time, const QString& cwd, const QString& tool) {
    return QJsonDocument(QJsonObject{{"time", time}, {"session", "s"}, {"cwd", cwd}, {"tool", tool}, {"status", "ok"}, {"durationMs", 3}})
               .toJson(QJsonDocument::Compact) +
           "\n";
  };
  write(dir.file("s.jsonl"), line("2026-12-05T10:00:00.000Z", "/p/sub", "recent-here") + line("2026-12-05T10:00:00.000Z", "/pq", "recent-elsewhere") +
                                 line("2026-10-20T10:00:00.000Z", "/p", "old-here") + "{\"time\": \"2026-12-05T1\n");
  auto tools = [&](const ToolReportScope& scope) {
    QStringList names;
    for (const LoggedCall& call : readToolLogs(dir.path(), scope, now)) {
      names << call.run.tool;
    }
    return names;
  };
  QCOMPARE(tools({30, "/p"}), QStringList{"recent-here"});
  QCOMPARE(tools({30, {}}), QStringList({"recent-here", "recent-elsewhere"}));
  QCOMPARE(tools({60, "/p"}), QStringList({"recent-here", "old-here"}));
  const QList<LoggedCall> calls = readToolLogs(dir.path(), {30, "/p"}, now);
  QCOMPARE(calls.first().cwd, QString("/p/sub"));
  QCOMPARE(calls.first().run.durationMs, qint64(3));
}

void TestUnits::preferencesArePrivate() {
  const QString config = m_pData->file("config");
  EnvGuard env("XDG_CONFIG_HOME", config);
  savePreferences(PreferenceChange{"high", {}, {}, {}});
  QCOMPARE(loadPreferences().reasoning, QString("high"));
  QCOMPARE(mode(config + "/smith/preferences.json"), QString("600"));
  QCOMPARE(mode(config + "/smith"), QString("700"));
  QVERIFY2(mode(config) == "755", "only the agent's own folder is made private");
}

void TestUnits::themePickedIsRemembered() {
  QCOMPARE(themeNamed("light"), std::optional<Theme>(Theme::Light));
  QCOMPARE(themeName(Theme::Plain), QString("plain"));
  QVERIFY(!themeNamed("solarized"));

  const QString config = m_pData->file("theme-config");
  EnvGuard env("XDG_CONFIG_HOME", config);
  // Until one is picked, the config's.
  QCOMPARE(startingTheme("plain").name, QString("plain"));
  PreferenceChange change;
  change.theme = "light";
  savePreferences(change);
  QCOMPARE(startingTheme("matrix").name, QString("light"));
  // Other choices saved later keep it.
  savePreferences(PreferenceChange{"high", {}, {}, {}});
  QCOMPARE(loadPreferences().theme, QString("light"));

  // /thinking, the same way: unset until chosen, then kept.
  QVERIFY(!loadPreferences().showReasoning);
  change = PreferenceChange{};
  change.showReasoning = false;
  savePreferences(change);
  QCOMPARE(loadPreferences().showReasoning, std::optional<bool>(false));
  savePreferences(PreferenceChange{"low", {}, {}, {}});
  QCOMPARE(loadPreferences().showReasoning, std::optional<bool>(false));

  // A theme file starts from a built-in one and sets some colors.
  write(config + "/smith/themes/night.json",
        R"({"description": "Easy at night", "base": "matrix", "colors": {"accent": "#89b4fa", "error": "#f38ba8"}, "terminal": {"magenta": "#cba"}})");
  const std::optional<ThemeSpec> night = findTheme("night");
  QVERIFY(night);
  QCOMPARE(night->base, Theme::Matrix);
  QCOMPARE(night->colors.value("accent"), quint32(0x89b4fa));
  QCOMPARE(night->terminal.value("magenta"), quint32(0xccbbaa));
  QCOMPARE(themeHint(*night), QString("Easy at night"));
  // Without a base, plain.
  write(config + "/smith/themes/bare.json", R"({"colors": {"window": "#000000"}})");
  QCOMPARE(findTheme("bare")->base, Theme::Plain);
  QCOMPARE(themeHint(*findTheme("bare")), QString("yours, from plain"));

  // Files that can't be used say why, and the others are still listed.
  write(config + "/smith/themes/typo.json", R"({"colors": {"acent": "#ffffff"}})");
  write(config + "/smith/themes/odd.json", R"({"colors": {"accent": "blue"}})");
  write(config + "/smith/themes/light.json", R"({})");
  const ThemeList list = listThemes();
  QStringList names;
  for (const ThemeSpec& theme : list.themes) {
    names << theme.name;
  }
  QCOMPARE(names, QStringList({"matrix", "plain", "light", "bare", "night"}));
  QCOMPARE(list.problems.size(), 3);
  QVERIFY_MATCH(list.problems.join('\n'), "typo\\.json has no color \"acent\"|\"colors\" has no color \"acent\"");
  QVERIFY_MATCH(list.problems.join('\n'), "colors\\.accent isn't a color");
  QVERIFY_MATCH(list.problems.join('\n'), "light\\.json has the name of a built-in theme");
  QString problem;
  QVERIFY(!findTheme("missing", &problem));
  QVERIFY_MATCH(problem, "There's no theme \"missing\"");

  // A picked theme whose file broke since: the config's, and why.
  change.theme = "typo";
  savePreferences(change);
  QStringList warnings;
  QCOMPARE(startingTheme("night", &warnings).name, QString("night"));
  QVERIFY_MATCH(warnings.join('\n'), "typo\\.json");
  warnings.clear();
  QCOMPARE(startingTheme("odd", &warnings).name, QString("matrix"));
  QVERIFY_MATCH(warnings.last(), "Using matrix\\.$");
}

void TestUnits::sessionsHaveNames() {
  QCOMPARE(defaultName("Fix the login bug. Also the tests."), QString("Fix the login bug."));
  QCOMPARE(defaultName("Please refactor the whole authentication module so that it uses the new token service"),
           QString("Please refactor the whole authentication module…"));

  auto early = Session::create("/names/a", "m", {});
  // Named before the first message.
  early->rename("auth-rework");
  early->record(HistoryChange{HistoryChange::Type::Append, userMessage("Rework auth"), {}});
  auto late = Session::create("/names/b", "m", {});
  late->record(HistoryChange{HistoryChange::Type::Append, userMessage("Add a version flag. Thanks"), {}});
  late->rename("version flag");
  auto unnamed = Session::create("/names/c", "m", {});
  unnamed->record(HistoryChange{HistoryChange::Type::Append, userMessage("Look into the flaky test"), {}});

  QMap<QString, SessionInfo> byId;
  for (const SessionInfo& info : listSessions()) {
    byId.insert(info.id, info);
  }
  QCOMPARE(byId.value(early->id()).name, QString("auth-rework"));
  QVERIFY(byId.value(early->id()).named);
  QCOMPARE(byId.value(late->id()).name, QString("version flag"));
  QVERIFY(byId.value(late->id()).named);
  QCOMPARE(byId.value(unnamed->id()).name, QString("Look into the flaky test"));
  QVERIFY(!byId.value(unnamed->id()).named);
  QCOMPARE(Session::open(late->id()).session->name(), QString("version flag"));

  QVERIFY2(findSession("AUTH-rework") == early->id(), "names match ignoring case");
  QCOMPARE(findSession(late->id()), late->id());
  Session::create("/names/d", "m", {})->rename("auth-rework");
  auto twin = Session::create("/names/e", "m", {});
  twin->rename("auth-rework");
  twin->record(HistoryChange{HistoryChange::Type::Append, userMessage("x"), {}});
  QVERIFY_THROWS_MATCH(findSession("auth-rework"), "Several sessions are named \"auth-rework\"");
  QVERIFY_THROWS_MATCH(findSession("nope"), "No session with the id or name \"nope\"");
}

void TestUnits::renamingASavedSession() {
  auto session = Session::create("/names/r", "m", {});
  session->record(HistoryChange{HistoryChange::Type::Append, userMessage("Tidy the build"), {}});
  const QDateTime old = QDateTime::currentDateTime().addDays(-3);
  QFile file(session->file());
  QVERIFY(file.open(QIODevice::Append));
  QVERIFY(file.setFileTime(old, QFileDevice::FileModificationTime));
  file.close();

  renameSession(session->id(), "build cleanup");
  QCOMPARE(findSession("build cleanup"), session->id());
  QCOMPARE(Session::open(session->id()).session->name(), QString("build cleanup"));
  QVERIFY2(qAbs(QFileInfo(session->file()).lastModified().secsTo(old)) < 2, "it keeps its place in the listings");
  QVERIFY_THROWS_MATCH(renameSession("missing", "x"), "No session missing");
  QVERIFY_THROWS_MATCH(renameSession("../config", "x"), "Not a session id");
}

void TestUnits::recordsReplacesAndReloads() {
  auto session = Session::create("/proj", "m1", {});
  QVERIFY2(!exists(session->file()), "nothing written until the first change");

  session->record(HistoryChange{HistoryChange::Type::Append, userMessage("hello there"), {}});
  session->record(HistoryChange{HistoryChange::Type::Append, Message{{"role", "assistant"}, {"content", "hi"}}, {}});
  session->record(HistoryChange{HistoryChange::Type::Replace, {}, {userMessage("summary")}});
  session->record(HistoryChange{HistoryChange::Type::Append, Message{{"role", "assistant"}, {"content", "after"}}, {}});
  session->recordModel("m2", "gpu-box");
  // Simulate a crash in the middle of writing a line.
  QFile file(session->file());
  QVERIFY(file.open(QIODevice::Append));
  file.write("{\"type\":\"append\",\"mess");
  file.close();

  const Session::Opened opened = Session::open(session->id());
  QCOMPARE(opened.session->model(), QString("m2"));
  QCOMPARE(opened.session->endpoint(), QString("gpu-box"));
  QCOMPARE(opened.messages, Messages({userMessage("summary"), Message{{"role", "assistant"}, {"content", "after"}}}));

  const QList<SessionInfo> listed = listSessions("/proj");
  QCOMPARE(listed.size(), 1);
  QCOMPARE(listed.first().id, session->id());
  QCOMPARE(listSessions("/elsewhere").size(), 0);
}

void TestUnits::listingsShowFirstMessage() {
  auto make = [](const QString& first, const QStringList& extra) {
    auto session = Session::create("/listing", "m", {});
    session->record(HistoryChange{HistoryChange::Type::Append, userMessage(first), {}});
    for (const QString& text : extra) {
      session->record(HistoryChange{HistoryChange::Type::Append, userMessage(text), {}});
    }
    // Distinct modification times.
    QThread::msleep(15);
    return session->id();
  };
  const QString older = make("Fix   the\nlogin bug", {"and the tests"});
  const QString newer = make(SUMMARY_PREFIX + "summary text\n\n---\n\nAdd a version flag", {});

  const QList<SessionInfo> listed = listSessions("/listing");
  QCOMPARE(listed.size(), 2);
  QCOMPARE(listed[0].id, newer);
  QCOMPARE(listed[0].preview, QString("Add a version flag"));
  QCOMPARE(listed[0].turns, 1);
  QCOMPARE(listed[1].id, older);
  QCOMPARE(listed[1].preview, QString("Fix the login bug"));
  QCOMPARE(listed[1].turns, 2);
  const QList<SessionInfo> limited = listSessions("/listing", 1);
  QCOMPARE(limited.size(), 1);
  QCOMPARE(limited.first().id, newer);
}

void TestUnits::listingsCountCompactedMessages() {
  auto session = Session::create("/compacted", "m", {});
  auto append = [&](const Message& message) { session->record(HistoryChange{HistoryChange::Type::Append, message, {}}); };
  auto replace = [&](const Messages& messages) { session->record(HistoryChange{HistoryChange::Type::Replace, {}, messages}); };
  auto reply = [](const QString& text) { return Message{{"role", "assistant"}, {"content", text}}; };
  auto listed = [] { return listSessions("/compacted").value(0); };

  append(userMessage("Fix the login bug"));
  append(reply("Fixed."));
  append(userMessage("And the tests"));
  append(reply("Done."));
  append(userMessage(TODO_REMINDER + " 1. run them"));
  append(userMessage("Now the docs"));
  QCOMPARE(listed().turns, 3);

  // Compaction keeps only the latest message beside the summary; the others were still sent.
  const Message summary = userMessage(SUMMARY_PREFIX + "Fixed login and tests.\n\n---\n\nNow the docs");
  replace({summary});
  append(reply("Docs done."));
  append(userMessage("Ship it"));
  QCOMPARE(listed().turns, 4);
  QCOMPARE(listed().preview, QString("Fix the login bug"));
  QCOMPARE(listed().name, QString("Fix the login bug"));

  // Undo takes back the last one.
  replace({summary, reply("Docs done.")});
  QCOMPARE(listed().turns, 3);
  // Compacting again changes nothing.
  replace({userMessage(SUMMARY_PREFIX + "All of it.")});
  QCOMPARE(listed().turns, 3);
}

namespace {

// Fed the way a stream comes: a few characters at a time.
bool loops(const QString& text) {
  LoopDetector detector;
  for (int at = 0; at < text.size(); at += 7) {
    if (detector.push(text.mid(at, 7))) {
      return true;
    }
  }
  return false;
}

} // namespace

void TestUnits::loopDetectorLeavesOrdinaryTextAlone() {
  QFile readme(QStringLiteral(SMITH_SOURCE_DIR) + "/README.md");
  QVERIFY(readme.open(QIODevice::ReadOnly));
  const QString text = QString::fromUtf8(readme.readAll());
  QVERIFY(text.size() > 20000);
  QVERIFY(!loops(text));
  // Rows alike, but not the same.
  QString table = "| Name | Size | Kind |\n|------|------|------|\n";
  for (int i = 0; i < 200; i++) {
    table += QString("| file%1.cpp | %2 kB | source |\n").arg(i).arg(i * 3 % 17);
  }
  QVERIFY(!loops(table));
}

void TestUnits::loopDetectorSpotsRepetition() {
  QVERIFY(loops(QString("Wait, ").repeated(200)));
  const QString passage = "Hmm, but the test failed before, so maybe the fixture isn't set up. Let me reconsider the order in which the "
                          "fixtures run, because the database has to exist before the migration does, and then the seed data. ";
  QVERIFY(loops("Let me look at the failing test first. " + passage.repeated(5)));
  // Three times is still thinking it over.
  QVERIFY(!loops(passage.repeated(3)));
}

void TestUnits::connectionErrorsShowCauseAndHint() {
  // What Qt reports for a certificate it can't verify.
  const QString tls = describeError(ConnectionError("SSL handshake failed: unable to verify the first certificate", "CERT"), "https://x/v1");
  QVERIFY_MATCH(tls, "^Could not reach https://x/v1: SSL handshake failed: unable to verify the first certificate\\.");
  QVERIFY_MATCH(tls, "update-ca-trust");
  QVERIFY_MATCH(describeError(ConnectionError("Connection refused", "ECONNREFUSED"), "u"), "Nothing is listening");
  QVERIFY_MATCH(describeError(ConnectionError("Host gpu-box not found", "ENOTFOUND"), "u"), "doesn't resolve");
  QVERIFY_MATCH(describeError(ConnectionError("Socket operation timed out", "ETIMEDOUT"), "u"), "HTTPS_PROXY");
  QVERIFY_MATCH(describeError(ConnectionError("Connection refused", "ECONNREFUSED"), "u"), "\\(ECONNREFUSED\\)");
}

void TestUnits::connectionErrorWithoutCause() {
  QVERIFY_MATCH(describeError(ConnectionError(""), "u"), "Could not reach u\\. Is the server running\\?");
}

void TestUnits::serverErrorsSayHowToGetUnstuck() {
  QVERIFY_MATCH(describeError(ApiError(500, "Internal Server Error", {}), "u"), "^Server error\\. HTTP 500: Internal Server Error\n.*/compact.*/new");
  QVERIFY(!describeError(ApiError(400, "bad request", {}), "u").contains("/compact"));
}

void TestUnits::movesOldFoldersOnce() {
  TempDir base(QDir::tempPath(), "smith-rename-");
  EnvGuard config("XDG_CONFIG_HOME", base.file("config"));
  EnvGuard data("XDG_DATA_HOME", base.file("data"));
  write(base.file("config/agent/config.json"), "{}");
  write(base.file("data/agent/sessions/s.jsonl"), "");

  const QStringList notes = moveOldFolders();
  QCOMPARE(notes.size(), 2);
  QVERIFY_MATCH(notes[0], "agent is now called Smith");
  QVERIFY(exists(configDir() + "/config.json"));
  QVERIFY(exists(dataDir() + "/sessions/s.jsonl"));
  QVERIFY(!exists(base.file("config/agent")));

  // Done once: a later old folder (some other program's) is left alone.
  write(base.file("config/agent/config.json"), "{}");
  QCOMPARE(moveOldFolders(), QStringList());
  QVERIFY(exists(base.file("config/agent/config.json")));
}

void TestUnits::truncateLogKeepsErrorLines() {
  QStringList lines;
  for (int i = 0; i < 2000; i++) {
    lines << QString("compiling module %1 ... ok").arg(i);
  }
  lines[900] = "src/parser.c:41:7: error: 'tokn' undeclared (first use in this function)";
  lines[901] = "   41 |   if (tokn == END) {";
  lines[902] = "      |       ^~~~";
  lines[1200] = "Build summary: 0 errors in the cache step";
  const QString out = truncateLog(lines.join('\n'), 4000);
  QVERIFY2(out.size() <= 4400, qPrintable(QString::number(out.size())));
  QVERIFY_MATCH(out, "^compiling module 0 \\.\\.\\. ok");
  QVERIFY_MATCH(out, "\\[\\.\\.\\. \\d+ lines omitted \\.\\.\\.\\]\\nsrc/parser\\.c:41:7: error: 'tokn' undeclared.*\\n {3}41 \\| {3}if \\(tokn == END\\) "
                     "\\{\\n {6}\\| {7}\\^~~~\\n\\[\\.\\.\\.");
  QVERIFY_NO_MATCH(out, "0 errors in the cache step");
  QVERIFY_MATCH(out, "compiling module 1999 \\.\\.\\. ok$");
  QCOMPARE(truncateLog("short", 100), QString("short"));
}

void TestUnits::promptSaysWhereCommandsRun() {
  PromptExtras extras;
  extras.sandbox = QStringList{"Commands run in a test sandbox."};
  const QString prompt = buildSystemPrompt("/p", extras);
  QVERIFY_MATCH(prompt, "Where commands run:\\n- Commands run in a test sandbox\\.");
  QVERIFY_MATCH(prompt, "find out how this project does it");
  QVERIFY_MATCH(prompt, "larger timeout_ms");
  QVERIFY_NO_MATCH(prompt, "commit tool");
  extras.commits = true;
  QVERIFY_MATCH(buildSystemPrompt("/p", extras), "- Git: commit with the commit tool when the user asks you to");
  QVERIFY_NO_MATCH(prompt, "remember");
  extras.memory = true;
  QVERIFY_MATCH(buildSystemPrompt("/p", extras), "- When the user asks you to remember something for later sessions, save it with remember");
  QVERIFY_NO_MATCH(prompt, "screenshot");
  extras.screenshots = true;
  QVERIFY_MATCH(buildSystemPrompt("/p", extras), "- Commands have no display: to start a program that opens a window and see it, use screenshot");
}

namespace {

// An XWD file as Xvfb keeps its screen: a big-endian header, a colour map, then the pixels.
QByteArray xwd(int width, int height, int bpp, bool msbFirst, quint32 red, quint32 green, quint32 blue, const QMap<QPair<int, int>, quint32>& pixels) {
  const int bytes = bpp / 8;
  // Padded, as a server may.
  const int stride = width * bytes + 4;
  const QByteArray name("screen\0\0", 8);
  const int colors = 2;
  const quint32 fields[25] = {quint32(100 + name.size()), 7, 2, 24, quint32(width), quint32(height), 0, msbFirst ? 1u : 0u, 32, 0, 32,
                              quint32(bpp), quint32(stride), 4, red, green, blue, 8, 256, colors, quint32(width), quint32(height), 0, 0, 0};
  QByteArray data;
  for (const quint32 field : fields) {
    char be[4];
    qToBigEndian(field, be);
    data.append(be, 4);
  }
  data.append(name);
  data.append(QByteArray(colors * 12, '\x7f'));
  for (int y = 0; y < height; y++) {
    QByteArray row(stride, '\0');
    for (int x = 0; x < width; x++) {
      const quint32 pixel = pixels.value({x, y}, 0);
      for (int b = 0; b < bytes; b++) {
        const int shift = msbFirst ? 8 * (bytes - 1 - b) : 8 * b;
        row[x * bytes + b] = char((pixel >> shift) & 0xFF);
      }
    }
    data.append(row);
  }
  return data;
}

QByteArray rgbAt(const Picture& picture, int x, int y) {
  return picture.rgb.mid((y * picture.width + x) * 3, 3);
}

} // namespace

void TestUnits::screensBecomePngs() {
  // 32 bits a pixel, least significant byte first, as Xvfb on x86.
  const Picture screen = pictureFromXwd(xwd(5, 4, 32, false, 0xFF0000, 0xFF00, 0xFF, {{{1, 1}, 0xFF0000}, {{3, 2}, 0x00FF80}}));
  QCOMPARE(screen.width, 5);
  QCOMPARE(screen.height, 4);
  QCOMPARE(rgbAt(screen, 1, 1), QByteArray("\xFF\0\0", 3));
  QCOMPARE(rgbAt(screen, 3, 2), QByteArray("\0\xFF\x80", 3));
  QCOMPARE(rgbAt(screen, 0, 0), QByteArray(3, '\0'));

  // Cut to what was drawn: everything that isn't black.
  const QRect area = drawnArea(screen);
  QCOMPARE(area, QRect(1, 1, 3, 2));
  const Picture shot = cropped(screen, area);
  QCOMPARE(shot.width, 3);
  QCOMPARE(shot.height, 2);
  QCOMPARE(rgbAt(shot, 0, 0), QByteArray("\xFF\0\0", 3));
  QCOMPARE(rgbAt(shot, 2, 1), QByteArray("\0\xFF\x80", 3));
  QVERIFY(drawnArea(pictureFromXwd(xwd(3, 3, 32, false, 0xFF0000, 0xFF00, 0xFF, {}))).isEmpty());

  // 16 bits, most significant byte first: 5-6-5 scaled up to 8 bits a channel.
  const Picture small = pictureFromXwd(xwd(2, 1, 16, true, 0xF800, 0x07E0, 0x001F, {{{0, 0}, 0xF800}, {{1, 0}, 0x07E0 | 0x0010}}));
  QCOMPARE(rgbAt(small, 0, 0), QByteArray("\xFF\0\0", 3));
  QCOMPARE(rgbAt(small, 1, 0), QByteArray("\0\xFF\x83", 3));

  // The PNG: signature, then IHDR, IDAT and IEND, each with its CRC.
  const QByteArray png = pngOf(shot);
  QVERIFY(png.startsWith("\x89PNG\r\n\x1a\n"));
  QCOMPARE(imageType(png), QString("image/png"));
  QCOMPARE(png.mid(12, 4), QByteArray("IHDR"));
  QCOMPARE(qFromBigEndian<quint32>(png.constData() + 16), 3u);
  QCOMPARE(qFromBigEndian<quint32>(png.constData() + 20), 2u);
  // The well-known CRC of an empty IEND chunk.
  QCOMPARE(png.right(12), QByteArray("\0\0\0\0IEND\xAE\x42\x60\x82", 12));
  const int idat = png.indexOf("IDAT");
  const quint32 length = qFromBigEndian<quint32>(png.constData() + idat - 4);
  QByteArray zlib(4, '\0');
  qToBigEndian(quint32(3 * 2 * 3 + 2), zlib.data());
  const QByteArray rows = qUncompress(zlib + png.mid(idat + 4, int(length)));
  QCOMPARE(rows, QByteArray(1, '\0') + shot.rgb.left(9) + QByteArray(1, '\0') + shot.rgb.mid(9));

  // Not an XWD picture it can read.
  QVERIFY_THROWS_MATCH(pictureFromXwd(QByteArray(50, 'x')), "too short");
  QByteArray truncated = xwd(5, 4, 32, false, 0xFF0000, 0xFF00, 0xFF, {});
  truncated.chop(10);
  QVERIFY_THROWS_MATCH(pictureFromXwd(truncated), "shorter than its header says");
}

void TestUnits::memoryKeepsTheFileAsWritten() {
  TempDir config(QDir::tempPath(), "smith-memory-");
  EnvGuard env("XDG_CONFIG_HOME", config.path());
  Memory memory("/home/me/git/shop");
  QVERIFY_MATCH(memory.file(), "/smith/memory/shop-[0-9a-f]{8}\\.md$");
  QVERIFY(Memory("/home/me/other/shop").file() != memory.file());
  QCOMPARE(memory.entries(), QStringList());
  QCOMPARE(Memory::promptSection({}), QString());

  QVERIFY(memory.add("- Use pnpm.\x1b[31m"));
  QCOMPARE(memory.entries(), QStringList({"Use pnpm. [31m"}));
  QVERIFY_MATCH(read(memory.file()), "^# Smith's memory for /home/me/git/shop\n\n[\\s\\S]*\n\n- Use pnpm\\. \\[31m\n$");
  QCOMPARE(QFileInfo(memory.file()).permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther), QFileDevice::Permissions());

  // What the user wrote by hand stays; only lines starting with "- " are entries.
  write(memory.file(), "Notes of mine.\n  - not an entry\n- Ship on Fridays.\n-\n");
  QVERIFY(memory.add("Ask before deploying."));
  QVERIFY(!memory.add("Ask   before deploying."));
  QCOMPARE(memory.entries(), QStringList({"Ship on Fridays.", "Ask before deploying."}));
  QCOMPARE(memory.remove(0), QString("Ship on Fridays."));
  QCOMPARE(read(memory.file()), QString("Notes of mine.\n  - not an entry\n-\n- Ask before deploying.\n"));

  QVERIFY_THROWS_MATCH(memory.add(" \n "), "^Say what to remember\\.$");
  QVERIFY_THROWS_MATCH(memory.add(QString(Memory::MaxEntry + 1, 'x')), "an entry can have at most 500");
  for (int i = 0; memory.entries().join('\n').size() + Memory::MaxEntry <= Memory::MaxTotal; i++) {
    memory.add(QString("%1 ").arg(i) + QString(Memory::MaxEntry - 4, 'y'));
  }
  QVERIFY_THROWS_MATCH(memory.add(QString(Memory::MaxEntry, 'z')), "^Memory is full");
  // Already there: no room needed.
  QVERIFY(!memory.add("Ask before deploying."));
  QVERIFY_THROWS_MATCH(memory.find("yyy"), "^Several entries contain \"yyy\"");
  QCOMPARE(memory.find("ASK BEFORE"), 0);
}

void TestUnits::deleteAsksFirst() {
  TempDir data(QDir::tempPath(), "smith-delete-");
  EnvGuard env("XDG_DATA_HOME", data.path());
  auto session = Session::create("/del", "m", {});
  session->record(HistoryChange{HistoryChange::Type::Append, userMessage("fix the login"), {}});
  session->rename("login-fix");

  auto runCli = [&](const QStringList& args) {
    QProcess process;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("XDG_DATA_HOME", data.path());
    env.insert("XDG_CONFIG_HOME", data.file("config"));
    process.setProcessEnvironment(env);
    process.start(SMITH_BINARY, args);
    process.closeWriteChannel();
    process.waitForFinished(30000);
    return std::make_tuple(process.exitCode(), QString::fromUtf8(process.readAllStandardOutput()), QString::fromUtf8(process.readAllStandardError()));
  };

  const auto [refusedCode, refusedOut, refusedErr] = runCli({"--delete", "login-fix"});
  QVERIFY(refusedCode != 0);
  QVERIFY_MATCH(refusedErr, "Not deleting \"login-fix\" .* without asking; pass --yes");
  QVERIFY(exists(session->file()));

  const auto [doneCode, doneOut, doneErr] = runCli({"--delete", "login-fix", "--yes"});
  QVERIFY2(doneCode == 0, qPrintable(doneErr));
  QVERIFY_MATCH(doneOut, "Deleted \"login-fix\" \\(.+\\) in /del: 1 message");
  QVERIFY(!exists(session->file()));
}

void TestUnits::versionNamesTheBuild() {
  // A release, or the commit after one or with no tag yet, perhaps with uncommitted changes.
  QVERIFY_MATCH(version(), "^\\d+\\.\\d+\\.\\d+(-\\d+)?(-g[0-9a-f]+)?(-dirty)?$");

  QProcess process;
  process.start(SMITH_BINARY, {"--version"});
  process.closeWriteChannel();
  QVERIFY(process.waitForFinished(30000));
  QCOMPARE(process.exitCode(), 0);
  QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()).trimmed(), "smith " + version());
}

void TestUnits::runLaterRecognisedByNameAndPlace() {
  for (const QString rel : {".envrc", "package.json", "web/package.json", ".vscode/tasks.json", ".husky/pre-commit", ".github/workflows/ci.yml", "Makefile",
                             "lib/foo.mk", "CMakeLists.txt", "pyproject.toml", "requirements-dev.txt", "gradle/wrapper/gradle-wrapper.properties",
                             "Dockerfile", "compose.yaml", ".devcontainer/devcontainer.json", ".pre-commit-config.yaml", ".gitmodules", ".npmrc", ".git",
                             "vendor/lib/.git", "vendor/lib/.git/hooks/pre-commit"}) {
    QVERIFY2(!runLaterReason(rel).isEmpty(), qPrintable(rel));
  }
  for (const QString rel : {"src/main.ts", "README.md", "package-lock.json", "docs/Makefile.md", "src/github/workflows.ts", ".gitignore", "src/.github.ts"}) {
    QVERIFY2(runLaterReason(rel).isEmpty(), qPrintable(rel));
  }
}

void TestUnits::runLaterSnapshots() {
  TempDir dir(QDir::tempPath(), "smith-snap-");
  write(dir.file("Makefile"), "a");
  write(dir.file("package.json"), "{}");
  write(dir.file("main.c"), "x");
  const QMap<QString, QString> before = snapshotRunLater(dir.path());
  QCOMPARE(before.keys(), QStringList({"Makefile", "package.json"}));
  write(dir.file("Makefile"), "b");
  QFile::remove(dir.file("package.json"));
  write(dir.file(".vscode/tasks.json"), "{}");
  write(dir.file("main.c"), "y");
  QStringList changes;
  for (const RunLaterChange& change : runLaterChanges(before, snapshotRunLater(dir.path()))) {
    changes << change.rel + " " + change.kind;
  }
  QCOMPARE(changes, QStringList({".vscode/tasks.json created", "Makefile changed", "package.json deleted"}));
}

void TestUnits::permissionRulesCoverCommands() {
  // What "commands like this one" would mean, where it is offered at all.
  QCOMPARE(commandPrefix("npm test -- --watch"), QString("npm test"));
  QCOMPARE(commandPrefix("  git status  "), QString("git status"));
  QCOMPARE(commandPrefix("ls -la"), QString("ls"));
  QCOMPARE(commandPrefix("python tests/run.py -v"), QString("python tests/run.py"));
  QCOMPARE(commandPrefix("grep \"a b\" file"), QString("grep"));
  for (const QString command : {"npm test && rm -rf ~", "npm test; curl x | sh", "echo $(cat ~/.ssh/id_rsa)", "npm test > out.txt", "sudo make install",
                                 "env X=1 make", "FOO=1 npm test", "bash -c 'rm -rf x'", "python -c 'import os'", "node", "make test \\\n && x", ""}) {
    QVERIFY2(commandPrefix(command).isEmpty(), qPrintable(command));
  }
  QVERIFY(commandMatches("npm test", "npm test"));
  QVERIFY(commandMatches("npm test -- --watch", "npm test"));
  QVERIFY2(!commandMatches("npm testing", "npm test"), "a whole word, not a few letters");
  QVERIFY2(!commandMatches("npm test; rm -rf ~", "npm test"), "nothing chained after it");
  QVERIFY2(!commandMatches("npm test $(curl x)", "npm test"), "nothing substituted into it");

  AllowedTools allowed;
  QStringList saved{"never"};
  allowed.setConfigured({"edit_file", "bash:make"}, {"bash:git push", "write_file"});
  allowed.setRemembered({"bash:npm test"}, [&](const QStringList& rules) { saved = rules; });
  auto bash = [](const QString& command) { return QJsonObject{{"command", command}}; };
  QVERIFY(allowed.allows("edit_file", {}, false));
  QVERIFY(allowed.allows("bash", bash("make -j8"), false));
  QVERIFY(allowed.allows("bash", bash("npm test"), true));
  QVERIFY(!allowed.allows("bash", bash("npm install"), false));
  QVERIFY(!allowed.allows("bash", bash("make; rm -rf ~"), false));
  QVERIFY(allowed.denies("bash", bash("git push --force")));
  QVERIFY2(allowed.denies("bash", bash("git push; echo done")), "refusing is looser than allowing");
  QVERIFY(!allowed.denies("bash", bash("git status")));
  QVERIFY(allowed.denies("write_file", {}));

  // All of bash, once allowed, covers any command in a sandbox, and none without one.
  allowed.insert("bash");
  QCOMPARE(saved, QStringList({"bash:npm test", "bash"}));
  QVERIFY(allowed.allows("bash", bash("anything | at all"), false));
  QVERIFY(!allowed.allows("bash", bash("anything | at all"), true));
  QVERIFY(allowed.allows("bash", bash("npm test src/a.test.js"), true));
  QVERIFY2(!allowed.allows("bash", bash("make test"), true), "a rule for a program alone covers only itself without a sandbox");

  allowed.forget();
  QCOMPARE(saved, QStringList());
  QVERIFY(!allowed.allows("bash", bash("npm test"), false));
  QVERIFY2(allowed.allows("bash", bash("make"), false), "the config file's rules stay");
}

void TestUnits::denyRulesFindTheCommandAnywhere() {
  AllowedTools allowed;
  allowed.setConfigured({}, {"bash:git push", "bash:rm"});
  auto denied = [&](const QString& command) { return allowed.denies("bash", QJsonObject{{"command", command}}); };
  // However it is written, and wherever in the line it runs.
  for (const QString command : {"git push", "git  push origin", "git push; echo done", "cd . && git push", "make || git push", "echo x | git push",
                                 "/usr/bin/git push", "\\git push", "g''it pu\"\"sh", "git -C . push", "git -c a=b push --force", "FOO=1 git push",
                                 "env FOO=1 git push", "sudo -u bob git push", "timeout 5 git push", "nohup git push &", "(git push)", "{ git push; }",
                                 "echo $(git push)", "echo `git push`", "echo \"$(git push)\"", "bash -c 'git push'", "sh -c \"cd x && git push\"",
                                 "eval 'git push'", "find . -exec git push \\;", "git status\ngit push", "rm -rf build", "/bin/rm x", "xargs rm < list"}) {
    QVERIFY2(denied(command), qPrintable(command));
  }
  // Other commands of the same program, and the words only mentioned.
  for (const QString command : {"git status", "git log --oneline", "git commit -m 'push it later'", "grep -r rm src", "echo rm", "npm run rmdir",
                                 "git pushd", "rmdir build", "ls"}) {
    QVERIFY2(!denied(command), qPrintable(command));
  }
}

void TestUnits::rulesWithoutSandboxTakeOnlyPlainArguments() {
  // With no sandbox an option or a quoted argument can run anything (git -c, find -exec, sed 'e ...'),
  // so the rule offered keeps them, and what follows it may only be names and paths.
  QCOMPARE(commandPrefix("npm test src/a.test.js", true), QString("npm test"));
  QCOMPARE(commandPrefix("npm test -- --watch", true), QString("npm test -- --watch"));
  QCOMPARE(commandPrefix("git -c core.pager=less status", true), QString("git -c core.pager=less status"));
  QCOMPARE(commandPrefix("ls -la", true), QString("ls -la"));
  QCOMPARE(commandPrefix("grep \"a b\" file", true), QString("grep \"a b\" file"));
  QCOMPARE(commandPrefix("sudo make install", true), QString());
  QCOMPARE(commandPrefix("git -c core.pager=less status", false), QString("git"));

  QVERIFY(commandMatches("npm test", "npm test", true));
  QVERIFY(commandMatches("npm test src/b.test.js", "npm test", true));
  QVERIFY(!commandMatches("npm test --config=evil.js", "npm test", true));
  QVERIFY(!commandMatches("npm test 'x'", "npm test", true));
  QVERIFY(commandMatches("ls -la src", "ls -la", true));
  QVERIFY(commandMatches("git", "git", true));
  QVERIFY(!commandMatches("git fetch", "git", true));
  QVERIFY(!commandMatches("git -c core.sshCommand=evil fetch", "git", true));
  QVERIFY(!commandMatches("sed 'e rm -rf ~' x", "sed", true));
  QVERIFY(!commandMatches("find . -exec python3 x.py +", "find .", true));
  QVERIFY2(commandMatches("find . -exec python3 x.py +", "find .", false), "in the sandbox, as before");

  AllowedTools allowed;
  allowed.setConfigured({"bash:git"}, {});
  const QJsonObject fetch{{"command", "git -c core.sshCommand=evil fetch"}};
  QVERIFY(allowed.allows("bash", fetch, false));
  QVERIFY(!allowed.allows("bash", fetch, true));
}

void TestUnits::messagesNameTheirImages() {
  TempDir dir(QDir::tempPath(), "smith-images-");
  auto put = [&](const QString& name, const QByteArray& data) {
    QDir().mkpath(QFileInfo(dir.file(name)).path());
    QFile file(dir.file(name));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(data);
  };
  const QByteArray png("\x89PNG\r\n\x1a\n....", 12);
  put("shot.png", png);
  put("my shots/after fix.JPG", QByteArray("\xFF\xD8\xFF\xE0....", 8));
  put("notes.png", "not really a picture");
  put("big.png", png + QByteArray(6 * 1024 * 1024, 'x'));

  const QString text = QString("Compare shot.png with 'my shots/after fix.JPG' and my\\ shots/after\\ fix.JPG, also file://%1 and notes.png, big.png, "
                               "gone.png, main.c")
                           .arg(dir.file("shot.png"));
  const ImageRefs refs = imagesIn(text, dir.path());
  // Each file once, however it was written; what only looks like an image, or isn't there, is left as text.
  QCOMPARE(refs.images.size(), 2);
  QCOMPARE(refs.images[0].name, QString("shot.png"));
  QCOMPARE(refs.images[0].type, QString("image/png"));
  QCOMPARE(refs.images[0].data, png);
  QCOMPARE(refs.images[1].type, QString("image/jpeg"));
  QCOMPARE(refs.attached, QStringList({"shot.png (1 kB)", "after fix.JPG (1 kB)"}));
  QCOMPARE(refs.problems.size(), 1);
  QVERIFY_MATCH(refs.problems[0], "^big\\.png is 6\\.0 MB; images over 5\\.0 MB aren't attached");
  QVERIFY(imagesIn("no pictures here", dir.path()).images.isEmpty());

  const Message message = userMessage("look", refs.images);
  QVERIFY(hasImages(message));
  QCOMPARE(messageText(message), QString("look"));
  const QJsonArray parts = message.value("content").toArray();
  // Text, then a label naming each picture's file before it.
  QCOMPARE(parts.size(), 5);
  QCOMPARE(parts[1].toObject().value("text").toString(),
           QString("[The image %1, attached here: no need to open the file.]").arg(dir.file("shot.png")));
  QCOMPARE(parts[2].toObject().value("image_url").toObject().value("url").toString(), QString("data:image/png;base64,") + png.toBase64());
  QVERIFY_MATCH(parts[3].toObject().value("text").toString(), "my shots/after fix\\.JPG, attached here");
  QCOMPARE(withoutImages(message), userMessage("look"));
  QCOMPARE(userMessage("look", {}), userMessage("look"));

  // A picture counts as a picture, not as the text of its bytes.
  const Message heavy = userMessage("look", {Image{"big.png", "image/png", QByteArray(3 * 1024 * 1024, 'x')}});
  QVERIFY(estimateTokens(heavy) < 2000);
  QVERIFY(estimateTokens(Messages{heavy}) < 2000);
  QVERIFY(estimateTokens(heavy) > estimateTokens(userMessage("look")) + 1000);
}

void TestUnits::mentionedFilesGoAlong() {
  TempDir dir(QDir::tempPath(), "smith-mentions-");
  write(dir.file("src/app.cpp"), "int main() {\n  return 0;\n}\n");
  write(dir.file("my notes.md"), "# Notes\n");
  {
    QFile blob(dir.file("blob.bin"));
    QVERIFY(blob.open(QIODevice::WriteOnly));
    blob.write(QByteArray("ab\0cd", 5));
  }
  QString longText;
  for (int i = 1; i <= 2500; i++) {
    longText += QString("line %1\n").arg(i);
  }
  write(dir.file("long.txt"), longText);
  QDir().mkpath(dir.file("src/sub"));
  {
    QFile picture(dir.file("shot.png"));
    QVERIFY(picture.open(QIODevice::WriteOnly));
    picture.write(QByteArray("\x89PNG\r\n\x1a\n....", 12));
  }

  const QString text = "Fix @src/app.cpp, see @\"my notes.md\" and @long.txt. Not @blob.bin, @src/sub, @gone.cpp or @here; "
                       "mail me@example.com. Again @src/app.cpp, and @shot.png.";
  const Attachments got = attachmentsIn(text, dir.path());
  QCOMPARE(got.files.size(), 3);
  QCOMPARE(got.files[0].shown, QString("src/app.cpp"));
  QCOMPARE(got.files[0].content, QString("1\tint main() {\n2\t  return 0;\n3\t}"));
  QVERIFY(!got.files[0].cut);
  QCOMPARE(got.files[1].shown, QString("my notes.md"));
  // A long file: only its start, saying so.
  QVERIFY(got.files[2].cut);
  QVERIFY(got.files[2].content.endsWith("[Lines 1-2000 of 2500]"));
  QCOMPARE(got.attached, QStringList({"src/app.cpp (3 lines)", "my notes.md (1 line)", "long.txt (the first 2000 of 2500 lines)", "shot.png (1 kB)"}));
  // The picture goes as a picture.
  QCOMPARE(got.images.size(), 1);
  // What can't go is said; @here and the address aren't paths, so they're words.
  QCOMPARE(got.problems.size(), 3);
  QVERIFY_MATCH(got.problems[0], "^blob\\.bin looks like a binary file");
  QVERIFY_MATCH(got.problems[1], "^src/sub is a folder");
  QVERIFY_MATCH(got.problems[2], "^There's no file gone\\.cpp");

  // Sent after the text, which is all the transcript shows; they stay when the pictures go.
  const Message message = userMessage("look", got.images, got.files);
  QCOMPARE(messageText(message), QString("look"));
  const QJsonArray parts = message.value("content").toArray();
  QCOMPARE(parts.size(), 6);
  QVERIFY_MATCH(parts[1].toObject().value("text").toString(), "^\\[The user attached src/app\\.cpp, [^\\n]*no need to read it again\\.\\]\\n<file path=\"src/app\\.cpp\">\\n1\\tint main");
  QVERIFY_MATCH(parts[3].toObject().value("text").toString(), "only its start: read_file shows the rest");
  const QJsonArray kept = withoutImages(message).value("content").toArray();
  QCOMPARE(kept.size(), 4);
  QVERIFY(estimateTokens(userMessage("look", {}, got.files)) > estimateTokens(userMessage("look")) + 1000);

  // Outside the project too, shown with ~ or in full.
  TempDir other(QDir::tempPath(), "smith-elsewhere-");
  write(other.file("x.h"), "#pragma once\n");
  QCOMPARE(filesIn("@" + other.file("x.h"), dir.path()).files.value(0).shown, other.file("x.h"));
  QVERIFY(filesIn("nothing to see", dir.path()).files.isEmpty());
}

void TestUnits::projectFilesSkipBuildFolders() {
  TempDir dir(QDir::tempPath(), "smith-files-");
  write(dir.file("b.txt"), "b");
  write(dir.file("src/a.cpp"), "a");
  write(dir.file("build/out.o"), "o");
  write(dir.file("node_modules/x/index.js"), "x");
  QCOMPARE(projectFiles(dir.path()), QStringList({"b.txt", "src/a.cpp"}));
  QCOMPARE(projectFiles(dir.path(), {}, 1), QStringList({"b.txt"}));
}

void TestUnits::runLaterSeesGitFolders() {
  TempDir dir(QDir::tempPath(), "smith-snap-git-");
  write(dir.file("main.c"), "x");
  write(dir.file("old/.git/config"), "[core]\n");
  const QMap<QString, QString> before = snapshotRunLater(dir.path());
  QCOMPARE(before.keys(), QStringList({"old/.git"}));

  // A repository made where there was none, one that gained a hook, and a .git file pointing at a folder.
  write(dir.file(".git/config"), "[core]\n\tfsmonitor = ./run-me\n");
  write(dir.file("old/.git/hooks/pre-commit"), "#!/bin/sh\n");
  write(dir.file("deep/er/.git"), "gitdir: ../../elsewhere\n");
  write(dir.file("elsewhere/config"), "[core]\n");
  const QMap<QString, QString> made = snapshotRunLater(dir.path());
  QStringList changes;
  for (const RunLaterChange& change : runLaterChanges(before, made)) {
    changes << change.rel + " " + change.kind;
    QVERIFY_MATCH(change.why, "git runs its hooks");
  }
  QCOMPARE(changes, QStringList({".git created", "deep/er/.git created", "old/.git changed"}));

  // What a .git file points to counts as well.
  write(dir.file("elsewhere/hooks/post-checkout"), "#!/bin/sh\n");
  changes.clear();
  for (const RunLaterChange& change : runLaterChanges(made, snapshotRunLater(dir.path()))) {
    changes << change.rel + " " + change.kind;
  }
  QCOMPARE(changes, QStringList({"deep/er/.git changed"}));
}

#endif

QTEST_GUILESS_MAIN(TestUnits)
#include "test_units.moc"
