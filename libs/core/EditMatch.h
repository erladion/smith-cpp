#pragma once

#include <QList>
#include <QString>

#include <optional>

namespace Smith {

// For edit_file, when old_string isn't in the file exactly: where it matches
// with looser whitespace, and if nowhere, which lines come closest. Matching
// is by whole lines.

struct LooseMatch {
  // The characters of the text to replace.
  qsizetype start = 0;
  qsizetype length = 0;
  // 1-based, inclusive.
  int firstLine = 0;
  int lastLine = 0;
  // Matched only when indentation was ignored too, not just whitespace at line ends.
  bool indentation = false;
};

// Where `oldString` matches `text` line by line when whitespace at line ends
// is ignored; if nowhere, when indentation is ignored as well. Empty when
// it matches neither way, or is only blank lines.
QList<LooseMatch> looseMatches(const QString& text, const QString& oldString);

// `newString` for a match found ignoring indentation: moved by as much as the
// file's lines are indented differently from `oldString`, in the file's tabs
// where it uses them.
QString reindent(const QString& newString, const QString& oldString, const QString& matched);

// The lines of `text` (1-based, inclusive) most like `oldString`'s, if any are close enough to be worth showing.
std::optional<QPair<int, int>> closestLines(const QString& text, const QString& oldString);

} // namespace Smith
