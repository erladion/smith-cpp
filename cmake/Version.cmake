# Writes OUT, a header defining SMITH_BUILD_VERSION, from `git describe` in SOURCE:
#   0.2.0                    on the v0.2.0 tag
#   0.2.0-14-g1a2b3c4        14 commits after it
#   0.1.0-g1a2b3c4           no release tag yet: FALLBACK and the commit
# with -dirty when there are uncommitted changes. FALLBACK alone without git.
# Run at every build; OUT is only rewritten when the version changes.

set(version "${FALLBACK}")
if(GIT)
  execute_process(
    COMMAND "${GIT}" describe --tags --match "v[0-9]*" --dirty --always
    WORKING_DIRECTORY "${SOURCE}"
    OUTPUT_VARIABLE described
    RESULT_VARIABLE failed
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
  if(NOT failed AND described)
    if(described MATCHES "^v([0-9].*)$")
      set(version "${CMAKE_MATCH_1}")
    else()
      set(version "${FALLBACK}-g${described}")
    endif()
  endif()
endif()

set(content "#pragma once\n#define SMITH_BUILD_VERSION \"${version}\"\n")
set(old "")
if(EXISTS "${OUT}")
  file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL content)
  file(WRITE "${OUT}" "${content}")
endif()
