#include "core/ToolReport.h"

#include "core/Dirs.h"
#include "core/Tool.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>
#include <optional>

namespace Smith {

namespace {

constexpr int MAX_SHAPE_CHARS = 100;
constexpr int SHAPES_PER_TOOL = 5;

struct ToolStats {
  int calls = 0;
  int failed = 0;
  int invalid = 0;
  int refused = 0;
  QList<qint64> durations;
  QHash<QString, int> errors;
};

// A count of things, with how many of them each tool had.
struct Tally {
  int count = 0;
  QMap<QString, int> byTool;

  void add(const QString& tool) {
    count++;
    byTool[tool]++;
  }
};

bool inFolder(const QString& cwd, const QString& folder) {
  if (folder.isEmpty()) {
    return true;
  }
  const QString clean = QDir::cleanPath(folder);
  return clean == "/" || cwd == clean || cwd.startsWith(clean + "/");
}

QString number(qint64 n) {
  return QLocale(QLocale::English).toString(n);
}

QString percent(int part, int whole) {
  if (part == 0) {
    return "-";
  }
  const int rounded = qRound(100.0 * part / whole);
  return rounded == 0 ? QString("<1%") : QString("%1%").arg(rounded);
}

QString duration(qint64 ms) {
  if (ms < 1000) {
    return QString("%1 ms").arg(ms);
  }
  if (ms < 60000) {
    return QString("%1 s").arg(ms / 1000.0, 0, 'f', 1);
  }
  return QString("%1 min").arg(qRound(ms / 60000.0));
}

qint64 median(QList<qint64> values) {
  if (values.isEmpty()) {
    return 0;
  }
  std::sort(values.begin(), values.end());
  return values[values.size() / 2];
}

QString normalized(QString line) {
  static const QRegularExpression quoted(R"("[^"]*"|'[^']*'|`[^`]*`)");
  // Not taking a full stop or colon after it.
  static const QRegularExpression path(R"([^\s"'`(),;<>]*/(?:[^\s"'`(),;<>]*[^\s"'`(),;<>.:])?)");
  static const QRegularExpression file(R"(\b(?!(?:e\.g|i\.e)\b)[\w-]+\.[A-Za-z]\w{0,7}\b)");
  static const QRegularExpression digits(R"((?<![\w-])\d+(?:\.\d+)*)");
  static const QRegularExpression space(R"(\s+)");
  line.replace(quoted, "\"…\"");
  line.replace(path, "<path>");
  line.replace(file, "<file>");
  line.replace(digits, "<n>");
  line = line.replace(space, " ").trimmed();
  return line.size() > MAX_SHAPE_CHARS ? line.left(MAX_SHAPE_CHARS - 1) + "…" : line;
}

// The marker Smith puts after a shell command's output, and the sandbox's note after it, if any.
std::optional<QString> commandEnding(const QStringList& lines) {
  static const QRegularExpression marker(R"(^\[(Exit code [^\]]*|Command timed out[^\]]*|Command interrupted[^\]]*)\]$)");
  for (int i = int(lines.size()) - 1; i >= 0; i--) {
    const QString line = lines[i].trimmed();
    if (!marker.match(line).hasMatch()) {
      continue;
    }
    // An exit code tells something; how long a timeout was doesn't.
    QString shape = line.startsWith("[Exit code") ? line : normalized(line);
    for (int j = i + 1; j < lines.size(); j++) {
      if (!lines[j].trimmed().isEmpty()) {
        shape += " " + normalized(lines[j]);
        break;
      }
    }
    return shape;
  }
  return std::nullopt;
}

QString shapeOf(const LoggedCall& call) {
  // The start of a long command output is the program's, not Smith's: without its ending it says nothing.
  if (call.cut && call.run.input.toObject().contains("command") && !commandEnding(call.run.output.split('\n'))) {
    return "(too much output: the log didn't keep how it ended)";
  }
  return errorShape(call.run.output);
}

// What was wrong with the arguments, one entry a problem.
QStringList invalidShapes(const QString& output) {
  if (output.startsWith("Unknown tool")) {
    return {"there's no tool by that name"};
  }
  if (output.startsWith("The arguments were not valid JSON")) {
    return {"the arguments weren't valid JSON"};
  }
  static const QRegularExpression index(R"(\[\d+\])");
  QStringList shapes;
  const QStringList lines = output.split('\n');
  for (int i = 0; i < lines.size(); i++) {
    if (!lines[i].startsWith("✖ ")) {
      continue;
    }
    QString problem = lines[i].mid(2);
    problem.remove(QRegularExpression("^Invalid input: "));
    if (problem.endsWith(", received undefined")) {
      problem = "missing (" + problem.chopped(int(QString(", received undefined").size())) + ")";
    }
    const QString at = lines.value(i + 1).trimmed();
    if (at.startsWith("→ at ")) {
      problem = QString(at.mid(5)).replace(index, "[n]") + ": " + problem;
    }
    shapes << problem;
  }
  return shapes.isEmpty() ? QStringList{normalized(output.section('\n', 0, 0))} : shapes;
}

QString refusalReason(const QString& approval) {
  if (approval == "denied") {
    return "you declined";
  }
  if (approval == "denied by the config") {
    return "the config's permissions.deny";
  }
  if (approval == "refused in plan mode") {
    return "changes tried in plan mode";
  }
  if (approval == "refused in a review") {
    return "changes tried in a review";
  }
  return approval.isEmpty() ? QString("refused") : approval;
}

// What a bash command does that a tool also does, or nothing.
QString toolFor(const QString& command, QString* word) {
  static const QRegularExpression leadingCd(R"(^\s*cd\s+\S+\s*(&&|;)\s*)");
  QString rest = command;
  while (leadingCd.match(rest).hasMatch()) {
    rest.remove(leadingCd);
  }
  rest = rest.trimmed();
  *word = rest.section(' ', 0, 0);
  static const QRegularExpression catWrites(R"(^cat\s*(>|<<))");
  if (catWrites.match(rest).hasMatch()) {
    *word = "cat >";
    return "write_file";
  }
  if (*word == "sed") {
    static const QRegularExpression inPlace(R"(\s-i\b|\s-\w*i)");
    static const QRegularExpression quiet(R"(\s-n\b)");
    if (inPlace.match(rest).hasMatch()) {
      *word = "sed -i";
      return "edit_file";
    }
    if (quiet.match(rest).hasMatch()) {
      *word = "sed -n";
      return "read_file";
    }
    return {};
  }
  static const QHash<QString, QString> tools = {
      {"cat", "read_file"}, {"head", "read_file"}, {"tail", "read_file"}, {"less", "read_file"},          {"more", "read_file"},
      {"grep", "grep"},     {"egrep", "grep"},     {"rg", "grep"},        {"ag", "grep"},                {"ack", "grep"},
      {"find", "glob or list_files"}, {"fd", "glob or list_files"},       {"fdfind", "glob or list_files"}, {"ls", "glob or list_files"},
      {"tree", "glob or list_files"},
  };
  return tools.value(*word);
}

QString byTool(const QMap<QString, int>& counts) {
  QList<QPair<QString, int>> sorted;
  for (auto it = counts.begin(); it != counts.end(); ++it) {
    sorted.append({it.key(), it.value()});
  }
  std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  QStringList parts;
  for (const auto& item : sorted) {
    parts << QString("%1 %2").arg(item.first, QString::number(item.second));
  }
  return parts.join(", ");
}

template <typename T>
QList<QPair<QString, T>> mostFirst(const QHash<QString, T>& items, std::function<int(const T&)> count) {
  QList<QPair<QString, T>> sorted;
  for (auto it = items.begin(); it != items.end(); ++it) {
    sorted.append({it.key(), it.value()});
  }
  std::sort(sorted.begin(), sorted.end(), [&](const auto& a, const auto& b) {
    return count(a.second) != count(b.second) ? count(a.second) > count(b.second) : a.first < b.first;
  });
  return sorted;
}

} // namespace

