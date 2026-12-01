#include "core/Version.h"

// Generated at each build; only this file recompiles when the version changes.
#include "core/BuildVersion.h"

namespace Smith {

QString version() {
  return QStringLiteral(SMITH_BUILD_VERSION);
}

} // namespace Smith
