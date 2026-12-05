#include "core/tools/Tools.h"
#include "compat/Utf8.h"

#include "core/EditMatch.h"
#include "core/Errors.h"
#include "core/Images.h"
#include "core/Json.h"
#include "core/Paths.h"
#include "core/Sandbox.h"

#include <QFileInfo>
#include <QMutex>

namespace Smith {

namespace {

constexpr int MAX_OUTPUT_CHARS = 20000;
constexpr int DEFAULT_LINE_LIMIT = 500;
constexpr int MAX_LINE_CHARS = 1000;
constexpr int MAX_EDITS = 50;
// Of the lines closest to an old_string that wasn't found, how many the error shows.
constexpr int MAX_CLOSEST_LINES = 30;

// Reads and writes happen inside the sandbox when it's active, so the file
// tools can reach exactly what shell commands can. The path checks come
// first, for clear errors; the sandbox enforces them.
QByteArray readThrough(const QString& file, const ToolContext& ctx) {
  return ctx.sandboxOrNone()->readBytes(file, ctx.cwd);
}

std::optional<QByteArray> readIfExists(const QString& file, const ToolContext& ctx) {
  try {
    return readThrough(file, ctx);
  } catch (const SmithError& error) {
    if (error.code() == "ENOENT") {
      return std::nullopt;
    }
    throw;
  }
}

// How a file's bytes are read as text, so a change can be written back the
// same way and leave the rest of the file byte for byte as it was.
enum class Encoding {
  Utf8,
  // UTF-8 with a byte order mark, which decoding drops.
  MarkedUtf8,
  // Anything else: one character per byte, so every byte survives. Right for
  // Latin-1; for other encodings the text looks odd but nothing is lost.
  Bytes,
};

const QByteArray MARK("\xEF\xBB\xBF");

struct FileText {
  QString text;
  Encoding encoding = Encoding::Utf8;
};

FileText decode(const QByteArray& bytes) {
  const QString text = utf8(bytes);
  const QByteArray again = text.toUtf8();
  if (again == bytes) {
    return FileText{text, Encoding::Utf8};
  }
  if (bytes.startsWith(MARK) && MARK + again == bytes) {
    return FileText{text, Encoding::MarkedUtf8};
  }
  return FileText{QString::fromLatin1(bytes.constData(), bytes.size()), Encoding::Bytes};
}

// The first character that has no byte of its own, if any.
std::optional<QChar> beyondBytes(const QString& text) {
  for (const QChar ch : text) {
    if (ch.unicode() > 0xFF) {
      return ch;
    }
  }
  return std::nullopt;
}

QByteArray encode(const QString& text, Encoding encoding) {
  switch (encoding) {
  case Encoding::Utf8:
    return text.toUtf8();
  case Encoding::MarkedUtf8:
    return MARK + text.toUtf8();
  case Encoding::Bytes:
    return text.toLatin1();
  }
  return text.toUtf8();
}

// Whether every line ends with \r\n (Windows style). Such a file is read
// and edited as plain \n lines, and written back with \r\n.
bool crlfLines(const QString& text) {
  const qsizetype breaks = text.count('\n');
  return breaks > 0 && text.count("\r\n") == breaks;
}

QString plainLines(const QString& text) {
  return crlfLines(text) ? QString(text).replace("\r\n", "\n") : text;
}

const QString CRLF_NOTE = "[Its lines end with \\r\\n. edit_file and write_file keep that: write plain line breaks.]";

// Changes to files are made one at a time, from reading the file to writing
// it back. Sub-agents can edit the same file at once, and a write that started
// from the file as it was would drop the other's change.
QMutex& fileChanges() {
  static QMutex mutex;
  return mutex;
}

const QString NOT_UTF8 = "[This file isn't UTF-8: each byte is shown as one Latin-1 character. edit_file keeps its bytes that way.]";

struct WritePlan {
  QString file;
  QByteArray content;
  bool created = false;
  Diff diff;
  // Plain line breaks were written as the \r\n the file had.
  bool crlf = false;
};

// Works out a write without doing it, so the approval prompt can show the diff.
WritePlan planWrite(const QJsonObject& input, const ToolContext& ctx) {
  const QString file = resolveForWrite(ctx.cwd, input.value("path").toString(), ctx.sandbox);
  assertWritable(ctx.cwd, file);
  const std::optional<QByteArray> before = readIfExists(file, ctx);
  const QString content = input.value("content").toString();
  const FileText old = before ? decode(*before) : FileText{};
  const bool crlf = crlfLines(old.text) && !content.contains("\r\n");
  const QString written = crlf ? QString(content).replace("\n", "\r\n") : content;
  // A file keeps the encoding it has, where the new text can be written in it.
  const Encoding encoding = old.encoding == Encoding::Bytes && beyondBytes(written) ? Encoding::Utf8 : old.encoding;
  return WritePlan{file, encode(written, encoding), !before.has_value(), diffLines(plainLines(old.text), plainLines(written)), crlf};
}

struct Replacement {
  QString oldString;
  QString newString;
  bool all = false;
};

// The replacements a call asks for: its own, then those in `edits`.
QList<Replacement> replacements(const QJsonObject& input) {
  QList<Replacement> list{{input.value("old_string").toString(), input.value("new_string").toString(), input.value("replace_all").toBool(false)}};
  for (const QJsonValue& value : input.value("edits").toArray()) {
    const QJsonObject edit = value.toObject();
    list.append({edit.value("old_string").toString(), edit.value("new_string").toString(), edit.value("replace_all").toBool(false)});
  }
  return list;
}

struct EditPlan {
  QString file;
  QByteArray content;
  int replaced = 0;
  Diff diff;
  // For the model: edits that matched only with whitespace ignored.
  QStringList notes;
};

QString lineRange(int first, int last) {
  return first == last ? QString("line %1").arg(first) : QString("lines %1-%2").arg(first).arg(last);
}

// old_string isn't in `text`: says so, with the lines that come closest, so the model can copy them without reading the file again.
SmithError notFound(const QString& start, const QString& text, const QString& oldString) {
  const std::optional<QPair<int, int>> close = closestLines(text, oldString);
  if (!close) {
    return SmithError(start + " Read the file and copy the text exactly.");
  }
  const QStringList lines = text.split('\n');
  QStringList shown;
  for (int line = close->first; line <= std::min(close->second, close->first + MAX_CLOSEST_LINES - 1); line++) {
    shown << QString("%1\t%2").arg(line).arg(lines[line - 1]);
  }
  if (close->second - close->first + 1 > MAX_CLOSEST_LINES) {
    shown << "…";
  }
  return SmithError(QString("%1 The closest is %2:\n%3\nCopy old_string from there exactly (without the line numbers), or read the file again.")
                        .arg(start, lineRange(close->first, close->second), shown.join('\n')));
}

// Works out an edit without doing it: every replacement applies, in order, or
// none does. Throws with a message for the model if one can't.
EditPlan planEdit(const QJsonObject& input, const ToolContext& ctx) {
  const QString path = input.value("path").toString();
  const QList<Replacement> edits = replacements(input);
  const QString file = resolveForWrite(ctx.cwd, path, ctx.sandbox);
  assertWritable(ctx.cwd, file);
  const QByteArray bytes = readThrough(file, ctx);
  if (bytes.contains('\0')) {
    throw SmithError(QString("%1 looks like a binary file; edit_file only changes text.").arg(path));
  }
  const FileText read = decode(bytes);
  const bool crlf = crlfLines(read.text);
  const QString original = plainLines(read.text);
  QString updated = original;
  QStringList notes;
  int replaced = 0;
  for (int i = 0; i < edits.size(); i++) {
    Replacement edit = edits[i];
    if (crlf) {
      edit.oldString.replace("\r\n", "\n");
      edit.newString.replace("\r\n", "\n");
    }
    // Which one, when there are several.
    const QString which = edits.size() > 1 ? QString("Edit %1 of %2: ").arg(i + 1).arg(edits.size()) : QString();
    const QString after = edits.size() > 1 && i > 0 ? QString(" (after the edits before it)") : QString();
    if (edit.oldString == edit.newString) {
      throw SmithError(which + "old_string and new_string are identical; nothing to change.");
    }
    auto checkBytes = [&](const QString& newString) {
      if (read.encoding != Encoding::Bytes) {
        return;
      }
      if (const std::optional<QChar> stray = beyondBytes(newString)) {
        throw SmithError(which + QString("%1 isn't UTF-8, so its bytes are kept one character each, and new_string has a character that can't be "
                                         "written that way: '%2'. Use only characters the file already has, or change it with a command.")
                                     .arg(path, QString(*stray)));
      }
    };
    const int count = int(updated.count(edit.oldString));
    if (count == 0 && edit.all) {
      throw notFound(which + QString("old_string was not found in %1%2.").arg(path, after), updated, edit.oldString);
    }
    if (count == 0) {
      // Models often get whitespace slightly wrong: one place that matches with it ignored will do.
      const QList<LooseMatch> loose = looseMatches(updated, edit.oldString);
      if (loose.isEmpty()) {
        throw notFound(which + QString("old_string was not found in %1%2, not even with whitespace ignored.").arg(path, after), updated,
                       edit.oldString);
      }
      if (loose.size() > 1) {
        QStringList places;
        for (const LooseMatch& match : loose.mid(0, 5)) {
          places << lineRange(match.firstLine, match.lastLine);
        }
        throw SmithError(which + QString("old_string isn't in %1%2 exactly, and with whitespace ignored it matches %3 places (%4%5). Include "
                                         "more of the lines around it, copied exactly.")
                                     .arg(path, after)
                                     .arg(loose.size())
                                     .arg(places.join(", "), loose.size() > 5 ? ", …" : ""));
      }
      const LooseMatch& match = loose.first();
      const QString matched = updated.mid(match.start, match.length);
      const QString replacement = match.indentation ? reindent(edit.newString, edit.oldString, matched) : edit.newString;
      checkBytes(replacement);
      updated = updated.left(match.start) + replacement + updated.mid(match.start + match.length);
      notes << which + QString("old_string matched %1 only with %2.")
                           .arg(lineRange(match.firstLine, match.lastLine),
                                match.indentation ? "indentation ignored, so new_string was indented to fit" : "whitespace at line ends ignored");
      replaced++;
      continue;
    }
    if (count > 1 && !edit.all) {
      throw SmithError(which + QString("old_string occurs %1 times in %2%3. Include more surrounding text to make it unique, or set replace_all.")
                                   .arg(QString::number(count), path, after));
    }
    checkBytes(edit.newString);
    if (edit.all) {
      updated.replace(edit.oldString, edit.newString);
    } else {
      const qsizetype at = updated.indexOf(edit.oldString);
      updated = updated.left(at) + edit.newString + updated.mid(at + edit.oldString.size());
    }
    replaced += edit.all ? count : 1;
  }
  const QString written = crlf ? QString(updated).replace("\n", "\r\n") : updated;
  return EditPlan{file, encode(written, read.encoding), replaced, diffLines(original, updated), notes};
}

// An image read_file opened: shown to the model, where it can see images.
ToolResult imageResult(const QString& path, const QByteArray& bytes, const QString& type, const ToolContext& ctx) {
  const QString kind = QString("%1 image, %2").arg(type.mid(6).toUpper(), sizeText(bytes.size()));
  if (!ctx.showImages) {
    return ToolResult{QString("%1 is an image (%2), and this model can't see images: the server refused them earlier. Check it another way, "
                              "such as comparing it with a command.")
                          .arg(path, kind)};
  }
  if (bytes.size() > MAX_IMAGE_BYTES) {
    return ToolResult::error(QString("%1 is an image (%2); images over %3 can't be shown. Make a smaller copy, scaled down or cut to the part "
                                     "that matters, and read that.")
                                 .arg(path, kind, sizeText(MAX_IMAGE_BYTES)));
  }
  ToolResult result{QString("%1 is an image (%2). It's shown to you in the message after the tool results.").arg(path, kind)};
  result.images.append(Image{QFileInfo(path).fileName(), type, bytes, path});
  return result;
}

} // namespace

ToolDef readFileTool() {
  ToolDef tool;
  tool.name = "read_file";
  tool.description = QString("Read a text file. Returns lines prefixed with their 1-based line numbers. Reads up to %1 lines by default; use offset "
                             "and limit for larger files. Files outside the working directory can be read too (the user is asked first). Images (PNG, JPEG, GIF, WebP) are "
                             "shown to you as pictures, if the model can see them: look at them rather than measuring them with a script, "
                             "unless you need exact numbers.")
                         .arg(DEFAULT_LINE_LIMIT);
  tool.schema = Schema::object(
      {
          {"path", Schema::string("File path, relative to the working directory, absolute, or starting with ~/")},
          {"offset", Schema::integer("First line to read (1-based)", 1)},
          {"limit", Schema::integer("Maximum number of lines to read", 1)},
      },
      {"path"});
  tool.readOnly = true;
  tool.summarize = [](const QJsonObject& input) {
    const QString path = input.value("path").toString();
    if (!input.contains("offset") && !input.contains("limit")) {
      return path;
    }
    const int offset = input.value("offset").toInt(1);
    const int limit = input.value("limit").toInt(DEFAULT_LINE_LIMIT);
    return QString("%1 (lines %2-%3)").arg(path, QString::number(offset), QString::number(offset + limit - 1));
  };
  tool.approvalReason = [](const QJsonObject& input, const ToolContext& ctx) -> std::optional<QString> {
    if (resolveForRead(ctx.cwd, input.value("path").toString(), ctx.sandbox).outside) {
      return OUTSIDE;
    }
    return std::nullopt;
  };
  tool.run = [](const QJsonObject& input, const ToolContext& ctx) {
    const QString path = input.value("path").toString();
    const int offset = input.value("offset").toInt(1);
    const int limit = input.value("limit").toInt(DEFAULT_LINE_LIMIT);
    const QString file = resolveForRead(ctx.cwd, path, ctx.sandbox).path;
    const QByteArray bytes = readThrough(file, ctx);
    if (const QString type = imageType(bytes); !type.isEmpty()) {
      return imageResult(path, bytes, type, ctx);
    }
    if (bytes.contains('\0')) {
      return ToolResult::error(QString("%1 looks like a binary file.").arg(path));
    }
    const FileText read = decode(bytes);
    const QString text = plainLines(read.text);
    QStringList lines = text.split('\n');
    if (!lines.isEmpty() && lines.last().isEmpty()) {
      lines.removeLast();
    }
    if (lines.isEmpty()) {
      return ToolResult{QString("%1 is empty.").arg(path)};
    }
    if (offset > lines.size()) {
      return ToolResult::error(QString("%1 has only %2 lines.").arg(path, QString::number(lines.size())));
    }
    const QStringList slice = lines.mid(offset - 1, limit);
    QStringList body;
    for (int i = 0; i < slice.size(); i++) {
      const QString& line = slice[i];
      const QString shown = line.size() > MAX_LINE_CHARS ? line.left(MAX_LINE_CHARS) + "… [line truncated]" : line;
      body << QString("%1\t%2").arg(offset + i).arg(shown);
    }
    const int end = offset + slice.size() - 1;
    QString footer = end < lines.size() ? QString("\n\n[Showing lines %1-%2 of %3]").arg(offset).arg(end).arg(lines.size()) : QString();
    if (read.encoding == Encoding::Bytes) {
      footer += "\n\n" + NOT_UTF8;
    }
    if (crlfLines(read.text)) {
      footer += "\n\n" + CRLF_NOTE;
    }
    return ToolResult{truncateText(body.join('\n'), MAX_OUTPUT_CHARS) + footer};
  };
  return tool;
}

ToolDef writeFileTool() {
  ToolDef tool;
  tool.name = "write_file";
  tool.description = "Create a file or overwrite it completely. Prefer edit_file for changes to existing files.";
  tool.schema = Schema::object(
      {
          {"path", Schema::string("File path, relative to the working directory. In the sandbox, /tmp works too, for scratch files")},
          {"content", Schema::string("The full file contents")},
      },
      {"path", "content"});
  tool.summarize = [](const QJsonObject& input) {
    return QString("%1 (%2 lines)").arg(input.value("path").toString()).arg(input.value("content").toString().count('\n') + 1);
  };
  tool.touches = [](const QJsonObject& input) { return QStringList{input.value("path").toString()}; };
  tool.preview = [](const QJsonObject& input, const ToolContext& ctx) { return planWrite(input, ctx).diff; };
  tool.run = [](const QJsonObject& input, const ToolContext& ctx) {
    QMutexLocker lock(&fileChanges());
    const WritePlan plan = planWrite(input, ctx);
    if (ctx.beforeWrite) {
      ctx.beforeWrite(plan.file);
    }
    ctx.sandboxOrNone()->writeBytes(plan.file, plan.content, ctx.cwd);
    if (ctx.afterWrite) {
      ctx.afterWrite(plan.file, plan.content);
    }
    const DiffStats stats = diffStats(plan.diff);
    const QString verb = plan.created ? "Created" : "Wrote";
    const QString endings = plan.crlf ? QString(", keeping its \\r\\n line endings") : QString();
    return ToolResult{QString("%1 %2 (+%3 -%4 lines%5).").arg(verb, input.value("path").toString(), QString::number(stats.added), QString::number(stats.removed), endings),
                      false, plan.diff};
  };
  return tool;
}

ToolDef editFileTool() {
  ToolDef tool;
  tool.name = "edit_file";
  tool.description = "Replace an exact string in a file. old_string must match the file exactly, including whitespace and indentation, and must "
                     "occur exactly once unless replace_all is true. Read the file first so the match is exact. For several changes to one file, "
                     "put the rest in edits: they apply in order, each to the result of the one before, and either all of them apply or none.";
  tool.schema = Schema::object(
      {
          {"path", Schema::string("File path, relative to the working directory. In the sandbox, /tmp works too, for scratch files")},
          {"old_string", Schema::string("Exact text to replace", 1)},
          {"new_string", Schema::string("Replacement text")},
          {"replace_all", Schema::boolean("Replace every occurrence instead of exactly one")},
          {"edits", Schema::array(Schema::object(
                                      {
                                          {"old_string", Schema::string("Exact text to replace", 1)},
                                          {"new_string", Schema::string("Replacement text")},
                                          {"replace_all", Schema::boolean("Replace every occurrence instead of exactly one")},
                                      },
                                      {"old_string", "new_string"}),
                                  "More replacements to make in the same file, after the first", MAX_EDITS - 1)},
      },
      {"path", "old_string", "new_string"});
  tool.summarize = [](const QJsonObject& input) {
    const QString path = input.value("path").toString();
    const int edits = input.value("edits").toArray().size() + 1;
    if (edits > 1) {
      return QString("%1 (%2 edits)").arg(path).arg(edits);
    }
    return input.value("replace_all").toBool(false) ? QString("%1 (all occurrences)").arg(path) : path;
  };
  tool.touches = [](const QJsonObject& input) { return QStringList{input.value("path").toString()}; };
  tool.preview = [](const QJsonObject& input, const ToolContext& ctx) { return planEdit(input, ctx).diff; };
  tool.run = [](const QJsonObject& input, const ToolContext& ctx) {
    QMutexLocker lock(&fileChanges());
    EditPlan plan;
    try {
      plan = planEdit(input, ctx);
    } catch (const SmithError& error) {
      return ToolResult::error(error.message());
    }
    if (ctx.beforeWrite) {
      ctx.beforeWrite(plan.file);
    }
    ctx.sandboxOrNone()->writeBytes(plan.file, plan.content, ctx.cwd);
    if (ctx.afterWrite) {
      ctx.afterWrite(plan.file, plan.content);
    }
    const DiffStats stats = diffStats(plan.diff);
    const QString times = plan.replaced == 1 ? QString("1 occurrence") : QString("%1 occurrences").arg(plan.replaced);
    const QString done = QString("Replaced %1 in %2 (+%3 -%4 lines).").arg(times, input.value("path").toString(), QString::number(stats.added), QString::number(stats.removed));
    return ToolResult{QStringList{done, plan.notes.join('\n')}.join('\n').trimmed(), false, plan.diff};
  };
  return tool;
}

namespace {

// More than this many paths: a summary names the first few.
constexpr int SUMMARY_PATHS = 3;

QString nameList(const QStringList& names) {
  return names.size() > SUMMARY_PATHS + 1 ? QString("%1 and %2 more").arg(names.mid(0, SUMMARY_PATHS).join(", ")).arg(names.size() - SUMMARY_PATHS)
                                          : names.join(", ");
}

// A file delete_file or move_file would take away, checked: inside the project
// (or the sandbox's /tmp), a file and not a folder or link, and there.
struct Existing {
  QString path;
  QString file;
  QByteArray content;
};

Existing existingFile(const QString& path, const ToolContext& ctx, const QString& folderAdvice) {
  const QString file = resolveForWrite(ctx.cwd, path, ctx.sandbox);
  assertWritable(ctx.cwd, file);
  if (QFileInfo(file).isSymLink()) {
    throw SmithError(QString("%1 is a symbolic link: change it with a command (rm, mv).").arg(path));
  }
  try {
    return Existing{path, file, readThrough(file, ctx)};
  } catch (const SmithError& error) {
    if (error.code() == "ENOENT") {
      throw SmithError(QString("%1 doesn't exist.").arg(path), "ENOENT");
    }
    if (error.code() == "EISDIR") {
      throw SmithError(QString("%1 is a folder: %2").arg(path, folderAdvice), "EISDIR");
    }
    throw;
  }
}

QList<Existing> planDelete(const QJsonObject& input, const ToolContext& ctx) {
  QList<Existing> files;
  QStringList seen;
  for (const QJsonValue& value : input.value("paths").toArray()) {
    const Existing file = existingFile(value.toString(), ctx,
                                       "delete_file deletes files. Delete the files in it (glob lists them), or the folder with rm -r in bash, "
                                       "which /undo can't put back.");
    if (!seen.contains(file.file)) {
      seen << file.file;
      files << file;
    }
  }
  if (files.isEmpty()) {
    throw SmithError("Name the files to delete.");
  }
  return files;
}

struct MovePlan {
  Existing from;
  QString to;
};

MovePlan planMove(const QJsonObject& input, const ToolContext& ctx) {
  const QString toPath = input.value("to").toString();
  const QString to = resolveForWrite(ctx.cwd, toPath, ctx.sandbox);
  assertWritable(ctx.cwd, to);
  const Existing from = existingFile(input.value("from").toString(), ctx,
                                     "move_file moves files. Move the files in it one by one, or the folder with mv in bash, which /undo "
                                     "can't put back.");
  if (from.file == to) {
    throw SmithError("from and to are the same file.");
  }
  if (QFileInfo::exists(to) || QFileInfo(to).isSymLink()) {
    throw SmithError(QString("%1 already exists: delete it first, or pick another name.").arg(toPath), "EEXIST");
  }
  return MovePlan{from, to};
}

} // namespace

ToolDef deleteFileTool() {
  ToolDef tool;
  tool.name = "delete_file";
  tool.description = "Delete files. Use this rather than rm: the user can undo it. Files only, not folders.";
  tool.schema = Schema::object({{"paths", Schema::array(Schema::string({}, 1), "The files to delete, relative to the working directory", 100)}}, {"paths"});
  tool.tracked = true;
  tool.summarize = [](const QJsonObject& input) {
    QStringList paths;
    for (const QJsonValue& value : input.value("paths").toArray()) {
      paths << value.toString();
    }
    return nameList(paths);
  };
  tool.touches = [](const QJsonObject& input) {
    QStringList paths;
    for (const QJsonValue& value : input.value("paths").toArray()) {
      paths << value.toString();
    }
    return paths;
  };
  tool.check = [](const QJsonObject& input, const ToolContext& ctx) {
    const QList<Existing> files = planDelete(input, ctx);
    QStringList lines{QString("Deletes %1; /undo can put %2 back:").arg(plural(int(files.size()), "file"), files.size() == 1 ? "it" : "them")};
    for (const Existing& file : files) {
      const bool binary = file.content.contains('\0');
      const QString size = binary || file.content.isEmpty()
                               ? sizeText(file.content.size())
                               : plural(int(file.content.count('\n') + (file.content.endsWith('\n') ? 0 : 1)), "line");
      lines << QString("  %1 (%2)").arg(file.path, size);
    }
    return ToolCheck{lines.join('\n'), {}};
  };
  tool.run = [](const QJsonObject& input, const ToolContext& ctx) {
    QMutexLocker lock(&fileChanges());
    const QList<Existing> files = planDelete(input, ctx);
    QStringList deleted;
    for (const Existing& file : files) {
      if (ctx.beforeWrite) {
        ctx.beforeWrite(file.file);
      }
      try {
        ctx.sandboxOrNone()->removeFile(file.file, ctx.cwd);
      } catch (const SmithError& error) {
        const QString done = deleted.isEmpty() ? QString() : QString("Deleted %1, then: ").arg(deleted.join(", "));
        return ToolResult::error(done + error.message());
      }
      if (ctx.afterRemove) {
        ctx.afterRemove(file.file);
      }
      deleted << file.path;
    }
    return ToolResult{QString("Deleted %1.").arg(deleted.join(", "))};
  };
  return tool;
}

ToolDef moveFileTool() {
  ToolDef tool;
  tool.name = "move_file";
  tool.description = "Move or rename a file, creating the folder it goes to. Use this rather than mv: the user can undo it. It never replaces "
                     "a file that's there already. Files only, not folders.";
  tool.schema = Schema::object(
      {
          {"from", Schema::string("The file, relative to the working directory", 1)},
          {"to", Schema::string("Its new path, relative to the working directory", 1)},
      },
      {"from", "to"});
  tool.tracked = true;
  tool.summarize = [](const QJsonObject& input) { return QString("%1 → %2").arg(input.value("from").toString(), input.value("to").toString()); };
  tool.touches = [](const QJsonObject& input) { return QStringList{input.value("from").toString(), input.value("to").toString()}; };
  tool.check = [](const QJsonObject& input, const ToolContext& ctx) {
    planMove(input, ctx);
    return ToolCheck{};
  };
  tool.run = [](const QJsonObject& input, const ToolContext& ctx) {
    QMutexLocker lock(&fileChanges());
    const MovePlan plan = planMove(input, ctx);
    if (ctx.beforeWrite) {
      ctx.beforeWrite(plan.from.file);
      ctx.beforeWrite(plan.to);
    }
    ctx.sandboxOrNone()->moveFile(plan.from.file, plan.to, ctx.cwd);
    if (ctx.afterRemove) {
      ctx.afterRemove(plan.from.file);
    }
    if (ctx.afterWrite) {
      ctx.afterWrite(plan.to, plan.from.content);
    }
    return ToolResult{QString("Moved %1 to %2.").arg(plan.from.path, input.value("to").toString())};
  };
  return tool;
}

} // namespace Smith
