#include "core/tools/Tools.h"

#include "core/Dirs.h"
#include "core/Memory.h"

namespace Smith {

ToolList memoryTools(const Memory& memory) {
  ToolDef remember;
  remember.name = REMEMBER_TOOL;
  // Memory isn't one of the project's files.
  remember.tracked = true;
  remember.description =
      "Save a note to this project's memory: every later session here starts with it. Only when the user asks you to remember something "
      "(\"remember that…\", \"from now on, always…\"); never on your own. Write one short sentence that makes sense without this "
      "conversation. The user approves it first.";
  remember.schema = Schema::object({{"text", Schema::string("What to remember", 1)}}, {"text"});
  remember.summarize = [](const QJsonObject& input) { return input.value("text").toString().simplified(); };
  remember.check = [memory](const QJsonObject& input, const ToolContext&) {
    memory.prepare(input.value("text").toString());
    return ToolCheck{QString("Every later session in %1 starts with this.").arg(tildify(memory.root())), {}};
  };
  remember.run = [memory](const QJsonObject& input, const ToolContext&) {
    Memory target = memory;
    return ToolResult{target.add(input.value("text").toString()) ? QString("Remembered: later sessions here start with it.")
                                                                 : QString("That's in memory already.")};
  };

  ToolDef forget;
  forget.name = FORGET_TOOL;
  forget.tracked = true;
  forget.description = "Remove a note from this project's memory, when the user asks you to forget it or says it's wrong. To correct a note, "
                       "forget it and remember the corrected one.";
  forget.schema = Schema::object({{"entry", Schema::string("The note as memory has it, or a part of it no other note has", 1)}}, {"entry"});
  forget.summarize = [](const QJsonObject& input) { return input.value("entry").toString().simplified(); };
  forget.check = [memory](const QJsonObject& input, const ToolContext&) {
    const int index = memory.find(input.value("entry").toString());
    return ToolCheck{QString("Forgets: %1").arg(memory.entries().value(index)), {}};
  };
  forget.run = [memory](const QJsonObject& input, const ToolContext&) {
    Memory target = memory;
    return ToolResult{QString("Forgotten: %1").arg(target.remove(target.find(input.value("entry").toString())))};
  };
  return {remember, forget};
}

} // namespace Smith
