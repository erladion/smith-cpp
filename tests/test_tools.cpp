// Port of the original test/tools.test.ts, test/boundaries.test.ts and test/config.test.ts.

#include "FakeServer.h"
#include "TestUtil.h"

#include "core/Config.h"
#include "core/FileList.h"
#include "core/CustomTools.h"
#include "core/Jobs.h"
#include "core/Prompt.h"
#include "core/Server.h"
#include "core/Toolchain.h"
#include "core/Undo.h"
#include "core/tools/Tools.h"

#include <QDirIterator>
#include <QElapsedTimer>
#include <QThread>

#include <atomic>

using namespace Smith;
using namespace TestUtil;

class TestTools : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void cleanupTestCase();

  // file tools
  void writeThenReadNumberedLines();
  void readFileRefusesBinary();
  void readFileShowsImages();
  void editFileRequiresUniqueMatch();
  void editFileForgivesWhitespace();
  void editFileKeepsWindowsLineEndings();
  void deleteAndMoveFilesCanBeUndone();
  void writesStayInsideEvenThroughSymlink();
  void writesReplaceWholeFiles();
  void readsOutsideAskForApproval();
  void credentialsAreOffLimits();

  // search tools
  void grepFindsMatches();
  void globListsAndSkipsNodeModules();
  void globPatternsCantLeave();
  void globSyntax();

  // fast tools
  void ripgrepRespectsGitignore();
  void fallsBackWithoutRipgrep();
  void listFilesSaysWhenItCantRun();
  void promptSuggestsOnlyInstalledTools();

  // write protection
  void refusesToWriteIntoGit();

  // bash
  void bashCapturesOutputAndExitCodes();
  void bashKillsTimeouts();

  // list_files
  void listFilesTree();
  void listFilesErrors();

  // background jobs (run in order: they share the job table)
  void jobsReturnAtOnceAndReadInPieces();
  void jobsUntilStopsWaiting();
  void jobsKillStopsChildren();
  void jobsClearRestartsNumbering();

  // boundaries
  void tuiIncludesOnlyItself();
  void librariesDontIncludeApps();
  void appsDontIncludeEachOther();
  void desktopTextIsPlain();
  void editFileKeepsOtherEncodings();
  void bashKeepsTheEndOfLongOutput();
  void editFileMakesSeveralEdits();
  void editsAtOnceKeepEachOther();
  void customToolsLoadFromFolders();

  // config file
  void configMissingFile();
  void configEndpointsAndApiKeyEnv();
  void configMaxSteps();
  void configRejectsInvalidFiles();
  void configWarnsAboutReadableKeys();
  void configModelSettings();

  // choosing a model
  void prefersRememberedThenConfiguredThenFirst();
  void configuredModelWhenListingFails();
  void configuredContextSizeWins();

private:
  ToolResult call(const ToolDef& tool, const QJsonObject& input) { return run(tool, input, m_ctx); }

  std::unique_ptr<TempDir> m_pDir;
  ToolContext m_ctx;
  std::shared_ptr<BackgroundJobs> m_pJobs;
  std::unique_ptr<FakeServer> m_pFake;
};

#ifndef Q_MOC_RUN

void TestTools::initTestCase() {
  m_pDir = std::make_unique<TempDir>(QDir::tempPath(), "agent-tools-");
  m_ctx = context(m_pDir->path());
  m_pJobs = std::make_shared<BackgroundJobs>();
  m_pFake = std::make_unique<FakeServer>();
}

void TestTools::cleanupTestCase() {
  m_pJobs->clear();
  m_pJobs.reset();
  m_pFake.reset();
  m_pDir.reset();
}

void TestTools::writeThenReadNumberedLines() {
  call(writeFileTool(), {{"path", "sub/a.txt"}, {"content", "one\ntwo\nthree\n"}});
  const ToolResult res = call(readFileTool(), {{"path", "sub/a.txt"}, {"offset", 2}, {"limit", 1}});
  QVERIFY(!res.isError);
  QVERIFY_MATCH(res.content, "^2\\ttwo");
  QVERIFY_MATCH(res.content, "Showing lines 2-2 of 3");
}

void TestTools::readFileRefusesBinary() {
  // A NUL early on, with text after it: Qt 5 would decode only up to the NUL and miss it.
  QFile file(m_pDir->file("app.bin"));
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write(QByteArray("\x7f" "ELF\x02\x01\x01\0\0\0 then more bytes", 26));
  file.close();
  const ToolResult res = call(readFileTool(), {{"path", "app.bin"}});
  QVERIFY(res.isError);
  QVERIFY_MATCH(res.content, "app\\.bin looks like a binary file");
}

void TestTools::readFileShowsImages() {
  const QByteArray png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR then more bytes", 30);
  QFile file(m_pDir->file("shots/after.png"));
  QVERIFY(QDir().mkpath(m_pDir->file("shots")));
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write(png);
  file.close();

  // The picture goes with the result, named as the model asked for it.
  const ToolResult res = call(readFileTool(), {{"path", "shots/after.png"}});
  QVERIFY(!res.isError);
  QVERIFY_MATCH(res.content, "^shots/after\\.png is an image \\(PNG image, 1 kB\\)\\. It's shown to you in the message after the tool results");
  QCOMPARE(res.images.size(), 1);
  QCOMPARE(res.images[0].type, QString("image/png"));
  QCOMPARE(res.images[0].data, png);
  QCOMPARE(res.images[0].path, QString("shots/after.png"));

  // Once the server has refused pictures: said, not sent.
  ToolContext ctx = context(m_pDir->path());
  ctx.showImages = false;
  const ToolResult refused = run(readFileTool(), {{"path", "shots/after.png"}}, ctx);
  QVERIFY(refused.images.isEmpty());
  QVERIFY_MATCH(refused.content, "this model can't see images");

  // Too big to send.
  QFile big(m_pDir->file("big.png"));
  QVERIFY(big.open(QIODevice::WriteOnly));
  big.write(png + QByteArray(6 * 1024 * 1024, 'x'));
  big.close();
  const ToolResult tooBig = call(readFileTool(), {{"path", "big.png"}});
  QVERIFY(tooBig.isError);
  QVERIFY(tooBig.images.isEmpty());
  QVERIFY_MATCH(tooBig.content, "images over 5\\.0 MB can't be shown");
}

void TestTools::editFileRequiresUniqueMatch() {
  call(writeFileTool(), {{"path", "b.txt"}, {"content", "x = 1\nx = 1\n"}});
  const ToolResult dup = call(editFileTool(), {{"path", "b.txt"}, {"old_string", "x = 1"}, {"new_string", "x = 2"}});
  QVERIFY(dup.isError);
  QVERIFY_MATCH(dup.content, "occurs 2 times");

  const ToolResult all = call(editFileTool(), {{"path", "b.txt"}, {"old_string", "x = 1"}, {"new_string", "x = $&2"}, {"replace_all", true}});
  QVERIFY(!all.isError);
  QCOMPARE(read(m_pDir->file("b.txt")), QString("x = $&2\nx = $&2\n"));
}

