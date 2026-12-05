#pragma once

// Smith's own git work, run on the user's machine as the user: /review,
// /commit, the commit tool and task worktrees. The model's git commands run
// in the sandbox instead, where .git is read-only.

#include <QChar>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

namespace Smith {

struct GitResult {
  int code = -1;
  QString out;
  QString err;

  bool ok() const { return code == 0; }
};

// Runs git in `dir`. Throws SmithError only when git can't be run.
GitResult git(const QString& dir, const QStringList& args, const QMap<QString, QString>& extraEnv = {});
// git's own message for a failure, without its hint lines.
QString gitError(const GitResult& result);
// git's output; throws SmithError with its message when it fails.
QString gitOut(const QString& dir, const QStringList& args, const QMap<QString, QString>& extraEnv = {});
QString shortSha(const QString& dir, const QString& rev = "HEAD");

// The top of the repository `dir` is in, spelled from `dir` (its own path with
// "/.." added), so paths built from either match. Throws SmithError outside one.
QString gitTop(const QString& dir);

struct FileChange {
  QString path;
  // 'A', 'M' or 'D'.
  QChar status;
  int added = 0;
  int removed = 0;
  bool binary = false;
};

struct WorktreeChanges {
  // Uncommitted changes, new files included (ignored files aren't).
  QList<FileChange> files;
  int added = 0;
  int removed = 0;
  // The same as a unified diff, cut at a size fit for showing.
  QString diff;
  // Commits on the branch that the main checkout's branch doesn't have yet.
  QStringList pendingCommits;

  bool isEmpty() const { return files.isEmpty() && pendingCommits.isEmpty(); }
};

// What differs between the commit `base` and the files in the checkout `dir`,
// new files included, without touching its index. With `paths` (relative to
// the repository's top), only those; a path git doesn't know of anywhere is an
// error. Paths in the result are relative to the top. Throws SmithError.
WorktreeChanges changesSince(const QString& dir, const QString& base, const QStringList& paths = {});
// Commits everything uncommitted in the checkout `dir`; returns the new commit's short id. Throws SmithError.
QString commitAll(const QString& dir, const QString& message);
// Commits `files` (relative to the repository's top) as they are in the
// checkout, and nothing else: other changes stay as they were, staged or not.
// Hooks don't run (a hook in the project's files may be the agent's work).
// Each file must have changes. Returns the new commit's short id. Throws SmithError.
QString commitFiles(const QString& dir, const QString& message, const QStringList& files);
// The subjects of the last `count` commits (no merges); empty without any.
QStringList recentSubjects(const QString& dir, int count);

// The id git would store `content` under as `path` (relative to the top), its filters applied.
QString blobId(const QString& dir, const QString& path, const QByteArray& content);
// The id of `path` (relative to the top) in HEAD; empty when HEAD doesn't have it.
QString headBlobId(const QString& dir, const QString& path);

} // namespace Smith
