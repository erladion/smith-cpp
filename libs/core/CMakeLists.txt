# The agent: the loop, tools, sandbox, sessions and the server client. No UI.
add_library(smith_core STATIC
  Agent.cpp
  AgentModel.cpp
  AgentTools.cpp
  Config.cpp
  ContainerSandbox.cpp
  Context.cpp
  CustomTools.cpp
  Diff.cpp
  EditMatch.cpp
  Dirs.cpp
  Errors.cpp
  Glob.cpp
  History.cpp
  Http.cpp
  FileList.cpp
  Images.cpp
  Mentions.cpp
  Instructions.cpp
  Jobs.cpp
  Json.cpp
  LoopDetector.cpp
  Memory.cpp
  Paths.cpp
  Permissions.cpp
  Preferences.cpp
  Process.cpp
  SessionProcess.cpp
  Prompt.cpp
  Reasoning.cpp
  RunLater.cpp
  Sandbox.cpp
  Server.cpp
  Session.cpp
  Skills.cpp
  Themes.cpp
  Think.cpp
  Tool.cpp
  ToolLog.cpp
  Toolchain.cpp
  Git.cpp
  Undo.cpp
  Version.cpp
  tools/AskTool.cpp
  tools/BashTool.cpp
  tools/CommitTool.cpp
  tools/FileTools.cpp
  tools/JobTools.cpp
  tools/MemoryTools.cpp
  tools/SearchTools.cpp
  tools/SkillTool.cpp
  tools/TaskTool.cpp
  tools/TodoTool.cpp
)
target_link_libraries(smith_core PUBLIC smith_settings Qt::Core Qt::Network)
target_include_directories(smith_core PRIVATE ${CMAKE_BINARY_DIR}/generated)
add_dependencies(smith_core smith_version)