void TestTools::editFileForgivesWhitespace() {
  write(m_pDir->file("loose/a.cpp"), "int main() {\n\tif (x) {\n\t\tgo();  \n\t}\n}\n");
  // Whitespace at line ends that the model left out.
  ToolResult result = call(editFileTool(), {{"path", "loose/a.cpp"}, {"old_string", "\t\tgo();\n\t}"}, {"new_string", "\t\tgo(1);\n\t}"}});
  QVERIFY2(!result.isError, qPrintable(result.content));
  QCOMPARE(result.content, QString("Replaced 1 occurrence in loose/a.cpp (+1 -1 lines).\nold_string matched lines 3-4 only with whitespace at line ends ignored."));
  QCOMPARE(read(m_pDir->file("loose/a.cpp")), QString("int main() {\n\tif (x) {\n\t\tgo(1);\n\t}\n}\n"));
  // Spaces where the file has tabs: new_string comes out in tabs, at the file's depth.
  result = call(editFileTool(), {{"path", "loose/a.cpp"},
                                 {"old_string", "    if (x) {\n        go(1);\n    }\n"},
                                 {"new_string", "    if (x) {\n        go(2);\n        stop();\n    }\n"}});
  QVERIFY2(!result.isError, qPrintable(result.content));
  QVERIFY_MATCH(result.content, "\nold_string matched lines 2-4 only with indentation ignored, so new_string was indented to fit\\.$");
  QCOMPARE(read(m_pDir->file("loose/a.cpp")), QString("int main() {\n\tif (x) {\n\t\tgo(2);\n\t\tstop();\n\t}\n}\n"));
  // Less indented than the file: moved in, keeping its own steps.
  write(m_pDir->file("loose/b.py"), "def f():\n    if x:\n        return 1\n");
  result = call(editFileTool(), {{"path", "loose/b.py"}, {"old_string", "if x:\n    return 1"}, {"new_string", "if x:\n    return 2\nreturn 3"}});
  QVERIFY2(!result.isError, qPrintable(result.content));
  QCOMPARE(read(m_pDir->file("loose/b.py")), QString("def f():\n    if x:\n        return 2\n    return 3\n"));

  // Matching several places with whitespace ignored is no match.
  write(m_pDir->file("loose/c.yml"), "x:\n  a: 1\ny:\n  a: 1\n");
  result = call(editFileTool(), {{"path", "loose/c.yml"}, {"old_string", "\ta: 1"}, {"new_string", "\ta: 2"}});
  QVERIFY(result.isError);
  QCOMPARE(result.content, QString("old_string isn't in loose/c.yml exactly, and with whitespace ignored it matches 2 places (line 2, line 4). Include "
                                   "more of the lines around it, copied exactly."));
  // Not there at all: the closest lines, to copy from.
  write(m_pDir->file("loose/d.ts"), "import x from 'x';\n\nfunction login(user) {\n  check(user.password);\n  return token(user);\n}\n");
  result = call(editFileTool(), {{"path", "loose/d.ts"}, {"old_string", "  check(user.pasword);\n  return tokens(user);"}, {"new_string", "x"}});
  QVERIFY(result.isError);
  QCOMPARE(result.content, QString("old_string was not found in loose/d.ts, not even with whitespace ignored. The closest is lines 4-5:\n"
                                   "4\t  check(user.password);\n5\t  return token(user);\n"
                                   "Copy old_string from there exactly (without the line numbers), or read the file again."));
  result = call(editFileTool(), {{"path", "loose/d.ts"}, {"old_string", "nothing like it at all"}, {"new_string", "x"}});
  QCOMPARE(result.content, QString("old_string was not found in loose/d.ts, not even with whitespace ignored. Read the file and copy the text exactly."));
  result = call(editFileTool(), {{"path", "loose/d.ts"}, {"old_string", "  check(user.pasword);"}, {"new_string", "x"}, {"replace_all", true}});
  QVERIFY_MATCH(result.content, "^old_string was not found in loose/d\\.ts\\. The closest is line 4:");
}

