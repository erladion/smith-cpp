#include "App.h"

#include "tui/Markdown.h"
#include "tui/Text.h"
#include "frontend/Duration.h"
#include "View.h"

#include <QRegularExpression>

namespace Smith::Ui {

using Tui::DIM;
using Tui::fg;
using Tui::Line;
using Tui::prefixed;
using Tui::REASONING;
using Tui::Span;
using Tui::Style;
using Tui::truncate;
using Tui::wrap;

namespace {

// Columns and rows of the rain shown while the conversation is compacted (matrix theme).
constexpr int STRIP_COLS = 22;
constexpr int STRIP_ROWS = 3;
// Spinner frames per step of the status line's code stream.
constexpr int STREAM_EVERY = 4;

} // namespace

// ---- drawing ----

void App::requestRender() {
  if (m_closed || m_renderTimer.isActive()) {
    return;
  }
  m_renderTimer.start();
}

void App::render() {
  if (m_closed || m_pFullRain) {
    return;
  }
  // The animations only need a timer while one is on screen.
  if (!m_controller.turns().compacting()) {
    m_pStrip.reset();
  }
  const bool animating = ((!m_controller.turns().activity().isEmpty() || m_thinking.isValid()) && !prompting()) || streaming();
  if (animating && !m_ticker.isActive()) {
    m_ticker.start();
  } else if (!animating && m_ticker.isActive()) {
    m_ticker.stop();
  }
  m_renderer.draw(liveLines());
}

QList<Line> App::liveLines() {
  const int w = width();
  QList<Line> lines;
  if (m_live && !m_live->text.isEmpty()) {
    lines.append(Line{});
    if (m_live->kind == BlockKind::Text) {
      lines.append(Tui::markdownLines(m_live->text, w));
    } else {
      lines.append(wrap(Line{Span{m_live->text, REASONING}}, w));
    }
  }
  QString activity = m_controller.turns().activity();
  // Streamed text clears the activity; hidden reasoning isn't on screen, so the spinner stays.
  if (activity.isEmpty() && m_thinking.isValid()) {
    activity = "Thinking…";
  }
  if (!activity.isEmpty() && !prompting()) {
    const QString elapsed = m_controller.turns().elapsed() ? " · " + formatDuration(*m_controller.turns().elapsed()) : QString();
    if (m_controller.turns().compacting() && matrix() && Tui::colorsEnabled()) {
      // A strip of rain, with the activity beside its middle row.
      if (!m_pStrip) {
        Tui::Rain::Options options;
        options.frames = std::numeric_limits<double>::infinity();
        m_pStrip = std::make_unique<Tui::Rain>(STRIP_COLS, STRIP_ROWS, options);
        // Already raining when it appears.
        for (int i = 0; i < 12; i++) {
          m_pStrip->step();
        }
      }
      QList<Line> rain = m_pStrip->lines();
      rain[1].append(Span{"  Purging old memories…" + elapsed, DIM});
      lines.append(Line{});
      for (const Line& line : rain) {
        lines.append(truncate(line, w));
      }
    } else {
      const Spinner& spinner = spinnerFor(m_controller.theme().base);
      lines.append(Line{});
      lines.append(truncate(Line{Span{spinner.frames[m_frame % spinner.frames.size()], fg(spinner.color)}, Span{" " + activity + elapsed, DIM}}, w));
    }
    // The step the agent is on, from its checklist.
    const TodoList todos = m_controller.agent()->todos();
    for (const Todo& todo : todos) {
      if (todo.status == TodoStatus::InProgress && m_controller.turns().busy()) {
        const int done = todos.size() - unfinished(todos).size();
        lines.append(truncate(Line{Span{QString("  ▶ %1/%2 ").arg(done + 1).arg(todos.size()), fg(Color::Yellow)}, Span{todo.content, DIM}}, w));
        break;
      }
    }
  }
  if (const ApprovalRequest* approval = m_controller.prompts().approval()) {
    lines.append(Line{});
    lines.append(approvalBox(*approval, w, m_terminal.rows()));
  } else if (const Question* question = m_controller.prompts().question()) {
    lines.append(Line{});
    lines.append(questionBox(*question, m_questionSelected, w));
    const QList<Line> answer = prefixed(Line{Span{"› ", fg(Color::Cyan)}}, Line{Span{"  ", {}}}, m_editor.render("Your answer"), w - 4);
    lines.append(box(answer, Color::Gray, w, true));
  } else if (m_picker) {
    lines.append(Line{});
    lines.append(box(m_picker->picker->lines(), Color::Cyan, w));
  } else if (m_textPrompt && !m_controller.turns().busy()) {
    lines.append(Line{});
    lines.append(truncate(Line{Span{m_textPrompt->title, Style{.bold = true}}, Span{"  enter to confirm · esc cancels", DIM}}, w));
    const QList<Line> prompt = prefixed(Line{Span{"› ", fg(Color::Yellow)}}, Line{Span{"  ", {}}}, m_editor.render({}), w - 4);
    lines.append(box(prompt, Color::Yellow, w, true));
  } else if (!m_controller.turns().busy() || agentRunning()) {
    const QStringList queued = m_controller.agent()->queuedMessages();
    if (!queued.isEmpty()) {
      lines.append(Line{});
      for (const QString& text : queued) {
        lines.append(prefixed(Line{Span{"› ", DIM}}, Line{Span{"  ", {}}}, Line{Span{text, DIM}}, w));
      }
      lines.append(Line{Span{"  queued: the agent gets this at its next step", Style{.dim = true, .italic = true}}});
    }
    const QStringList next = m_controller.turns().nextTasks();
    if (!next.isEmpty()) {
      lines.append(Line{});
      for (int i = 0; i < next.size(); i++) {
        lines.append(prefixed(Line{Span{QString("%1. ").arg(i + 1), fg(Color::Yellow)}}, Line{Span{"   ", {}}}, Line{Span{next[i], DIM}}, w));
      }
      lines.append(Line{Span{QString("  next: %1 when this one is done · ↑ takes the last back")
                                 .arg(next.size() == 1 ? QString("starts") : QString("they start one by one")),
                             Style{.dim = true, .italic = true}}});
    }
    const bool planning = m_controller.agent()->planning();
    const QString placeholder = m_controller.turns().busy() ? "Add to what the agent is doing (enter), or queue the next task (tab)"
                                : planning     ? "Ask for a plan: the agent reads, changes nothing (shift+tab ends plan mode)"
                                               : "Ask for something, or /help";
    const QList<Line> prompt = prefixed(Line{Span{"› ", fg(planning ? Color::Blue : Color::Cyan)}}, Line{Span{"  ", {}}}, m_editor.render(placeholder), w - 4);
    lines.append(Line{});
    lines.append(box(prompt, planning ? Color::Blue : Color::Gray, w, true));
    lines.append(m_suggestions.lines(currentSuggestions(), w));
  }
  Status status;
  status.endpoint = m_controller.server()->name();
  status.model = m_controller.agent()->model();
  status.reasoning = m_controller.agent()->reasoning();
  status.tokens = m_controller.turns().tokens();
  status.limit = m_controller.turns().limit();
  status.sandboxActive = m_options.controller.sandbox->active();
  status.sandboxType = m_options.controller.sandbox->type();
  status.network = m_options.controller.sandbox->network();
  status.busy = m_controller.turns().busy();
  status.queueing = agentRunning();
  status.jobs = m_options.controller.jobs ? m_options.controller.jobs->running() : 0;
  status.worktreeBranch = m_controller.project().worktreeBranch;
  status.planning = m_controller.agent()->planning();
  status.usage = usageText(m_controller.turns().usage());
  if (streaming()) {
    const int frame = m_frame;
    status.filler = [frame](int n) { return Tui::codeStream(frame / STREAM_EVERY, n); };
  }
  lines.append(statusLine(status, w));
  return lines;
}

// ---- agent events ----

void App::onAgentEvent(const AgentEvent& event, const std::optional<Entry>& entry) {
  if (m_closed) {
    return;
  }
  if (const auto* delta = std::get_if<Event::Delta>(&event)) {
    appendDelta(delta->kind, delta->text);
  } else if (entry || std::holds_alternative<Event::ResponseEnd>(event) || std::holds_alternative<Event::ToolPrepare>(event)) {
    // What streamed so far goes above whatever comes next.
    flushLive();
  }
  if (entry) {
    print(*entry);
  }
  requestRender();
}

void App::appendDelta(BlockKind kind, const QString& text) {
  if (kind == BlockKind::Reasoning && !m_options.showReasoning) {
    if (!m_thinking.isValid()) {
      m_thinking.start();
    }
    return;
  }
  endThinking();
  // Streamed text stays in the live region until a paragraph is complete;
  // then it is printed for good, so the part being redrawn stays small.
  if (m_live && m_live->kind != kind) {
    flushLive();
  }
  QString next;
  if (m_live) {
    next = m_live->text + text;
  } else {
    static const QRegularExpression leading(R"(^\s+)");
    next = QString(text).remove(leading);
  }
  const int cut = Tui::safeSplit(next);
  if (cut > 0) {
    QString done = next.left(cut);
    while (!done.isEmpty() && done.back().isSpace()) {
      done.chop(1);
    }
    print(Entry::simple(kind == BlockKind::Text ? Entry::Kind::Text : Entry::Kind::Reasoning, done));
    next = next.mid(cut);
    while (next.startsWith('\n')) {
      next.remove(0, 1);
    }
  }
  m_live = Live{kind, next};
}

void App::endThinking() {
  if (!m_thinking.isValid()) {
    return;
  }
  print(Entry::simple(Entry::Kind::Meta, "thought for " + formatDuration(m_thinking.elapsed())));
  m_thinking.invalidate();
}

void App::flushLive() {
  endThinking();
  if (m_live && !m_live->text.trimmed().isEmpty()) {
    QString text = m_live->text;
    while (!text.isEmpty() && text.back().isSpace()) {
      text.chop(1);
    }
    print(Entry::simple(m_live->kind == BlockKind::Text ? Entry::Kind::Text : Entry::Kind::Reasoning, text));
  }
  m_live.reset();
}

} // namespace Smith::Ui