QString errorShape(const QString& output) {
  const QStringList lines = output.split('\n');
  if (const auto ending = commandEnding(lines)) {
    return *ending;
  }
  for (const QString& line : lines) {
    if (!line.trimmed().isEmpty()) {
      return normalized(line);
    }
  }
  return "(no message)";
}

QList<LoggedCall> readToolLogs(const QString& dir, const ToolReportScope& scope, const QDateTime& now) {
  const QDateTime since = now.addDays(-scope.days);
  QList<LoggedCall> calls;
  for (const QFileInfo& info : QDir(dir).entryInfoList({"*.jsonl"}, QDir::Files, QDir::Name)) {
    // Nothing in a log last written before then can be recent enough.
    if (info.lastModified() < since) {
      continue;
    }
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly)) {
      continue;
    }
    while (!file.atEnd()) {
      // A line cut short by a crash doesn't parse, and is skipped.
      const QJsonObject entry = QJsonDocument::fromJson(file.readLine()).object();
      const QDateTime time = QDateTime::fromString(entry.value("time").toString(), Qt::ISODateWithMs);
      if (!time.isValid() || time < since || !inFolder(entry.value("cwd").toString(), scope.folder)) {
        continue;
      }
      LoggedCall call;
      call.session = entry.value("session").toString(info.completeBaseName());
      call.cwd = entry.value("cwd").toString();
      call.cut = entry.contains("outputChars");
      call.run.time = entry.value("time").toString();
      call.run.tool = entry.value("tool").toString();
      call.run.input = entry.value("input");
      call.run.approval = entry.value("approval").toString();
      call.run.status = entry.value("status").toString();
      call.run.durationMs = qint64(entry.value("durationMs").toDouble());
      call.run.output = entry.value("output").toString();
      call.run.subagent = entry.value("subagent").toString();
      calls.append(call);
    }
  }
  return calls;
}