void TestTools::editFileKeepsWindowsLineEndings() {
  auto bytes = [&](const QString& name) {
    QFile file(m_pDir->file(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  };
  auto put = [&](const QString& name, const QByteArray& content) {
    QFile file(m_pDir->file(name));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(content);
  };
  put("crlf.h", "one\r\ntwo\r\nthree\r\n");
  // Read as plain lines, with a word about the endings.
  QCOMPARE(call(readFileTool(), {{"path", "crlf.h"}}).content,
           QString("1\tone\n2\ttwo\n3\tthree\n\n[Its lines end with \\r\\n. edit_file and write_file keep that: write plain line breaks.]"));
  // An edit across lines finds them, and the endings stay.
  ToolResult result = call(editFileTool(), {{"path", "crlf.h"}, {"old_string", "one\ntwo\n"}, {"new_string", "1\n2\n2.5\n"}});
  QVERIFY2(!result.isError, qPrintable(result.content));
  QCOMPARE(bytes("crlf.h"), QByteArray("1\r\n2\r\n2.5\r\nthree\r\n"));
  QCOMPARE(diffStats(*result.diff).added, 3);
  for (const DiffLine& line : *result.diff) {
    QVERIFY(!line.text.contains('\r'));
  }
  // A rewrite keeps them too; the diff shows only what changed.
  result = call(writeFileTool(), {{"path", "crlf.h"}, {"content", "1\n2\n3\n"}});
  QCOMPARE(result.content, QString("Wrote crlf.h (+1 -2 lines, keeping its \\r\\n line endings)."));
  QCOMPARE(bytes("crlf.h"), QByteArray("1\r\n2\r\n3\r\n"));
  // Mixed endings: edited as they are.
  put("mixed.txt", "a\r\nb\nc\r\n");
  QVERIFY(!call(editFileTool(), {{"path", "mixed.txt"}, {"old_string", "b"}, {"new_string", "B"}}).isError);
  QCOMPARE(bytes("mixed.txt"), QByteArray("a\r\nB\nc\r\n"));
  call(writeFileTool(), {{"path", "fresh.txt"}, {"content", "a\nb\n"}});
  QCOMPARE(bytes("fresh.txt"), QByteArray("a\nb\n"));
}

void TestTools::deleteAndMoveFilesCanBeUndone() {
  auto checkpoint = std::make_shared<Checkpoint>();
  ToolContext ctx = m_ctx;
  ctx.beforeWrite = [checkpoint](const QString& file) { checkpoint->beforeWrite(file); };
  ctx.afterWrite = [checkpoint](const QString& file, const QByteArray& content) { checkpoint->afterWrite(file, content); };
  ctx.afterRemove = [checkpoint](const QString& file) { checkpoint->afterRemove(file); };
  write(m_pDir->file("gone/a.txt"), "one\ntwo\n");
  write(m_pDir->file("gone/b.sh"), "echo hi\n");
  chmod(m_pDir->file("gone/b.sh"), 0755);

  const ToolDef remove = deleteFileTool();
  const ToolDef move = moveFileTool();
  QVERIFY(remove.tracked && move.tracked);
  QCOMPARE(remove.check({{"paths", QJsonArray{"gone/a.txt", "./gone/a.txt"}}}, ctx).note, QString("Deletes 1 file; /undo can put it back:\n  gone/a.txt (2 lines)"));
  QCOMPARE(remove.summarize({{"paths", QJsonArray{"a", "b", "c", "d", "e"}}}), QString("a, b, c and 2 more"));
  QVERIFY_THROWS_MATCH(remove.check({{"paths", QJsonArray{"gone"}}}, ctx), "^gone is a folder: delete_file deletes files");
  QVERIFY_THROWS_MATCH(remove.check({{"paths", QJsonArray{"gone/none.txt"}}}, ctx), "^gone/none\\.txt doesn't exist\\.$");
  QVERIFY_THROWS_MATCH(remove.check({{"paths", QJsonArray{".git/config"}}}, ctx), "Refusing to modify \\.git");
  QVERIFY_THROWS_MATCH(move.check({{"from", "gone/a.txt"}, {"to", "gone/b.sh"}}, ctx), "^gone/b\\.sh already exists");
  QVERIFY_THROWS_MATCH(move.check({{"from", "gone/a.txt"}, {"to", "../away.txt"}}, ctx), "outside the working directory");
  QCOMPARE(move.summarize({{"from", "a"}, {"to", "b"}}), QString::fromUtf8("a \u2192 b"));
  QCOMPARE(move.touches({{"from", "a"}, {"to", "b"}}), QStringList({"a", "b"}));

  QCOMPARE(run(remove, {{"paths", QJsonArray{"gone/a.txt"}}}, ctx).content, QString("Deleted gone/a.txt."));
  QVERIFY(!QFileInfo::exists(m_pDir->file("gone/a.txt")));
  QCOMPARE(run(move, {{"from", "gone/b.sh"}, {"to", "moved/deep/run.sh"}}, ctx).content, QString("Moved gone/b.sh to moved/deep/run.sh."));
  QVERIFY(!QFileInfo::exists(m_pDir->file("gone/b.sh")));
  QCOMPARE(read(m_pDir->file("moved/deep/run.sh")), QString("echo hi\n"));
  QVERIFY2(QFileInfo(m_pDir->file("moved/deep/run.sh")).isExecutable(), "a move keeps the file as it is");

  const RestoreResult restored = restore(*checkpoint);
  QCOMPARE(restored.skipped, QStringList());
  QCOMPARE(read(m_pDir->file("gone/a.txt")), QString("one\ntwo\n"));
  QCOMPARE(read(m_pDir->file("gone/b.sh")), QString("echo hi\n"));
  QVERIFY(!QFileInfo::exists(m_pDir->file("moved/deep/run.sh")));
}

void TestTools::writesReplaceWholeFiles() {
  // Renamed into place: the mode stays, a link still leads to the file, and nothing is left beside it.
  write(m_pDir->file("atomic/run.sh"), "old\n");
  chmod(m_pDir->file("atomic/run.sh"), 0755);
  QVERIFY(QFile::link("run.sh", m_pDir->file("atomic/link.sh")));
  call(writeFileTool(), {{"path", "atomic/run.sh"}, {"content", "new\n"}});
  QCOMPARE(read(m_pDir->file("atomic/run.sh")), QString("new\n"));
  QVERIFY(QFileInfo(m_pDir->file("atomic/run.sh")).isExecutable());
  call(writeFileTool(), {{"path", "atomic/link.sh"}, {"content", "linked\n"}});
  QVERIFY(QFileInfo(m_pDir->file("atomic/link.sh")).isSymLink());
  QCOMPARE(read(m_pDir->file("atomic/run.sh")), QString("linked\n"));
  QCOMPARE(QDir(m_pDir->file("atomic")).entryList(QDir::Files | QDir::Hidden | QDir::System), QStringList({"link.sh", "run.sh"}));

  // A file that can be written in a folder that can't.
  write(m_pDir->file("locked/a.txt"), "old\n");
  chmod(m_pDir->file("locked"), 0555);
  call(writeFileTool(), {{"path", "locked/a.txt"}, {"content", "new\n"}});
  chmod(m_pDir->file("locked"), 0755);
  QCOMPARE(read(m_pDir->file("locked/a.txt")), QString("new\n"));
}

void TestTools::writesStayInsideEvenThroughSymlink() {
  QVERIFY_THROWS_MATCH(call(writeFileTool(), {{"path", "../outside.txt"}, {"content", "x"}}), "outside the working directory");
  QVERIFY(QFile::link(QDir::tempPath(), m_pDir->file("escape")));
  QVERIFY_THROWS_MATCH(call(writeFileTool(), {{"path", "escape/pwned.txt"}, {"content", "x"}}), "outside the working directory");
}

void TestTools::readsOutsideAskForApproval() {
  QCOMPARE(reason(readFileTool(), {{"path", "sub/a.txt"}}, m_ctx), std::optional<QString>());
  QVERIFY_MATCH(reason(readFileTool(), {{"path", "/etc/hostname"}}, m_ctx).value_or(""), "outside the project");
  QVERIFY_MATCH(reason(grepTool(), {{"pattern", "x"}, {"path", "../.."}}, m_ctx).value_or(""), "outside the project");
  QVERIFY_MATCH(reason(globTool(), {{"pattern", "*"}, {"path", "/usr"}}, m_ctx).value_or(""), "outside the project");
  QCOMPARE(reason(grepTool(), {{"pattern", "x"}}, m_ctx), std::optional<QString>());
  // Approval is the agent's job; called directly, the tool just reads.
  QVERIFY_MATCH(call(readFileTool(), {{"path", "/etc/os-release"}}).content, "^1\\t");
}

void TestTools::credentialsAreOffLimits() {
  // Not under /tmp: that is off limits by itself and would hide whether the ~/.ssh rule works.
  TempDir home(QDir::homePath(), ".agent-test-home-");
  EnvGuard env("HOME", home.path());
  write(home.file(".ssh/id_ed25519"), "PRIVATE");
  QVERIFY(QFile::link(home.file(".ssh"), m_pDir->file("keys")));
  for (const QString& path : {QString("~/.ssh/id_ed25519"), home.file(".ssh/id_ed25519"), QString("keys/id_ed25519"), QString("/proc/self/environ")}) {
    const std::optional<QString> message = thrown([&]() { call(readFileTool(), {{"path", path}}); });
    QVERIFY2(message && message->contains("off limits"), qPrintable(path));
  }
  QVERIFY_THROWS_MATCH(call(grepTool(), {{"pattern", "PRIVATE"}, {"path", "~/.ssh"}}), "off limits");
  QVERIFY_THROWS_MATCH(call(globTool(), {{"pattern", "*"}, {"path", "/proc"}}), "off limits");
  QFile::remove(m_pDir->file("keys"));
}

void TestTools::grepFindsMatches() {
  call(writeFileTool(), {{"path", "src/app.ts"}, {"content", "const answer = 42;\nfunction main() {}\n"}});
  call(writeFileTool(), {{"path", "src/notes.md"}, {"content", "answer pending\n"}});

  const ToolResult hits = call(grepTool(), {{"pattern", "answer\\s*="}, {"glob", "*.ts"}});
  QVERIFY(!hits.isError);
  QVERIFY_MATCH(hits.content, "src/app\\.ts:1:const answer = 42;");
  QVERIFY_NO_MATCH(hits.content, "notes\\.md");

  QStringList files = call(grepTool(), {{"pattern", "answer"}, {"files_only", true}, {"path", "src"}}).content.split('\n');
  files.sort();
  QCOMPARE(files, QStringList({"src/app.ts", "src/notes.md"}));

  QCOMPARE(call(grepTool(), {{"pattern", "nothing-matches-this"}}).content, QString("No matches."));
}

void TestTools::globListsAndSkipsNodeModules() {
  call(writeFileTool(), {{"path", "node_modules/pkg/index.ts"}, {"content", ""}});
  const ToolResult res = call(globTool(), {{"pattern", "**/*.ts"}});
  QVERIFY_MATCH(res.content, "src/app\\.ts");
  QVERIFY_NO_MATCH(res.content, "node_modules");
  QCOMPARE(call(globTool(), {{"pattern", "**/*.nope"}}).content, QString("No files matched."));
}

void TestTools::globPatternsCantLeave() {
  for (const QString pattern : {"../*", "src/../../*", "/etc/*"}) {
    QVERIFY2(call(globTool(), {{"pattern", pattern}}).isError, qPrintable(pattern));
  }
}

void TestTools::globSyntax() {
  call(writeFileTool(), {{"path", "g/a.test.ts"}, {"content", ""}});
  call(writeFileTool(), {{"path", "g/deep/b.test.js"}, {"content", ""}});
  call(writeFileTool(), {{"path", "g/c.md"}, {"content", ""}});
  QStringList found = call(globTool(), {{"pattern", "g/**/*.test.{ts,js}"}}).content.split('\n');
  found.sort();
  QCOMPARE(found, QStringList({"g/a.test.ts", "g/deep/b.test.js"}));
  QCOMPARE(call(globTool(), {{"pattern", "g/?.md"}}).content, QString("g/c.md"));
  QVERIFY2(call(globTool(), {{"pattern", "*.md"}}).content == "No files matched.", "no slash means top level only");
}

void TestTools::ripgrepRespectsGitignore() {
  if (fastTools().rg.isEmpty()) {
    QSKIP("rg not installed");
  }
  QDir().mkpath(m_pDir->file(".git"));
  call(writeFileTool(), {{"path", ".gitignore"}, {"content", "generated/\n"}});
  call(writeFileTool(), {{"path", "generated/out.ts"}, {"content", ""}});
  call(writeFileTool(), {{"path", "kept/in.ts"}, {"content", ""}});
  const ToolResult res = call(globTool(), {{"pattern", "**/*.ts"}});
  QVERIFY_MATCH(res.content, "kept/in\\.ts");
  QVERIFY_NO_MATCH(res.content, "generated");
}

void TestTools::fallsBackWithoutRipgrep() {
  if (!fastTools().rg.isEmpty()) {
    // The fast-tool lookup is done once per process; with rg installed, there's no fallback to test here.
    QSKIP("rg is installed");
  }
  call(writeFileTool(), {{"path", "fallback/a.txt"}, {"content", "needle here\n"}});
  QVERIFY_MATCH(call(grepTool(), {{"pattern", "needle"}, {"path", "fallback"}}).content, "fallback/a\\.txt:1:needle here");
  QVERIFY_MATCH(call(globTool(), {{"pattern", "fallback/*.txt"}}).content, "fallback/a\\.txt");
}

void TestTools::listFilesSaysWhenItCantRun() {
  const QString dir = m_pDir->path();
  auto shell = [&](const QString& script) { return SpawnSpec{"sh", {"-c", script}, {}, dir, {}}; };
  QVERIFY(!listFiles(SpawnSpec{"/nonexistent/rg", {}, {}, dir, {}}, dir, makeCancel()));
  // As bwrap fails when the program isn't there: an error, and nothing listed.
  QVERIFY(!listFiles(shell("echo 'bwrap: execvp rg: No such file or directory' >&2; exit 1"), dir, makeCancel()));
  // ripgrep finding no files isn't a failure.
  const auto none = listFiles(shell("exit 1"), dir, makeCancel());
  QVERIFY(none && none->isEmpty());
  const auto some = listFiles(shell("echo ./a.txt"), dir, makeCancel());
  QVERIFY(some && some->size() == 1);
  QCOMPARE(some->first().rel, QString("a.txt"));
}

void TestTools::promptSuggestsOnlyInstalledTools() {
  PromptExtras extras;
  extras.fastTools = FastTools{"/usr/bin/rg", "/usr/bin/fdfind", {}};
  QVERIFY_MATCH(buildSystemPrompt("/x", extras), "rg \\(ripgrep\\) instead of grep -r, fdfind instead of find");
  extras.fastTools = FastTools{};
  QVERIFY_NO_MATCH(buildSystemPrompt("/x", extras), "Faster tools");
}

void TestTools::refusesToWriteIntoGit() {
  QVERIFY_THROWS_MATCH(call(writeFileTool(), {{"path", ".git/hooks/pre-commit"}, {"content", "evil"}}), "Refusing to modify \\.git");
  const ToolResult edit = call(editFileTool(), {{"path", ".git/config"}, {"old_string", "a"}, {"new_string", "b"}});
  QVERIFY(edit.isError);
  QVERIFY_MATCH(edit.content, "Refusing to modify \\.git");
}

void TestTools::bashCapturesOutputAndExitCodes() {
  const ToolResult ok = call(bashTool(), {{"command", "echo hi; echo err >&2"}});
  QVERIFY(!ok.isError);
  QVERIFY_MATCH(ok.content, "hi\\nerr");
  const ToolResult fail = call(bashTool(), {{"command", "exit 3"}});
  QVERIFY(fail.isError);
  QVERIFY_MATCH(fail.content, "Exit code 3");
}

void TestTools::bashKillsTimeouts() {
  QElapsedTimer clock;
  clock.start();
  const ToolResult res = call(bashTool(), {{"command", "sleep 5"}, {"timeout_ms", 200}});
  QVERIFY(res.isError);
  QVERIFY_MATCH(res.content, "timed out");
  QVERIFY(clock.elapsed() < 3000);
}

void TestTools::listFilesTree() {
  const QString base = m_pDir->file("tree");
  for (const QString rel : {"README.md", "src/main.ts", "src/lib/a.ts", "src/lib/deep/b.ts", "node_modules/x/index.js"}) {
    write(base + "/" + rel, "");
  }
  for (int i = 0; i < 45; i++) {
    write(base + QString("/many/f%1.txt").arg(i, 2, 10, QChar('0')), "");
  }
  const QString out = call(listFilesTool(), {{"path", "tree"}}).content;
  QStringList kept;
  for (const QString& line : out.split('\n')) {
    if (!line.contains("many/") && !matches(line, "^ {4}f\\d\\d\\.txt|more files$")) {
      kept << line;
    }
  }
  QCOMPARE(kept.join('\n'), QString("tree/ (49 files)\n  src/\n    lib/ (2 files)\n    main.ts\n  README.md"));
  QVERIFY(QRegularExpression("^ {2}many/\\n {4}f00\\.txt", QRegularExpression::MultilineOption).match(out).hasMatch());
  QVERIFY2(QRegularExpression("^ {4}… 5 more files$", QRegularExpression::MultilineOption).match(out).hasMatch(), qPrintable(out));
  QVERIFY(QRegularExpression("^ {2}src/ \\(3 files\\)$", QRegularExpression::MultilineOption)
              .match(call(listFilesTool(), {{"path", "tree"}, {"depth", 1}}).content)
              .hasMatch());
  QVERIFY(QRegularExpression("^ {6}deep/ \\(1 file\\)$", QRegularExpression::MultilineOption)
              .match(call(listFilesTool(), {{"path", "tree"}, {"depth", 3}}).content)
              .hasMatch());
}

void TestTools::listFilesErrors() {
  QVERIFY_MATCH(call(listFilesTool(), {{"path", "tree/README.md"}}).content, "is a file; read it with read_file");
  QVERIFY_MATCH(call(listFilesTool(), {{"path", "nope"}}).content, "nope doesn't exist");
  QDir().mkpath(m_pDir->file("empty"));
  QVERIFY_MATCH(call(listFilesTool(), {{"path", "empty"}}).content, "empty is empty");
}

void TestTools::jobsReturnAtOnceAndReadInPieces() {
  const ToolDef bg = bashTool(m_pJobs);
  const ToolList tools = jobTools(m_pJobs);
  QElapsedTimer clock;
  clock.start();
  const ToolResult res = call(bg, {{"command", "echo first; sleep 1.5; echo second"}, {"run_in_background", true}});
  QVERIFY(clock.elapsed() < 1500);
  QVERIFY_MATCH(res.content, "^Started background job bg1\\b[\\s\\S]*Output so far:\\nfirst");
  QCOMPARE(m_pJobs->running(), 1);

  const ToolResult waited = call(tools[0], {{"id", "bg1"}, {"wait_ms", 5000}});
  QVERIFY2(waited.content == "first\nsecond\n\n[Job bg1: exited with code 0]", qPrintable("what the start showed stays unread: " + waited.content));
  QVERIFY_MATCH(call(tools[0], {{"id", "bg1"}}).content, "^\\(no new output\\)");
  QCOMPARE(m_pJobs->running(), 0);
}

void TestTools::jobsUntilStopsWaiting() {
  const ToolDef bg = bashTool(m_pJobs);
  const ToolList tools = jobTools(m_pJobs);
  const ToolResult res = call(bg, {{"command", "sleep 0.3; echo 'server listening on :8080'; sleep 30"}, {"run_in_background", true}});
  const QString id = QRegularExpression("job (bg\\d+)").match(res.content).captured(1);
  QElapsedTimer clock;
  clock.start();
  const ToolResult ready = call(tools[0], {{"id", id}, {"wait_ms", 10000}, {"until", "listening on"}});
  QVERIFY(clock.elapsed() < 5000);
  QVERIFY_MATCH(ready.content, "server listening on :8080[\\s\\S]*running; the output matched /listening on/");
  QVERIFY_MATCH(call(tools[1], {{"id", id}}).content, QString("Stopped job %1 \\(stopped \\(SIGKILL\\)\\)").arg(id));
  QVERIFY_MATCH(call(tools[1], {{"id", id}}).content, "had already ended");
}

void TestTools::jobsKillStopsChildren() {
  const ToolDef bg = bashTool(m_pJobs);
  const ToolList tools = jobTools(m_pJobs);
  const ToolResult res = call(bg, {{"command", "sleep 30 & sleep 30; wait"}, {"run_in_background", true}});
  const QString id = QRegularExpression("job (bg\\d+)").match(res.content).captured(1);
  call(tools[1], {{"id", id}});
  QCOMPARE(m_pJobs->running(), 0);
  QVERIFY_THROWS_MATCH(call(tools[0], {{"id", "bg99"}}), "No background job bg99\\. Jobs: bg1, bg2, bg3\\.");
  const ToolResult failed = call(bg, {{"command", "echo nope >&2; exit 4"}, {"run_in_background", true}});
  QVERIFY(failed.isError);
  QVERIFY_MATCH(failed.content, "exited with code 4 right away[\\s\\S]*nope");
  QVERIFY2(tools[1].subagents == false, "sub-agents can read jobs, not stop them");
}

void TestTools::jobsClearRestartsNumbering() {
  const ToolDef bg = bashTool(m_pJobs);
  call(bg, {{"command", "sleep 30"}, {"run_in_background", true}});
  QCOMPARE(m_pJobs->clear(), 1);
  QVERIFY(m_pJobs->list().isEmpty());
  QVERIFY_MATCH(call(bg, {{"command", "sleep 30"}, {"run_in_background", true}}).content, "job bg1\\b");
  m_pJobs->clear();
}

void TestTools::desktopTextIsPlain() {
  // What the model writes reaches these as text. A Text left to detect rich text renders
  // markup in it, and fetches an <img>'s address from this machine.
  QStringList offenders;
  int seen = 0;
  QDirIterator it(QString(SMITH_SOURCE_DIR) + "/apps/smith-desktop/qml", {"*.qml"}, QDir::Files, QDirIterator::Subdirectories);
  static const QRegularExpression opening(R"(\b(Text|Label)\s*\{)");
  while (it.hasNext()) {
    const QString file = it.next();
    const QString source = read(file);
    auto found = opening.globalMatch(source);
    while (found.hasNext()) {
      const QRegularExpressionMatch match = found.next();
      int depth = 0;
      int end = match.capturedEnd() - 1;
      for (; end < source.size(); end++) {
        depth += source[end] == '{' ? 1 : source[end] == '}' ? -1 : 0;
        if (depth == 0) {
          break;
        }
      }
      seen++;
      if (!source.mid(match.capturedStart(), end - match.capturedStart()).contains("textFormat:")) {
        offenders << QString("%1:%2").arg(QFileInfo(file).fileName()).arg(source.left(match.capturedStart()).count('\n') + 1);
      }
    }
  }
  QVERIFY(seen > 50);
  QVERIFY2(offenders.isEmpty(), qPrintable("Text without a textFormat (use Text.PlainText): " + offenders.join(", ")));
}

void TestTools::editFileKeepsOtherEncodings() {
  auto bytes = [&](const QString& name) {
    QFile file(m_pDir->file(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  };
  auto put = [&](const QString& name, const QByteArray& content) {
    QFile file(m_pDir->file(name));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(content);
  };
  // Latin-1: the edit changes its bytes and leaves the é as the one byte it was.
  const QByteArray latin("caf\xE9 = 1\nx = 1\n");
  put("latin.txt", latin);
  QVERIFY_MATCH(call(readFileTool(), {{"path", "latin.txt"}}).content, QString::fromUtf8("^1\\tcaf\u00e9 = 1[\\s\\S]*isn't UTF-8"));
  const ToolResult kept = call(editFileTool(), {{"path", "latin.txt"}, {"old_string", "x = 1"}, {"new_string", QString::fromUtf8("x = \u00e9t\u00e9")}});
  QVERIFY2(!kept.isError, qPrintable(kept.content));
  QCOMPARE(bytes("latin.txt"), QByteArray("caf\xE9 = 1\nx = \xE9t\xE9\n"));
  // A character with no byte of its own can't go in; nothing changes.
  const ToolResult stray = call(editFileTool(), {{"path", "latin.txt"}, {"old_string", "caf"}, {"new_string", QString::fromUtf8("\u2615")}});
  QVERIFY(stray.isError);
  QVERIFY_MATCH(stray.content, "can't be written that way");
  QCOMPARE(bytes("latin.txt"), QByteArray("caf\xE9 = 1\nx = \xE9t\xE9\n"));
  // Written whole, it stays Latin-1 while the new text fits.
  QVERIFY(!call(writeFileTool(), {{"path", "latin.txt"}, {"content", QString::fromUtf8("th\u00e9\n")}}).isError);
  QCOMPARE(bytes("latin.txt"), QByteArray("th\xE9\n"));

  // A byte order mark stays where it was.
  put("marked.txt", QByteArray("\xEF\xBB\xBFx = 1\n"));
  const ToolResult edited = call(editFileTool(), {{"path", "marked.txt"}, {"old_string", "x = 1"}, {"new_string", "x = 2"}});
  QVERIFY2(!edited.isError, qPrintable(edited.content));
  QCOMPARE(bytes("marked.txt"), QByteArray("\xEF\xBB\xBFx = 2\n"));

  put("plain.txt", QString("na\u00efve = 1\n").toUtf8());
  QVERIFY(!call(editFileTool(), {{"path", "plain.txt"}, {"old_string", "= 1"}, {"new_string", "= 2"}}).isError);
  QCOMPARE(bytes("plain.txt"), QString("na\u00efve = 2\n").toUtf8());
}

void TestTools::customToolsLoadFromFolders() {
  TempDir mine(QDir::tempPath(), "smith-my-tools-");
  TempDir theirs(QDir::tempPath(), "smith-project-tools-");
  auto manifest = [](const QString& description, const QString& command, bool readOnly) {
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"description", description}, {"command", command}, {"readOnly", readOnly}}).toJson());
  };
  write(mine.file("issue/tool.json"),
        R"({"description": "Look up an issue.", "command": "cat", "readOnly": true, "timeoutMs": 5000,
            "parameters": {"type": "object", "properties": {"id": {"type": "integer", "minimum": 1}}, "required": ["id"]}})");
  write(mine.file("deploy/tool.json"), manifest("Mine, but the project has one too.", "true", true));
  write(mine.file("bash/tool.json"), manifest("Shadows a built-in.", "true", false));
  write(mine.file("broken/tool.json"), "{ not json");
  write(mine.file("silent/tool.json"), R"({"command": "true"})");
  write(mine.file("no tool here/readme.txt"), "not a tool");
  write(theirs.file("deploy/tool.json"), manifest("Deploy the project.", "make deploy", true));
  write(theirs.file("bad name!/tool.json"), manifest("x", "true", false));

  const QList<ToolRoot> roots{{theirs.path(), false}, {mine.path(), true}};
  QCOMPARE(countCustomTools(roots), 7);
  const LoadedTools loaded = loadCustomTools(roots, {"bash", "read_file"});
  QStringList names;
  for (const ToolDef& tool : loaded.tools) {
    names << QString("%1%2").arg(tool.name, tool.readOnly ? " (no asking)" : "");
    QVERIFY2(tool.sandboxed, "shown as a sandboxed command when it asks");
  }
  // The project's wins by name, and asks whatever it says; only your own can run without asking.
  QCOMPARE(names, QStringList({"deploy", "issue (no asking)"}));
  QCOMPARE(loaded.dirs, QStringList({theirs.file("deploy"), mine.file("issue")}));
  const QString warnings = loaded.warnings.join('\n');
  QVERIFY_MATCH(warnings, "bad name!/tool\\.json is in a folder whose name can't be a tool's");
  QVERIFY_MATCH(warnings, "deploy is the project's, so it asks before it runs");
  QVERIFY_MATCH(warnings, "bash/tool\\.json has the name of a built-in tool");
  QVERIFY_MATCH(warnings, "broken/tool\\.json isn't valid JSON");
  QVERIFY_MATCH(warnings, "silent/tool\\.json has no description");
  QCOMPARE(loaded.warnings.size(), 5);

  const ToolDef& issue = loaded.tools[1];
  QCOMPARE(issue.description, QString("Look up an issue."));
  QVERIFY(validateSchema(QJsonObject{{"id", 0}}, issue.schema));
  QVERIFY(!validateSchema(QJsonObject{{"id", 7}}, issue.schema));
  QCOMPARE(issue.summarize(QJsonObject{{"id", 7}}), QString(R"({"id":7})"));
  // Never outside a sandbox.
  const ToolResult refused = call(issue, {{"id", 7}});
  QVERIFY(refused.isError);
  QVERIFY_MATCH(refused.content, "only runs in the sandbox");
}

