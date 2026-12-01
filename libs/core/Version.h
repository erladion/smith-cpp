#pragma once

#include <QString>

namespace Smith {

// The version this build reports: "0.2.0" on a release tag, "0.2.0-14-g1a2b3c4" after it,
// ending in "-dirty" with uncommitted changes (see cmake/Version.cmake).
QString version();

} // namespace Smith
