#include "core/tools/Tools.h"

#include "core/Errors.h"
#include "core/Git.h"
#include "core/Paths.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QSet>

#include <algorithm>

namespace Smith {

namespace {

// More than this many files: the summary names the first few.
constexpr int SUMMARY_FILES = 3;

struct Planned {
  QString message;
  QString top;
  // Each file twice: absolute (as the file tools record it), and relative to the repository's top (as git names it).
  QStringList absolute;
  QStringList relative;
};

Planned plan(const QJsonObject& input, const QString& cwd) {
  Planned planned;
  planned.message = input.value("message").toString().trimmed();
  if (planned.message.isEmpty()) {
    throw SmithError("The commit needs a message.");
  }
  planned.top = gitTop(cwd);
  for (const QJsonValue& value : input.value("files").toArray()) {
    const QString name = value.toString();
    // Such a name could add lines of its own to the approval prompt.
    if (std::any_of(name.begin(), name.end(), [](QChar c) { return c.category() == QChar::Other_Control; })) {
      throw SmithError(QString("\"%1\" has a line break or another control character in its name: rename it first.").arg(name.simplified()));
    }
    const QString file = resolveInRoot(cwd, name);
    if (QFileInfo(file).isDir()) {
      throw SmithError(QString("%1 is a folder: name the files in it.").arg(name));
    }
    if (!planned.absolute.contains(file)) {
      planned.absolute << file;
      planned.relative << QDir(planned.top).relativeFilePath(file);
    }
  }
  if (planned.absolute.isEmpty()) {
    throw SmithError("Name the files to commit.");
  }
  return planned;
}

QString counts(const FileChange& file) {
  return file.binary ? QString("binary") : QString("+%1 −%2").arg(file.added).arg(file.removed);
}

} // namespace

ToolDef commitTool(CommitHooks hooks) {
  ToolDef tool;
  tool.name = COMMIT_TOOL;
  // It changes no files.
  tool.tracked = true;
  tool.description =
      "Commit files to git: exactly the files you list, as they are now. Everything else stays uncommitted, the user's own changes "
      "included, so list the files you changed for this piece of work (new and deleted ones too) and no others. Commit when the user asks you "
      "to, or when a piece of work they asked for is finished and checked; never halfway through. Write the message in the style of the "
      "repository's recent commits (git log --oneline shows them). The user sees the files and approves the commit.";
  tool.schema = Schema::object(
      {
          {"message", Schema::string("The commit message", 1)},
          {"files", Schema::array(Schema::string({}, 1), "The files to commit, relative to the working directory")},
      },
      {"message", "files"});
  tool.summarize = [](const QJsonObject& input) {
    QStringList files;
    for (const QJsonValue& value : input.value("files").toArray()) {
      files << value.toString();
    }
    const QString named = files.size() > SUMMARY_FILES + 1
                              ? QString("%1 and %2 more").arg(files.mid(0, SUMMARY_FILES).join(", ")).arg(files.size() - SUMMARY_FILES)
                              : files.join(", ");
    return QString("\"%1\": %2").arg(input.value("message").toString().trimmed(), named);
  };
  tool.check = [hooks](const QJsonObject& input, const ToolContext& ctx) {
    const Planned planned = plan(input, ctx.cwd);
    const WorktreeChanges changes = changesSince(planned.top, "HEAD", planned.relative);
    QMap<QString, FileChange> byPath;
    for (const FileChange& file : changes.files) {
      byPath.insert(file.path, file);
    }
    QStringList unchanged;
    QStringList lines;
    QStringList warnings;
    for (int i = 0; i < planned.relative.size(); i++) {
      const QString& rel = planned.relative[i];
      if (!byPath.contains(rel)) {
        unchanged << rel;
        continue;
      }
      lines << QString("  %1 %2 %3").arg(byPath[rel].status).arg(rel, counts(byPath[rel]));
      const std::optional<Original> original = hooks.original ? hooks.original(planned.absolute[i]) : std::nullopt;
      if (!original) {
        warnings << QString("%1: the agent's file tools haven't changed it in this session; a shell command did, or someone else.").arg(rel);
        continue;
      }
      const QString before = original->content ? blobId(planned.top, rel, *original->content) : QString();
      if (before != headBlobId(planned.top, rel)) {
        warnings << QString("%1 already had uncommitted changes when the agent first changed it: they'd be committed too.").arg(rel);
      }
    }
    if (!unchanged.isEmpty()) {
      throw SmithError(QString("Nothing to commit in %1: no changes since the last commit.").arg(unchanged.join(", ")));
    }
    const QString note = QString("Commits these files as they are now, and nothing else (%1, +%2 −%3):\n%4")
                             .arg(plural(int(changes.files.size()), "file"))
                             .arg(changes.added)
                             .arg(changes.removed)
                             .arg(lines.join('\n'));
    return ToolCheck{note, warnings.join('\n')};
  };
  tool.run = [hooks](const QJsonObject& input, const ToolContext& ctx) {
    const Planned planned = plan(input, ctx.cwd);
    const QString commit = commitFiles(planned.top, planned.message, planned.relative);
    if (hooks.committed) {
      hooks.committed(planned.absolute);
    }
    const GitResult branch = git(planned.top, {"symbolic-ref", "--short", "-q", "HEAD"});
    return ToolResult{QString("Committed %1%2: %3 (%4).")
                          .arg(commit, branch.ok() ? " on " + branch.out.trimmed() : QString(), planned.message,
                               plural(int(planned.relative.size()), "file"))};
  };
  return tool;
}

} // namespace Smith