void TestTools::editFileMakesSeveralEdits() {
  call(writeFileTool(), {{"path", "multi.txt"}, {"content", "alpha\nbeta\ngamma\nbeta\n"}});
  const QJsonArray edits{QJsonObject{{"old_string", "beta"}, {"new_string", "B"}, {"replace_all", true}},
                         QJsonObject{{"old_string", "A\nB"}, {"new_string", "A+B"}}};
  const ToolDef tool = editFileTool();
  const QJsonObject input{{"path", "multi.txt"}, {"old_string", "alpha"}, {"new_string", "A"}, {"edits", edits}};
  QCOMPARE(tool.summarize(input), QString("multi.txt (3 edits)"));
  const ToolResult res = call(tool, input);
  QVERIFY2(!res.isError, qPrintable(res.content));
  QVERIFY_MATCH(res.content, "Replaced 4 occurrences");
  // Each edit sees the result of the one before it.
  QCOMPARE(read(m_pDir->file("multi.txt")), QString("A+B\ngamma\nB\n"));

  // One that can't apply stops them all.
  const QJsonArray bad{QJsonObject{{"old_string", "nowhere"}, {"new_string", "x"}}};
  const ToolResult failed = call(tool, {{"path", "multi.txt"}, {"old_string", "gamma"}, {"new_string", "G"}, {"edits", bad}});
  QVERIFY(failed.isError);
  QVERIFY_MATCH(failed.content, "^Edit 2 of 2: old_string was not found in multi\\.txt \\(after the edits before it\\)");
  QCOMPARE(read(m_pDir->file("multi.txt")), QString("A+B\ngamma\nB\n"));
}

