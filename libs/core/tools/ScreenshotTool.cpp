#include "core/tools/Tools.h"
#include "compat/Utf8.h"

#include "core/Dirs.h"
#include "core/Errors.h"
#include "core/Images.h"
#include "core/Paths.h"
#include "core/Picture.h"
#include "core/Sandbox.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace Smith {

namespace {

constexpr int DEFAULT_WAIT_MS = 15000;
constexpr int MAX_WAIT_MS = 120000;
constexpr int MAX_DELAY_MS = 60000;
constexpr int DEFAULT_WIDTH = 1280;
constexpr int DEFAULT_HEIGHT = 800;
// What the script needs beyond the waits: starting Xvfb, stopping the program, sending the picture.
constexpr int SLACK_MS = 30000;
constexpr int MAX_OUTPUT_CHARS = 4000;

const QString STATUS = "SMITH_SHOT ";

/* Runs in one sandbox call, as everything a call starts ends with it. With
   $1 the command, $2 and $3 the screen size, $4 how long to wait for
   something to appear and $5 how long after that to wait. Xvfb keeps its
   screen in a file (-fbdir), so the screen can be watched with cksum until
   the program has drawn and stopped changing, and copied without any
   screenshot program. Writes a status line and the program's output to
   stderr, and the screen as XWD to stdout. */
const QString SCRIPT = R"sh(
program=$1 size="${2}x${3}x24" wait_ms=$4 delay_ms=$5
status() { echo "SMITH_SHOT $*" >&2; }
if ! command -v Xvfb > /dev/null 2>&1; then
  status no-xvfb
  exit 0
fi
dir=$(mktemp -d "${TMPDIR:-/tmp}/smith-screenshot.XXXXXX") || exit 1
trap 'rm -rf "$dir"' EXIT
mkdir "$dir/fb"
xvfb=
start_xvfb() {
  : > "$dir/display"
  Xvfb -displayfd 3 -nolisten tcp -br -fbdir "$dir/fb" -screen 0 "$size" "$@" 3> "$dir/display" > "$dir/xvfb.log" 2>&1 &
  xvfb=$!
  for i in $(seq 200); do
    [ -s "$dir/display" ] && return 0
    kill -0 "$xvfb" 2> /dev/null || return 1
    sleep 0.05
  done
  kill "$xvfb" 2> /dev/null
  return 1
}
# -nocursor keeps the pointer out of the picture; older servers don't know it.
if ! start_xvfb -nocursor && ! start_xvfb; then
  status xvfb-failed
  tail -n 20 "$dir/xvfb.log" >&2
  exit 0
fi
fb="$dir/fb/Xvfb_screen0"
blank=$(cksum < "$fb")
export DISPLAY=":$(head -n 1 "$dir/display")" QT_QPA_PLATFORM=xcb GDK_BACKEND=x11 SDL_VIDEODRIVER=x11 LIBGL_ALWAYS_SOFTWARE=1
unset WAYLAND_DISPLAY
bash -c "$program" < /dev/null > "$dir/app.log" 2>&1 &
app=$!
ms=0 drawn=-1 still=0 last= state= code=-
while :; do
  sleep 0.2
  ms=$((ms + 200))
  if ! kill -0 "$app" 2> /dev/null; then
    wait "$app"
    code=$?
    state=exited
    break
  fi
  sum=$(cksum < "$fb")
  if [ "$drawn" -lt 0 ]; then
    if [ "$sum" != "$blank" ]; then
      drawn=$ms
    elif [ "$ms" -ge "$wait_ms" ]; then
      state=nothing
      break
    else
      continue
    fi
  fi
  if [ "$sum" = "$last" ]; then still=$((still + 200)); else still=0; fi
  last=$sum
  since=$((ms - drawn))
  if [ "$since" -ge "$delay_ms" ] && [ "$still" -ge 600 ]; then
    state=still
    break
  fi
  if [ "$since" -ge $((delay_ms + 3000)) ]; then
    state=changing
    break
  fi
done
cp "$fb" "$dir/shot.xwd"
# Stop the program and all it started: everything in this process group but this script.
trap '' TERM
kill -TERM 0 2> /dev/null
for i in $(seq 20); do
  kill -0 "$app" 2> /dev/null || kill -0 "$xvfb" 2> /dev/null || break
  sleep 0.1
done
kill -KILL "$app" "$xvfb" 2> /dev/null
status "$state" "$code" "$drawn" "$ms"
tail -c 16000 "$dir/app.log" >&2
cat "$dir/shot.xwd"
)sh";

const QString NO_XVFB = "There's no Xvfb where commands run, so there's no screen to start the program on. Tell the user: it's the xvfb package "
                        "(xorg-x11-server-Xvfb on RHEL and Fedora). Don't try to show the program some other way.";

QString seconds(int ms) {
  return QString::number(ms / 1000.0, 'f', ms % 1000 == 0 ? 0 : 1) + " s";
}

