#pragma once

#include <QString>
#include <QStringList>

namespace Smith {

// What Smith remembers for a project, at the user's request: a Markdown file
// in ~/.config/smith/memory whose lines starting with "- " are the entries.
// Every session in the project starts with them in its system prompt.
class Memory {
public:
  // Longest entry, and most of them together, in characters: they go with every request.
  static constexpr int MaxEntry = 500;
  static constexpr int MaxTotal = 8000;

  // For the project at `root`: a repository's main checkout, or a folder.
  explicit Memory(const QString& root);
  // With a file of its own, for tests.
  Memory(const QString& root, const QString& file);

  QString root() const { return m_root; }
  QString file() const { return m_file; }

  // Empty when there's no file yet.
  QStringList entries() const;
  // `text` as add() would save it. Throws SmithError when it's empty or too
  // long, or memory is full.
  QString prepare(const QString& text) const;
  // Adds an entry; false if it's there already. Throws as prepare() does.
  bool add(const QString& text);
  // Removes the entry at `index` (from 0) and returns it.
  QString remove(int index);
  // The entry that is `text`, or else the only one containing it. Throws SmithError when there's none, or several.
  int find(const QString& text) const;

  // The system prompt's section for the entries; empty when there are none.
  static QString promptSection(const QStringList& entries);

private:
  QStringList lines() const;
  void write(const QStringList& lines) const;

  QString m_root;
  QString m_file;
};

} // namespace Smith