void TestTools::editsAtOnceKeepEachOther() {
  // Sub-agents working at once can edit the same file. Each edit reads it and writes it back: none may drop another's change.
  QStringList lines;
  for (int i = 0; i < 64; i++) {
    lines << QString("line %1").arg(i);
  }
  call(writeFileTool(), {{"path", "shared.txt"}, {"content", lines.join('\n') + "\n"}});
  const ToolDef tool = editFileTool();
  std::atomic<int> failed{0};
  QList<QThread*> threads;
  for (int t = 0; t < 8; t++) {
    threads << QThread::create([this, &tool, &failed, t]() {
      for (int i = t; i < 64; i += 8) {
        const QJsonObject input{{"path", "shared.txt"}, {"old_string", QString("line %1\n").arg(i)}, {"new_string", QString("done %1\n").arg(i)}};
        if (call(tool, input).isError) {
          failed++;
        }
      }
    });
  }
  for (QThread* thread : threads) {
    thread->start();
  }
  for (QThread* thread : threads) {
    thread->wait();
    delete thread;
  }
  QCOMPARE(failed.load(), 0);
  QCOMPARE(read(m_pDir->file("shared.txt")).count("done "), 64);
}

void TestTools::bashKeepsTheEndOfLongOutput() {
  // 1.8 MB, past what is kept: the start and the end both survive, with a note between.
  const ToolResult res = call(bashTool({}), {{"command", "echo THE-START; yes 0123456789 | head -n 160000; echo THE-END"}});
  QVERIFY2(!res.isError, qPrintable(res.content.left(300)));
  QVERIFY_MATCH(res.content, "^THE-START");
  QVERIFY_MATCH(res.content, "THE-END$");
}

