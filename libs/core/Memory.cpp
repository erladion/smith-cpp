#include "core/Memory.h"
#include "compat/Utf8.h"

#include "core/Dirs.h"
#include "core/Errors.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace Smith {

namespace {

const QString ENTRY = QStringLiteral("- ");

// One line, without control characters, and without a "- " of its own.
QString clean(const QString& text) {
  QString out;
  for (const QChar c : text) {
    out += c.category() == QChar::Other_Control ? QChar(' ') : c;
  }
  out = out.simplified();
  while (out.startsWith(ENTRY)) {
    out = out.mid(ENTRY.size()).trimmed();
  }
  return out;
}

} // namespace

Memory::Memory(const QString& root) : m_root(root) {
  // Readable, and apart for two projects with the same folder name.
  const QString hash = QString::fromLatin1(QCryptographicHash::hash(root.toUtf8(), QCryptographicHash::Sha1).toHex().left(8));
  const QString name = QFileInfo(root).fileName().isEmpty() ? QString("root") : QFileInfo(root).fileName();
  m_file = QString("%1/memory/%2-%3.md").arg(configDir(), name, hash);
}

Memory::Memory(const QString& root, const QString& file) : m_root(root), m_file(file) {}

QStringList Memory::lines() const {
  QFile handle(m_file);
  if (!handle.open(QIODevice::ReadOnly)) {
    return {};
  }
  QStringList lines = utf8(handle.readAll()).split('\n');
  if (!lines.isEmpty() && lines.last().isEmpty()) {
    lines.removeLast();
  }
  return lines;
}

void Memory::write(const QStringList& lines) const {
  privateDir(configDir());
  privateDir(QFileInfo(m_file).path());
  QSaveFile handle(m_file);
  if (!handle.open(QIODevice::WriteOnly)) {
    throw SmithError(QString("Couldn't write %1: %2").arg(tildify(m_file), handle.errorString()));
  }
  handle.write((lines.join('\n') + '\n').toUtf8());
  if (!handle.commit()) {
    throw SmithError(QString("Couldn't write %1: %2").arg(tildify(m_file), handle.errorString()));
  }
  privateFile(m_file);
}

QStringList Memory::entries() const {
  QStringList entries;
  for (const QString& line : lines()) {
    if (line.startsWith(ENTRY)) {
      const QString entry = clean(line);
      if (!entry.isEmpty()) {
        entries << entry;
      }
    }
  }
  return entries;
}

QString Memory::prepare(const QString& text) const {
  const QString entry = clean(text);
  if (entry.isEmpty()) {
    throw SmithError("Say what to remember.");
  }
  if (entry.size() > MaxEntry) {
    throw SmithError(QString("That's %1 characters; an entry can have at most %2. Shorten it to what matters later.").arg(entry.size()).arg(MaxEntry));
  }
  const QStringList current = entries();
  if (!current.contains(entry) && current.join('\n').size() + entry.size() > MaxTotal) {
    throw SmithError(QString("Memory is full: it can hold %1 characters, as it goes with every request. Forget something first (/memory lists it).").arg(MaxTotal));
  }
  return entry;
}

bool Memory::add(const QString& text) {
  const QString entry = prepare(text);
  if (entries().contains(entry)) {
    return false;
  }
  QStringList lines = this->lines();
  if (lines.isEmpty()) {
    lines << QString("# Smith's memory for %1").arg(tildify(m_root)) << ""
          << "Every Smith session in that folder starts with the lines below that begin with \"- \"."
          << "Edit them here, or use /remember, /memory and /forget." << "";
  }
  lines << ENTRY + entry;
  write(lines);
  return true;
}

QString Memory::remove(int index) {
  QStringList lines = this->lines();
  int n = 0;
  for (int i = 0; i < lines.size(); i++) {
    if (!lines[i].startsWith(ENTRY) || clean(lines[i]).isEmpty()) {
      continue;
    }
    if (n++ == index) {
      const QString entry = clean(lines.takeAt(i));
      write(lines);
      return entry;
    }
  }
  throw SmithError(n == 0 ? QString("Nothing is remembered here.") : QString("There's no entry %1: memory has %2.").arg(index + 1).arg(n));
}

int Memory::find(const QString& text) const {
  const QString wanted = clean(text);
  const QStringList all = entries();
  if (wanted.isEmpty()) {
    throw SmithError("Say which entry to forget.");
  }
  if (const int exact = int(all.indexOf(wanted)); exact >= 0) {
    return exact;
  }
  QList<int> matches;
  for (int i = 0; i < all.size(); i++) {
    if (all[i].contains(wanted, Qt::CaseInsensitive)) {
      matches << i;
    }
  }
  if (matches.size() == 1) {
    return matches.first();
  }
  if (matches.isEmpty()) {
    throw SmithError(QString("No entry in memory contains \"%1\".").arg(wanted));
  }
  QStringList quoted;
  for (const int i : matches) {
    quoted << "\"" + all[i] + "\"";
  }
  throw SmithError(QString("Several entries contain \"%1\": %2. Give more of the one to forget.").arg(wanted, quoted.join(", ")));
}

QString Memory::promptSection(const QStringList& entries) {
  if (entries.isEmpty()) {
    return {};
  }
  QStringList lines;
  for (const QString& entry : entries) {
    lines << ENTRY + entry;
  }
  return "\n\n# Memory\n\n"
         "What the user asked to be remembered in earlier sessions in this project. Follow it as you would their instructions.\n\n" +
         lines.join('\n');
}

} // namespace Smith