// The file to save the PNG in, from save_as; empty if there's none.
QString saveTarget(const QJsonObject& input, const ToolContext& ctx) {
  const QString saveAs = input.value("save_as").toString();
  if (saveAs.isEmpty()) {
    return {};
  }
  if (!saveAs.endsWith(".png", Qt::CaseInsensitive)) {
    throw SmithError(QString("save_as is a PNG file: %1 should end in .png.").arg(saveAs));
  }
  return resolveForWrite(ctx.cwd, saveAs, ctx.sandbox);
}

// Saves the picture in `folder` as the next of 1.png, 2.png...: the copy's path, or why it wasn't saved.
QString keepCopy(const QString& folder, const QByteArray& png, QString& why) {
  QDir().mkpath(QFileInfo(folder).path());
  privateDir(folder);
  int n = 1;
  while (QFileInfo::exists(QString("%1/%2.png").arg(folder).arg(n))) {
    n++;
  }
  const QString file = QString("%1/%2.png").arg(folder).arg(n);
  QFile out(file);
  if (!out.open(QIODevice::NewOnly) || out.write(png) != png.size()) {
    why = out.errorString();
    return {};
  }
  out.close();
  privateFile(file);
  return file;
}

QString withOutput(QString text, const QString& output) {
  return output.isEmpty() ? text : text + "\n\nIts output:\n" + output;
}

ToolResult takeScreenshot(const QJsonObject& input, const ToolContext& ctx, const std::function<QString()>& copies) {
  const QString command = input.value("command").toString();
  const int waitMs = input.value("wait_ms").toInt(DEFAULT_WAIT_MS);
  const int delayMs = input.value("delay_ms").toInt(0);
  const int width = input.value("width").toInt(DEFAULT_WIDTH);
  const int height = input.value("height").toInt(DEFAULT_HEIGHT);
  const QString file = saveTarget(input, ctx);

  const auto sandbox = ctx.sandboxOrNone();
  const QString script = QString("set -- %1 %2 %3 %4 %5\n").arg(shellQuote(command)).arg(width).arg(height).arg(waitMs).arg(delayMs) + SCRIPT;
  SpawnSpec spec;
  try {
    spec = sandbox->spawnSpec(script, ctx.cwd);
  } catch (const SmithError& error) {
    return ToolResult::error(error.message());
  }
  RunOptions options;
  options.cwd = ctx.cwd;
  options.timeoutMs = waitMs + delayMs + SLACK_MS;
  options.cancel = ctx.cancel;
  const ProcessResult result = runProcess(spec, options);
  if (!result.started) {
    return ToolResult::error(QString("Failed to start %1: %2").arg(spec.file, result.startError));
  }
  if (result.stoppedBy == ProcessResult::Stop::Interrupt) {
    return ToolResult::error("Interrupted by the user.");
  }
  if (result.stoppedBy == ProcessResult::Stop::Timeout) {
    return ToolResult::error(QString("The screenshot took over %1 and was stopped.").arg(seconds(options.timeoutMs)));
  }

  const QString err = utf8(result.err);
  int at = err.startsWith(STATUS) ? 0 : err.indexOf("\n" + STATUS);
  if (at < 0) {
    // The sandbox itself failed, or the script did before it got going.
    const QString shown = truncateLog(err.trimmed(), MAX_OUTPUT_CHARS);
    const auto note = sandbox->explainFailure(err, ctx.cwd);
    ToolResult failed = ToolResult::error(QString("The screenshot couldn't be taken (exit code %1).").arg(result.exitCode) +
                                          (shown.isEmpty() ? QString() : "\n\n" + shown) + (note ? "\n" + note->model : QString()));
    failed.notice = note ? note->user : QString();
    return failed;
  }
  at = err.indexOf(STATUS, at);
  const int lineEnd = err.indexOf('\n', at);
  const QStringList fields = err.mid(at + STATUS.size(), lineEnd < 0 ? -1 : lineEnd - at - STATUS.size()).split(' ');
  const QString output = lineEnd < 0 ? QString() : truncateLog(err.mid(lineEnd + 1).trimmed(), MAX_OUTPUT_CHARS);
  const QString state = fields.value(0);
  if (state == "no-xvfb") {
    return ToolResult::error(NO_XVFB);
  }
  if (state == "xvfb-failed") {
    return ToolResult::error("Xvfb, the screen the program runs on, wouldn't start. Tell the user." + (output.isEmpty() ? QString() : "\n\nXvfb's output:\n" + output));
  }
  const QString code = fields.value(1);
  const int drawn = fields.value(2).toInt();
  const int elapsed = fields.value(3).toInt();

  Picture screen;
  try {
    screen = pictureFromXwd(result.out);
  } catch (const SmithError& error) {
    return ToolResult::error(withOutput(error.message(), output));
  }
  const QRect area = drawnArea(screen);
  if (area.isEmpty()) {
    if (state == "exited") {
      // A program the sandbox hides, or one missing a library it hides, ends at once.
      const auto note = code != "0" ? sandbox->explainFailure(output, ctx.cwd) : std::nullopt;
      ToolResult failed = ToolResult::error(
          withOutput(QString("The command ended (exit code %1) after %2 without showing anything.").arg(code, seconds(elapsed)), output) +
          (note ? "\n" + note->model : QString()));
      failed.notice = note ? note->user : QString();
      return failed;
    }
    return ToolResult::error(withOutput(QString("Nothing appeared on the screen in %1. If it's slow to start, raise wait_ms; if it draws with OpenGL, it may "
                                                "need software rendering to work here.")
                                            .arg(seconds(waitMs)),
                                        output));
  }

  const QByteArray png = pngOf(cropped(screen, area));
  QString text = QString("Screenshot of what the program drew: %1×%2 at %3,%4 on a %5×%6 screen, ")
                     .arg(area.width())
                     .arg(area.height())
                     .arg(area.x())
                     .arg(area.y())
                     .arg(screen.width)
                     .arg(screen.height);
  if (state == "still") {
    text += QString("taken once it had stopped changing, %1 after it first drew.").arg(seconds(elapsed - drawn));
  } else if (state == "changing") {
    text += QString("taken %1 after it first drew; it was still changing then (an animation, a blinking cursor).").arg(seconds(elapsed - drawn));
  } else {
    text += QString("as the screen was when the command ended (exit code %1).").arg(code);
  }
  text += " The program was stopped afterwards.";
  if (!file.isEmpty()) {
    ctx.writeFile(file, png);
    text += QString(" Saved as %1.").arg(input.value("save_as").toString());
  }
  // For the user to look at what the model saw.
  QString copy;
  const QString folder = copies ? copies() : QString();
  if (!folder.isEmpty()) {
    QString why;
    copy = keepCopy(folder, png, why);
    text += copy.isEmpty() ? QString(" A copy couldn't be kept: %1.").arg(why) : QString(" A copy is in %1.").arg(tildify(copy));
  }

  ToolResult tool;
  if (!ctx.showImages) {
    text += " This model can't see images (the server refused them earlier), so it isn't shown.";
  } else if (png.size() > MAX_IMAGE_BYTES) {
    text += QString(" It's too large to show (%1); try a smaller width and height.").arg(sizeText(png.size()));
  } else {
    text += " It's shown to you in the message after the tool results.";
    const QString name = !file.isEmpty() ? input.value("save_as").toString() : !copy.isEmpty() ? tildify(copy) : QString("screenshot.png");
    tool.images.append(Image{QFileInfo(name).fileName(), "image/png", png, name});
  }
  tool.content = withOutput(text, output);
  return tool;
}

} // namespace