namespace {

// The quoted includes of a folder's sources that aren't allowed: each must
// start with one of `prefixes`, or (with `local`) name a file in that folder.
QStringList includeOffenders(const QString& folder, const QStringList& prefixes, bool local, int& files) {
  const QString dir = QString(SMITH_SOURCE_DIR) + "/" + folder;
  QStringList offenders;
  QDirIterator it(dir, {"*.h", "*.cpp"}, QDir::Files, QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QString file = it.next();
    files++;
    auto includes = QRegularExpression("^#include \"([^\"]+)\"", QRegularExpression::MultilineOption).globalMatch(read(file));
    while (includes.hasNext()) {
      const QString spec = includes.next().captured(1);
      const bool allowed = std::any_of(prefixes.begin(), prefixes.end(), [&](const QString& prefix) { return spec.startsWith(prefix); }) ||
                           (local && !spec.contains('/') && QFileInfo::exists(dir + "/" + spec));
      if (!allowed) {
        offenders << QDir(dir).relativeFilePath(file) + ": " + spec;
      }
    }
  }
  return offenders;
}

} // namespace

void TestTools::tuiIncludesOnlyItself() {
  // libs/tui is a general terminal toolkit: it must not know about the agent or the apps.
  // libs/compat (Qt 5/6 shims) sits below every library.
  int files = 0;
  const QStringList offenders = includeOffenders("libs/tui", {"tui/", "compat/"}, false, files);
  QVERIFY(files > 0);
  QVERIFY2(offenders.isEmpty(), qPrintable("libs/tui must include only itself and compat: " + offenders.join(", ")));
}

