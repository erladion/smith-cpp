#include "core/Git.h"
#include "compat/Utf8.h"

#include "core/Errors.h"
#include "core/Process.h"
#include "core/Sandbox.h"

#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>

#include <optional>

namespace Smith {

namespace {

// Enough to review; the whole change is in the checkout either way.
constexpr int MAX_DIFF_CHARS = 200000;
// Hooks (pre-commit) can take a while.
constexpr int GIT_TIMEOUT_MS = 300000;

// File names as given: no globs or other pathspec magic.
const QMap<QString, QString> LITERAL{{"GIT_LITERAL_PATHSPECS", "1"}};

// GCC's false "may be used uninitialized" for std::optional (its bug 80635), here with the sanitizers on.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
GitResult runGit(const QString& dir, const QStringList& args, const QMap<QString, QString>& extraEnv, const std::optional<QByteArray>& input) {
  QProcessEnvironment env = hostEnv();
  // Set when Smith itself runs from a git hook; they'd point every command at that repository.
  for (const QString name : {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR", "GIT_PREFIX"}) {
    env.remove(name);
  }
  // Messages in English, to recognize them; never wait for a prompt.
  env.insert("LC_ALL", "C");
  env.insert("GIT_TERMINAL_PROMPT", "0");
  for (auto it = extraEnv.begin(); it != extraEnv.end(); ++it) {
    env.insert(it.key(), it.value());
  }
  RunOptions options;
  options.timeoutMs = GIT_TIMEOUT_MS;
  options.input = input;
  // No fsmonitor: nothing here needs it, and it is a command from the repository's config.
  const ProcessResult result = runProcess(SpawnSpec{"git", QStringList{"-C", dir, "-c", "core.fsmonitor=false"} + args, env, {}, {}}, options);
  if (!result.started) {
    throw SmithError(result.missing ? "git isn't installed." : "Could not run git: " + result.startError);
  }
  // -z output is NUL-separated: utf8() keeps the NULs.
  return GitResult{result.crashed ? -1 : result.exitCode, utf8(result.out), utf8(result.err)};
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

// Files named in git's -z output for --name-status and --numstat (no renames).
QList<FileChange> parseChanges(const QString& nameStatus, const QString& numstat) {
  QMap<QString, FileChange> byPath;
  QStringList order;
  const QStringList names = nameStatus.split(QChar(0), Qt::SkipEmptyParts);
  for (int i = 0; i + 1 < names.size(); i += 2) {
    FileChange change;
    change.status = names.at(i).at(0);
    change.path = names.at(i + 1);
    byPath.insert(change.path, change);
    order << change.path;
  }
  for (const QString& record : numstat.split(QChar(0), Qt::SkipEmptyParts)) {
    const QStringList parts = record.split('\t');
    if (parts.size() < 3 || !byPath.contains(parts.at(2))) {
      continue;
    }
    FileChange& change = byPath[parts.at(2)];
    change.binary = parts.at(0) == "-";
    change.added = parts.at(0).toInt();
    change.removed = parts.at(1).toInt();
  }
  QList<FileChange> files;
  for (const QString& path : order) {
    files.append(byPath.value(path));
  }
  return files;
}

} // namespace

GitResult git(const QString& dir, const QStringList& args, const QMap<QString, QString>& extraEnv) {
  return runGit(dir, args, extraEnv, std::nullopt);
}

QString gitError(const GitResult& result) {
  QStringList lines;
  for (const QString& line : (result.err + "\n" + result.out).split('\n')) {
    if (!line.trimmed().isEmpty() && !line.startsWith("hint:")) {
      lines << line.trimmed();
    }
  }
  return lines.isEmpty() ? QString("git failed (exit code %1).").arg(result.code) : lines.join('\n');
}

QString gitOut(const QString& dir, const QStringList& args, const QMap<QString, QString>& extraEnv) {
  const GitResult result = git(dir, args, extraEnv);
  if (!result.ok()) {
    throw SmithError(gitError(result));
  }
  return result.out;
}

QString shortSha(const QString& dir, const QString& rev) {
  return gitOut(dir, {"rev-parse", "--short", rev}).trimmed();
}

QString gitTop(const QString& dir) {
  const GitResult prefix = git(dir, {"rev-parse", "--show-prefix"});
  if (!prefix.ok()) {
    throw SmithError(QString("%1 isn't in a git repository.").arg(QDir::toNativeSeparators(dir)));
  }
  QString top = dir;
  for (int depth = prefix.out.trimmed().split('/', Qt::SkipEmptyParts).size(); depth > 0; depth--) {
    top += "/..";
  }
  return QDir::cleanPath(top);
}

WorktreeChanges changesSince(const QString& dir, const QString& base, const QStringList& paths) {
  // A throwaway index: the checkout's own stays as it is.
  QTemporaryDir temp;
  if (!temp.isValid()) {
    throw SmithError("Could not create a temporary folder for git.");
  }
  // Named paths are relative to the top, so git runs there.
  const QString at = paths.isEmpty() ? dir : gitTop(dir);
  QMap<QString, QString> env = LITERAL;
  env.insert("GIT_INDEX_FILE", temp.path() + "/index");
  // A repository without commits yet: everything is new.
  QString from = base;
  if (!git(at, {"rev-parse", "-q", "--verify", base + "^{commit}"}).ok()) {
    if (base != "HEAD") {
      throw SmithError(QString("No branch or commit named \"%1\".").arg(base));
    }
    from = gitOut(at, {"hash-object", "-t", "tree", "/dev/null"}).trimmed();
  }
  gitOut(at, {"read-tree", from}, env);
  gitOut(at, QStringList{"add", "-A", "--"} + paths, env);
  WorktreeChanges changes;
  changes.files = parseChanges(gitOut(at, {"diff", "--cached", "--no-renames", "--name-status", "-z", from}, env),
                               gitOut(at, {"diff", "--cached", "--no-renames", "--numstat", "-z", from}, env));
  for (const FileChange& file : changes.files) {
    changes.added += file.added;
    changes.removed += file.removed;
  }
  changes.diff = gitOut(at, {"diff", "--cached", "--no-renames", from}, env);
  if (changes.diff.size() > MAX_DIFF_CHARS) {
    changes.diff = changes.diff.left(MAX_DIFF_CHARS) + "\n… (cut here; the rest is in the checkout)\n";
  }
  return changes;
}

QString commitAll(const QString& dir, const QString& message) {
  if (message.trimmed().isEmpty()) {
    throw SmithError("The commit needs a message.");
  }
  if (gitOut(dir, {"status", "--porcelain"}).trimmed().isEmpty()) {
    throw SmithError("Nothing to commit.");
  }
  gitOut(dir, {"add", "-A"});
  gitOut(dir, {"commit", "-q", "-m", message.trimmed()});
  return shortSha(dir);
}

QString commitFiles(const QString& dir, const QString& message, const QStringList& files) {
  if (message.trimmed().isEmpty()) {
    throw SmithError("The commit needs a message.");
  }
  if (files.isEmpty()) {
    throw SmithError("Name the files to commit.");
  }
  const QString top = gitTop(dir);
  QStringList unchanged;
  for (const QString& file : files) {
    if (QFileInfo(top + "/" + file).isDir()) {
      throw SmithError(QString("%1 is a folder: name the files in it.").arg(file));
    }
  }
  const WorktreeChanges changes = changesSince(top, "HEAD", files);
  QSet<QString> changed;
  for (const FileChange& change : changes.files) {
    changed.insert(change.path);
  }
  for (const QString& file : files) {
    if (!changed.contains(QDir::cleanPath(file))) {
      unchanged << file;
    }
  }
  if (!unchanged.isEmpty()) {
    throw SmithError(QString("Nothing to commit in %1: no changes since the last commit.").arg(unchanged.join(", ")));
  }
  const QStringList noHooks{"-c", "core.hooksPath=/dev/null"};
  gitOut(top, noHooks + QStringList{"add", "-A", "--"} + files, LITERAL);
  gitOut(top, noHooks + QStringList{"commit", "-q", "--only", "-m", message.trimmed(), "--"} + files, LITERAL);
  return shortSha(top);
}

QStringList recentSubjects(const QString& dir, int count) {
  const GitResult log = git(dir, {"log", QString("-%1").arg(count), "--no-merges", "--format=%s"});
  return log.ok() ? log.out.split('\n', Qt::SkipEmptyParts) : QStringList();
}

QString blobId(const QString& dir, const QString& path, const QByteArray& content) {
  const GitResult result = runGit(gitTop(dir), {"hash-object", "--path=" + path, "--stdin"}, {}, content);
  if (!result.ok()) {
    throw SmithError(gitError(result));
  }
  return result.out.trimmed();
}

QString headBlobId(const QString& dir, const QString& path) {
  const GitResult result = git(gitTop(dir), {"rev-parse", "-q", "--verify", "HEAD:" + path});
  return result.ok() ? result.out.trimmed() : QString();
}

} // namespace Smith
