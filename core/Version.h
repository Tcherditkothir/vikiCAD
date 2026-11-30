#pragma once

namespace viki {

// Version identity of the binary, NOT a hand-typed constant: both strings are
// stamped at configure time from the top-level CMakeLists.txt (the `project(…
// VERSION …)` line) by core/VersionInfo.h.in.
const char* versionString();      // e.g. "0.2.0"
const char* versionSha();         // short commit SHA compiled in, or "unknown"
const char* occtVersionString();  // OCCT version we were built against

} // namespace viki