void TestTools::librariesDontIncludeApps() {
  // The agent knows no frontend; what the apps share knows the agent, not the apps.
  int files = 0;
  QStringList offenders = includeOffenders("libs/core", {"core/", "compat/"}, false, files);
  offenders << includeOffenders("libs/frontend", {"core/", "frontend/", "compat/"}, false, files);
  offenders << includeOffenders("libs/compat", {"compat/"}, false, files);
  QVERIFY(files > 0);
  QVERIFY2(offenders.isEmpty(), qPrintable("libs/ must not include the apps: " + offenders.join(", ")));
}

void TestTools::appsDontIncludeEachOther() {
  // Each app is built from the libraries and its own files only.
  const QStringList libraries = {"core/", "tui/", "frontend/", "compat/"};
  int files = 0;
  QStringList offenders = includeOffenders("apps/smith", libraries, true, files);
  offenders << includeOffenders("apps/smith-desktop", libraries, true, files);
  QVERIFY(files > 0);
  QVERIFY2(offenders.isEmpty(), qPrintable("an app includes something that isn't its own or a library: " + offenders.join(", ")));
}

namespace {

QString writeConfig(const QString& dir, const QString& name, const QJsonObject& content, int permissions = 0600) {
  const QString file = dir + "/" + name;
  write(file, QString::fromUtf8(QJsonDocument(content).toJson()));
  chmod(file, permissions);
  return file;
}

} // namespace

void TestTools::configMissingFile() {
  QVERIFY(loadConfig(m_pDir->file("nope.json")).endpoints.isEmpty());
}

void TestTools::configEndpointsAndApiKeyEnv() {
  EnvGuard key("TEST_GPU_KEY", QString("sk-from-env"));
  EnvGuard unset("TEST_UNSET_KEY", std::nullopt);
  // Written by hand, in this order: endpoints keep the file's order.
  const QString file = m_pDir->file("ok.json");
  write(file, "{\n  \"default\": \"gpu\",\n  \"endpoints\": {\n    \"local\": { \"baseURL\": \"http://localhost:8080/v1\" },\n"
              "    \"gpu\": { \"baseURL\": \"http://10.0.0.5:8000/v1\", \"apiKeyEnv\": \"TEST_GPU_KEY\", \"model\": \"qwen\", \"contextSize\": 65536 },\n"
              "    \"missing\": { \"baseURL\": \"http://x/v1\", \"apiKeyEnv\": \"TEST_UNSET_KEY\" }\n  }\n}\n");
  chmod(file, 0600);
  const Config config = loadConfig(file);
  QCOMPARE(config.defaultEndpoint, QString("gpu"));
  QCOMPARE(config.endpoints.size(), 3);
  const Endpoint& gpu = config.endpoints[1];
  QCOMPARE(gpu.name, QString("gpu"));
  QCOMPARE(gpu.baseUrl, QString("http://10.0.0.5:8000/v1"));
  QCOMPARE(gpu.apiKey, QString("sk-from-env"));
  QCOMPARE(gpu.model, QString("qwen"));
  QCOMPARE(gpu.contextSize, std::optional<int>(65536));
  QCOMPARE(config.endpoints[2].name, QString("missing"));
  QVERIFY_MATCH(config.warnings.join('\n'), "TEST_UNSET_KEY is not set");
}

void TestTools::configMaxSteps() {
  QCOMPARE(loadConfig(writeConfig(m_pDir->path(), "steps.json", {{"maxSteps", 120}})).maxSteps, std::optional<int>(120));
  QCOMPARE(loadConfig(writeConfig(m_pDir->path(), "nosteps.json", {})).maxSteps, std::optional<int>());
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "badsteps.json", {{"maxSteps", 0}})), "Invalid[\\s\\S]*maxSteps");
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "strsteps.json", {{"maxSteps", "50"}})), "Invalid[\\s\\S]*maxSteps");
  QCOMPARE(loadConfig(writeConfig(m_pDir->path(), "light.json", {{"theme", "light"}})).theme, QString("light"));
  QVERIFY(loadConfig(writeConfig(m_pDir->path(), "shown.json", {})).showReasoning);
  QVERIFY(!loadConfig(writeConfig(m_pDir->path(), "hidden.json", {{"showReasoning", false}})).showReasoning);
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "badshown.json", {{"showReasoning", "no"}})), "Invalid[\\s\\S]*showReasoning");
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "badtheme.json", {{"theme", "neon"}})),
                       "expected one of \"matrix\"\\|\"plain\"\\|\"light\", or a file's name in");
  // A theme file of yours.
  EnvGuard config("XDG_CONFIG_HOME", m_pDir->file("xdg"));
  write(m_pDir->file("xdg/smith/themes/neon.json"), "{}");
  QCOMPARE(loadConfig(writeConfig(m_pDir->path(), "neon.json", {{"theme", "neon"}})).theme, QString("neon"));
}

