#include "core/EditMatch.h"

#include <QSet>
#include <QStringList>

#include <algorithm>

namespace Smith {

namespace {

// How alike the closest lines must be (0 to 1) to be worth showing.
constexpr double CLOSE_ENOUGH = 0.5;
// Line comparisons closestLines may make, so a huge file can't stall an edit.
constexpr qint64 MAX_COMPARISONS = 5000000;

QString rstrip(const QString& line) {
  int n = int(line.size());
  while (n > 0 && line[n - 1].isSpace()) {
    n--;
  }
  return line.left(n);
}

QString indentOf(const QString& line) {
  int n = 0;
  while (n < line.size() && (line[n] == ' ' || line[n] == '\t')) {
    n++;
  }
  return line.left(n);
}

bool blank(const QString& line) {
  return line.trimmed().isEmpty();
}

// The lines of old_string, without the empty one after a final line break.
QStringList linesOf(const QString& oldString) {
  QStringList lines = oldString.split('\n');
  if (lines.size() > 1 && lines.last().isEmpty()) {
    lines.removeLast();
  }
  return lines;
}

// The indentation all the lines that aren't blank start with.
QString commonIndent(const QStringList& lines) {
  std::optional<QString> common;
  for (const QString& line : lines) {
    if (blank(line)) {
      continue;
    }
    const QString indent = indentOf(line);
    if (!common) {
      common = indent;
      continue;
    }
    int n = 0;
    while (n < common->size() && n < indent.size() && (*common)[n] == indent[n]) {
      n++;
    }
    common = common->left(n);
  }
  return common.value_or(QString());
}

// A line for closestLines: its text with whitespace evened out, and its pairs of characters.
struct Shape {
  QString text;
  QSet<quint32> pairs;
};

Shape shapeOf(const QString& line) {
  Shape shape{line.simplified(), {}};
  for (int i = 0; i + 1 < shape.text.size(); i++) {
    shape.pairs.insert((quint32(shape.text[i].unicode()) << 16) | shape.text[i + 1].unicode());
  }
  return shape;
}

// From 0 (nothing alike) to 1 (the same, whitespace aside): the Dice coefficient of their character pairs.
double likeness(const Shape& a, const Shape& b) {
  if (a.text == b.text) {
    return 1;
  }
  if (a.pairs.isEmpty() || b.pairs.isEmpty()) {
    return 0;
  }
  const QSet<quint32>& small = a.pairs.size() <= b.pairs.size() ? a.pairs : b.pairs;
  const QSet<quint32>& large = a.pairs.size() <= b.pairs.size() ? b.pairs : a.pairs;
  int shared = 0;
  for (const quint32 pair : small) {
    shared += large.contains(pair) ? 1 : 0;
  }
  return 2.0 * shared / double(a.pairs.size() + b.pairs.size());
}

} // namespace

QList<LooseMatch> looseMatches(const QString& text, const QString& oldString) {
  const QStringList want = linesOf(oldString);
  if (std::all_of(want.begin(), want.end(), blank)) {
    return {};
  }
  const QStringList lines = text.split('\n');
  QList<qsizetype> offsets;
  qsizetype at = 0;
  for (const QString& line : lines) {
    offsets << at;
    at += line.size() + 1;
  }
  const int n = int(want.size());
  for (const bool indentation : {false, true}) {
    QList<LooseMatch> found;
    for (int i = 0; i + n <= lines.size(); i++) {
      bool same = true;
      for (int k = 0; k < n && same; k++) {
        same = indentation ? lines[i + k].trimmed() == want[k].trimmed() : rstrip(lines[i + k]) == rstrip(want[k]);
      }
      if (!same) {
        continue;
      }
      const int last = i + n - 1;
      qsizetype end = offsets[last] + lines[last].size();
      // old_string ends with a line break: so does what it replaces, where the file has one.
      if (oldString.endsWith('\n') && last + 1 < lines.size()) {
        end++;
      }
      found << LooseMatch{offsets[i], end - offsets[i], i + 1, last + 1, indentation};
    }
    if (!found.isEmpty()) {
      return found;
    }
  }
  return {};
}

QString reindent(const QString& newString, const QString& oldString, const QString& matched) {
  const QString from = commonIndent(linesOf(oldString));
  const QString to = commonIndent(matched.split('\n'));
  if (from == to) {
    return newString;
  }
  // The model indented with spaces where the file has tabs: this many spaces make a tab.
  int spacesPerTab = 0;
  if (!to.isEmpty() && to.count('\t') == to.size() && !from.isEmpty() && from.count(' ') == from.size() && from.size() % to.size() == 0) {
    spacesPerTab = int(from.size() / to.size());
  }
  QStringList out;
  for (const QString& line : newString.split('\n')) {
    if (blank(line)) {
      out << line;
      continue;
    }
    int shared = 0;
    while (shared < from.size() && shared < line.size() && line[shared] == from[shared]) {
      shared++;
    }
    QString rest = line.mid(shared);
    if (spacesPerTab > 0) {
      const QString lead = indentOf(rest);
      if (lead.count(' ') == lead.size()) {
        rest = QString(lead.size() / spacesPerTab, '\t') + QString(lead.size() % spacesPerTab, ' ') + rest.mid(lead.size());
      }
    }
    out << to + rest;
  }
  return out.join('\n');
}

std::optional<QPair<int, int>> closestLines(const QString& text, const QString& oldString) {
  const QStringList want = linesOf(oldString);
  const QStringList lines = text.split('\n');
  const int n = int(want.size());
  const int windows = int(lines.size()) - n + 1;
  if (n == 0 || windows < 1 || qint64(windows) * n > MAX_COMPARISONS || std::all_of(want.begin(), want.end(), blank)) {
    return std::nullopt;
  }
  QList<Shape> wanted;
  for (const QString& line : want) {
    wanted << shapeOf(line);
  }
  QList<Shape> shapes;
  for (const QString& line : lines) {
    shapes << shapeOf(line);
  }
  double best = 0;
  int bestStart = -1;
  for (int i = 0; i < windows; i++) {
    double sum = 0;
    for (int k = 0; k < n; k++) {
      sum += likeness(shapes[i + k], wanted[k]);
    }
    if (sum / n > best) {
      best = sum / n;
      bestStart = i;
    }
  }
  if (bestStart < 0 || best < CLOSE_ENOUGH) {
    return std::nullopt;
  }
  return QPair<int, int>(bestStart + 1, bestStart + n);
}

} // namespace Smith