QString toolReport(const QList<LoggedCall>& calls, const ToolReportScope& scope) {
  const QString where = scope.folder.isEmpty() ? QString("in every folder") : "in " + tildify(scope.folder);
  const QString period = QString("the last %1").arg(plural(scope.days, "day"));
  if (calls.isEmpty()) {
    return QString("No tool calls were logged in %1, %2.").arg(period, where);
  }

  QHash<QString, ToolStats> tools;
  QHash<QString, Tally> invalid;
  QHash<QString, Tally> refusals;
  Tally retried;
  Tally repeated;
  struct Substitute {
    int count = 0;
    QStringList words;
  };
  QHash<QString, Substitute> substitutes;
  int bashCalls = 0;
  QSet<QString> sessions;
  // The call before, for each agent (a session's own, and each sub-agent's).
  QHash<QString, const LoggedCall*> previous;

  for (const LoggedCall& call : calls) {
    const ToolRun& run = call.run;
    sessions.insert(call.session);
    ToolStats& stats = tools[run.tool];
    stats.calls++;
    if (run.status == "ok" || run.status == "error") {
      stats.durations.append(run.durationMs);
    }
    if (run.status == "error") {
      stats.failed++;
      stats.errors[shapeOf(call)]++;
    } else if (run.status == "invalid") {
      stats.invalid++;
      for (const QString& shape : invalidShapes(run.output)) {
        invalid[shape].add(run.tool);
      }
    } else if (run.status == "denied") {
      stats.refused++;
      refusals[refusalReason(run.approval)].add(run.tool);
    }

    const QString agent = call.session + "\n" + run.subagent;
    if (const LoggedCall* before = previous.value(agent)) {
      if (before->run.tool == run.tool && before->run.input == run.input) {
        (before->run.status == "ok" ? repeated : retried).add(run.tool);
      }
    }
    previous[agent] = &call;

    if (run.tool == "bash") {
      bashCalls++;
      QString word;
      const QString tool = toolFor(run.input.toObject().value("command").toString(), &word);
      if (!tool.isEmpty()) {
        Substitute& substitute = substitutes[tool];
        substitute.count++;
        if (!substitute.words.contains(word)) {
          substitute.words << word;
        }
      }
    }
  }

  QStringList out;
  out << QString("Tool calls in %1, %2: %3 in %4.").arg(period, where, number(calls.size()), plural(int(sessions.size()), "session"));
  out << "Paths, numbers and quoted text in the messages below are replaced; read it through before you share it.";

  const auto byCalls = mostFirst<ToolStats>(tools, [](const ToolStats& s) { return s.calls; });
  int width = 4;
  for (const auto& item : byCalls) {
    width = std::max(width, int(item.first.size()));
  }
  out << "";
  out << QString("  %1  %2  %3  %4  %5  %6")
             .arg("TOOL", -width)
             .arg("CALLS", 6)
             .arg("FAILED", 6)
             .arg("INVALID", 7)
             .arg("REFUSED", 7)
             .arg("TYPICAL", 8);
  for (const auto& item : byCalls) {
    const QString& name = item.first;
    const ToolStats& stats = item.second;
    const bool ran = !stats.durations.isEmpty();
    out << QString("  %1  %2  %3  %4  %5  %6")
               .arg(name, -width)
               .arg(number(stats.calls), 6)
               .arg(percent(stats.failed, stats.calls), 6)
               .arg(percent(stats.invalid, stats.calls), 7)
               .arg(percent(stats.refused, stats.calls), 7)
               .arg(ran ? duration(median(stats.durations)) : QString("-"), 8);
  }
  out << "  FAILED: the tool reported an error. INVALID: the arguments didn't fit it.";
  out << "  REFUSED: declined, or not allowed at the time. TYPICAL: the median time it ran.";

  const auto byFailures = mostFirst<ToolStats>(tools, [](const ToolStats& s) { return s.failed; });
  if (!byFailures.isEmpty() && byFailures.first().second.failed > 0) {
    out << "" << "Most common errors";
    for (const auto& item : byFailures) {
      const QString& name = item.first;
      const ToolStats& stats = item.second;
      if (stats.failed == 0) {
        break;
      }
      out << QString("  %1: %2").arg(name, plural(stats.failed, "error"));
      const auto shapes = mostFirst<int>(stats.errors, [](const int& n) { return n; });
      int shown = 0;
      for (int i = 0; i < shapes.size() && i < SHAPES_PER_TOOL; i++) {
        out << QString("    %1× %2").arg(QString::number(shapes[i].second).rightJustified(4), shapes[i].first);
        shown += shapes[i].second;
      }
      if (shapes.size() > SHAPES_PER_TOOL) {
        out << QString("          and %1 more, of %2 other kinds").arg(QString::number(stats.failed - shown), QString::number(shapes.size() - SHAPES_PER_TOOL));
      }
    }
  }

  auto tallies = [&](const QString& title, const QHash<QString, Tally>& items) {
    if (items.isEmpty()) {
      return;
    }
    out << "" << title;
    for (const auto& item : mostFirst<Tally>(items, [](const Tally& t) { return t.count; })) {
      out << QString("  %1× %2 (%3)").arg(QString::number(item.second.count).rightJustified(4), item.first, byTool(item.second.byTool));
    }
  };
  tallies("Invalid arguments", invalid);
  tallies("Refused", refusals);

  if (retried.count > 0 || repeated.count > 0) {
    out << "" << "Wasted calls";
    if (retried.count > 0) {
      out << QString("  %1× the same call again right after it failed (%2)").arg(QString::number(retried.count).rightJustified(4), byTool(retried.byTool));
    }
    if (repeated.count > 0) {
      out << QString("  %1× the same call as the one just before it (%2)").arg(QString::number(repeated.count).rightJustified(4), byTool(repeated.byTool));
    }
  }

  if (!substitutes.isEmpty()) {
    int total = 0;
    for (const Substitute& substitute : substitutes) {
      total += substitute.count;
    }
    out << "" << QString("bash commands that a tool also does: %1 of %2").arg(number(total), plural(bashCalls, "bash call"));
    for (const auto& item : mostFirst<Substitute>(substitutes, [](const Substitute& s) { return s.count; })) {
      out << QString("  %1× %2 → %3").arg(QString::number(item.second.count).rightJustified(4), item.second.words.join(", "), item.first);
    }
  }
  return out.join('\n');
}

QString toolReport(const ToolReportScope& scope) {
  return toolReport(readToolLogs(toolLogDir(), scope), scope);
}

} // namespace Smith