void TestTools::configRejectsInvalidFiles() {
  const QString bad = m_pDir->file("bad.json");
  write(bad, "{ nope");
  QVERIFY_THROWS_MATCH(loadConfig(bad), "not valid JSON");
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "url.json", {{"endpoints", QJsonObject{{"a", QJsonObject{{"baseURL", "not a url"}}}}}})),
                       "Invalid[\\s\\S]*baseURL");
  QVERIFY_THROWS_MATCH(
      loadConfig(writeConfig(m_pDir->path(), "typo.json", {{"endpoints", QJsonObject{{"a", QJsonObject{{"baseURL", "http://x/v1"}, {"modle", "m"}}}}}})),
      "modle");
  QVERIFY_THROWS_MATCH(
      loadConfig(writeConfig(m_pDir->path(), "default.json", {{"default", "b"}, {"endpoints", QJsonObject{{"a", QJsonObject{{"baseURL", "http://x/v1"}}}}}})),
      "\"b\" is not defined");
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "both.json",
                                              {{"endpoints", QJsonObject{{"a", QJsonObject{{"baseURL", "http://x/v1"}, {"apiKey", "k"}, {"apiKeyEnv", "K"}}}}}})),
                       "not both");
}

void TestTools::configWarnsAboutReadableKeys() {
  const QString file =
      writeConfig(m_pDir->path(), "open.json", {{"endpoints", QJsonObject{{"a", QJsonObject{{"baseURL", "http://x/v1"}, {"apiKey", "sk"}}}}}}, 0644);
  QVERIFY_MATCH(loadConfig(file).warnings.join('\n'), "chmod 600");
  chmod(file, 0600);
  QCOMPARE(loadConfig(file).warnings, QStringList());
}

void TestTools::configModelSettings() {
  // By hand, so the models keep this order: the exact name is listed last but still wins.
  const QString file = m_pDir->file("models.json");
  write(file, R"({
  "models": {
    "qwen3*": { "params": { "top_k": 20, "chat_template_kwargs": { "a": 1 } }, "loopDetection": true, "todoReminder": false, "compactAt": 0.5 },
    "*": { "params": { "top_k": 40 } },
    "Qwen3-Exact": { "params": { "min_p": 0 } }
  },
  "endpoints": {
    "gpu": { "baseURL": "http://x/v1", "params": { "presence_penalty": 1.5, "top_k": 10, "chat_template_kwargs": { "b": 2 } }, "compactAt": 0.6 }
  }
})");
  const Config config = loadConfig(file);
  QVERIFY(!config.loopDetection);

  // The model's entry over the endpoint's, objects merged.
  ModelSettings settings = config.settingsFor("gpu", "qwen3-27b");
  QCOMPARE(settings.params, QJsonObject({{"presence_penalty", 1.5}, {"top_k", 20}, {"chat_template_kwargs", QJsonObject{{"a", 1}, {"b", 2}}}}));
  QCOMPARE(settings.loopDetection, std::optional<bool>(true));
  QCOMPARE(settings.compactAt, std::optional<double>(0.5));
  QCOMPARE(settings.todoReminder, std::optional<bool>(false));
  QCOMPARE(config.settingsFor("gpu", "llama").todoReminder, std::optional<bool>(true));
  QCOMPARE(loadConfig(writeConfig(m_pDir->path(), "noremind.json", {{"todoReminder", false}})).settingsFor({}, "m").todoReminder,
           std::optional<bool>(false));
  QCOMPARE(config.settingsFor("gpu", "llama").compactAt, std::optional<double>(0.6));
  QCOMPARE(config.settingsFor({}, "llama").compactAt, std::nullopt);
  settings = config.settingsFor("gpu", "qwen3-exact");
  QCOMPARE(settings.params, QJsonObject({{"presence_penalty", 1.5}, {"top_k", 10}, {"chat_template_kwargs", QJsonObject{{"b", 2}}}, {"min_p", 0}}));
  QCOMPARE(settings.loopDetection, std::optional<bool>(false));
  // A server given by URL: only the models section.
  QCOMPARE(config.settingsFor({}, "llama").params, QJsonObject({{"top_k", 40}}));

  QCOMPARE(loadConfig(writeConfig(m_pDir->path(), "loops.json", {{"loopDetection", true}})).settingsFor({}, "m").loopDetection,
           std::optional<bool>(true));
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "reserved.json",
                                              {{"endpoints", QJsonObject{{"a", QJsonObject{{"baseURL", "http://x/v1"}, {"params", QJsonObject{{"messages", 1}}}}}}}})),
                       "Smith sets this field itself[\\s\\S]*endpoints\\.a\\.params\\.messages");
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "notobject.json", {{"models", QJsonObject{{"m", QJsonObject{{"params", 3}}}}}})),
                       "models\\.m\\.params");
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "notbool.json", {{"loopDetection", "yes"}})), "expected boolean");
  QCOMPARE(loadConfig(writeConfig(m_pDir->path(), "compact.json", {{"compactAt", 0.4}})).settingsFor({}, "m").compactAt, std::optional<double>(0.4));
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "compactpct.json", {{"models", QJsonObject{{"m", QJsonObject{{"compactAt", 50}}}}}})),
                       "models\\.m\\.compactAt");
  QVERIFY_THROWS_MATCH(loadConfig(writeConfig(m_pDir->path(), "typo.json", {{"models", QJsonObject{{"m", QJsonObject{{"parms", QJsonObject{}}}}}}})),
                       "\"parms\"");
}

namespace {

ServerPtr endpoint(const FakeServer& fake, const QString& model = {}, std::optional<int> contextSize = std::nullopt) {
  return Server::fromEndpoint(Endpoint{"t", fake.baseUrl(), {}, model, contextSize});
}

} // namespace

void TestTools::prefersRememberedThenConfiguredThenFirst() {
  m_pFake->setModels(QStringList{"a", "b", "c"});
  QCOMPARE(endpoint(*m_pFake, "c")->chooseModel({"b"}), QString("b"));
  QCOMPARE(endpoint(*m_pFake, "c")->chooseModel({"gone"}), QString("c"));
  QCOMPARE(endpoint(*m_pFake)->chooseModel({QString()}), QString("a"));
}

void TestTools::configuredModelWhenListingFails() {
  m_pFake->setModels(std::nullopt);
  QCOMPARE(endpoint(*m_pFake, "m")->chooseModel({}), QString("m"));
  QVERIFY_THROWS_MATCH(endpoint(*m_pFake)->chooseModel({}), "Could not list models");
}

void TestTools::configuredContextSizeWins() {
  QCOMPARE(endpoint(*m_pFake, {}, 1234)->contextSize("anything"), std::optional<int>(1234));
}

#endif

QTEST_GUILESS_MAIN(TestTools)
#include "test_tools.moc"