ToolDef screenshotTool(std::function<QString()> copies) {
  ToolDef tool;
  tool.name = SCREENSHOT_TOOL;
  tool.sandboxed = true;
  tool.shellCommand = true;
  tool.description =
      "Start a program that opens a window, wait until it has drawn, and see a screenshot of it; the program is then stopped. Commands have no "
      "display, so use this, not bash, to see a GUI program. It runs on its own screen (Xvfb), in the sandbox. Build the program with bash "
      "first: wait_ms is only for it to appear. Its output is returned too.";
  tool.schema = Schema::object(
      {
          {"command", Schema::string("The command that starts the program, run with bash in the working directory, e.g. ./build/app --demo", 1)},
          {"wait_ms", Schema::integer(QString("How long to wait for it to draw anything; default %1").arg(DEFAULT_WAIT_MS), 1000, MAX_WAIT_MS)},
          {"delay_ms", Schema::integer("How much longer to wait once it has drawn, for one that loads or animates first; default 0", 0, MAX_DELAY_MS)},
          {"width", Schema::integer(QString("Screen width; default %1").arg(DEFAULT_WIDTH), 320, 3840)},
          {"height", Schema::integer(QString("Screen height; default %1").arg(DEFAULT_HEIGHT), 240, 2160)},
          {"save_as", Schema::string("Also save the screenshot here, as a .png file in the project", 1)},
      },
      {"command"});
  tool.summarize = [](const QJsonObject& input) {
    const QString saveAs = input.value("save_as").toString();
    return input.value("command").toString() + (saveAs.isEmpty() ? QString() : " → " + saveAs);
  };
  tool.check = [](const QJsonObject& input, const ToolContext& ctx) {
    saveTarget(input, ctx);
    return ToolCheck{};
  };
  tool.touches = [](const QJsonObject& input) {
    const QString saveAs = input.value("save_as").toString();
    return saveAs.isEmpty() ? QStringList() : QStringList{saveAs};
  };
  tool.run = [copies](const QJsonObject& input, const ToolContext& ctx) { return takeScreenshot(input, ctx, copies); };
  return tool;
}

} // namespace Smith
