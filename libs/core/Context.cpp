#include "core/Context.h"

#include "core/Errors.h"
#include "core/Json.h"
#include "core/Tool.h"

#include <QRegularExpression>
#include <QSet>

#include <cmath>

namespace Smith {

const QString SUMMARY_PREFIX = "[Summary of the earlier conversation, written when the context window filled up]\n\n";

namespace {

const QString TRIMMED_NOTE = "[Old tool output removed to save context. Run the tool again if you need it.]";

} // namespace

// Fixed headings, so what the agent would otherwise do again (Done, Tried and failed) isn't the part left out.
const QString SUMMARY_INSTRUCTIONS =
    "You are summarizing a conversation between a user and a coding agent so the agent can continue the work with a "
    "fresh context window. The agent will see only your summary plus the most recent messages: whatever you leave out, "
    "it doesn't know happened.\n"
    "\n"
    "Write the summary under these headings, in this order, with short bullet points:\n"
    "\n"
    "## Goal\n"
    "The user's goal, and every requirement or preference they stated.\n"
    "\n"
    "## Done (don't redo)\n"
    "Every change already made: each file created, changed or deleted, with its path and what changed in it; and each command "
    "whose result matters, with the result (the build passes, a test fails with this error). The agent will do again whatever "
    "isn't here.\n"
    "\n"
    "## Tried and failed\n"
    "Each approach that didn't work, why, and the error it gave. The agent will try again whatever isn't here.\n"
    "\n"
    "## Decisions\n"
    "What was settled, and why.\n"
    "\n"
    "## Now\n"
    "Where the work stands, and the one next step.\n"
    "\n"
    "Keep exact file paths, function names, error messages and values that the agent may need. If the conversation starts "
    "with an earlier summary, carry over everything in it that still holds: it's the only record of that work. Leave out "
    "pleasantries and anything that no longer matters. Write \"None\" under a heading with nothing to say.";

qint64 estimateTokens(const QString& text) {
  return qint64(std::ceil(text.size() / CHARS_PER_TOKEN));
}

namespace {

// What a picture costs, roughly; servers count them by size, not by their base64.
constexpr qint64 IMAGE_TOKENS = 1500;

qint64 imageTokens(const Message& message) {
  qint64 tokens = 0;
  for (const QJsonValue& part : message.value("content").toArray()) {
    if (part.toObject().value("type").toString() == "image_url") {
      tokens += IMAGE_TOKENS;
    }
  }
  return tokens;
}

} // namespace

qint64 estimateTokens(const Message& message) {
  return estimateTokens(Json::stringify(withoutImages(message))) + imageTokens(message);
}

qint64 estimateTokens(const Messages& messages) {
  QJsonArray array;
  qint64 images = 0;
  for (const Message& message : messages) {
    array.append(withoutImages(message));
    images += imageTokens(message);
  }
  return estimateTokens(array) + images;
}

qint64 estimateTokens(const QJsonArray& value) {
  return estimateTokens(Json::stringify(value));
}

TrimResult trimOldToolResults(const Messages& messages, int keepRecent, int minChars) {
  QList<int> toolIndexes;
  for (int i = 0; i < messages.size(); i++) {
    if (messageRole(messages[i]) == "tool") {
      toolIndexes.append(i);
    }
  }
  QSet<int> trimmable;
  for (int i = 0; i < std::max(0, int(toolIndexes.size()) - keepRecent); i++) {
    trimmable.insert(toolIndexes[i]);
  }
  TrimResult result;
  for (int i = 0; i < messages.size(); i++) {
    Message message = messages[i];
    if (trimmable.contains(i)) {
      const QString text = messageText(message);
      if (text.size() >= minChars && text != TRIMMED_NOTE) {
        result.count++;
        message["content"] = TRIMMED_NOTE;
      }
    }
    result.messages.append(message);
  }
  return result;
}

int chooseTail(const Messages& messages, qint64 budgetTokens) {
  int start = messages.size();
  qint64 used = 0;
  for (int i = messages.size() - 1; i >= 0; i--) {
    used += estimateTokens(messages[i]);
    if (used > budgetTokens) {
      break;
    }
    if (messageRole(messages[i]) != "tool") {
      start = i;
    }
  }
  return start;
}

QString renderTranscript(const Messages& messages, int maxChars) {
  QStringList parts;
  for (const Message& message : messages) {
    const QString text = messageText(message);
    const QString role = messageRole(message);
    if (role == "user") {
      // An earlier summary is the only record of what it covers: cutting its middle would lose that work.
      parts << "USER:\n" + (text.startsWith(SUMMARY_PREFIX) ? text : truncateText(text, 6000));
    } else if (role == "assistant") {
      if (!text.isEmpty()) {
        parts << "ASSISTANT:\n" + truncateText(text, 6000);
      }
      for (const QJsonValue& value : message.value("tool_calls").toArray()) {
        const QJsonObject function = value.toObject().value("function").toObject();
        parts << QString("ASSISTANT CALLED %1(%2)").arg(function.value("name").toString(), truncateText(function.value("arguments").toString(), 1500));
      }
    } else if (role == "tool") {
      parts << "TOOL RESULT:\n" + truncateText(text, 2000);
    }
  }
  return truncateText(parts.join("\n\n"), maxChars);
}

std::optional<Overflow> contextOverflow(const std::exception& error) {
  const auto* api = dynamic_cast<const ApiError*>(&error);
  if (!api) {
    return std::nullopt;
  }
  static const QRegularExpression pattern(
      "exceed_context_size|exceeds the available context|maximum context length|context (length|window) exceeded|prompt is too long",
      QRegularExpression::CaseInsensitiveOption);
  const QString text = api->message() + " " + Json::stringify(api->body());
  const bool matches = api->code() == "context_length_exceeded" || api->body().value("code").toString() == "context_length_exceeded" ||
                       pattern.match(text).hasMatch();
  if (!matches) {
    return std::nullopt;
  }
  Overflow overflow;
  if (api->body().value("n_ctx").isDouble()) {
    overflow.contextSize = api->body().value("n_ctx").toInt();
  }
  return overflow;
}

} // namespace Smith
