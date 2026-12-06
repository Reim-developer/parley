#pragma once

// parley version. The macros follow the library's semantic
// version; PARLEY_VERSION is the same version as a string.

#define PARLEY_VERSION_MAJOR 1
#define PARLEY_VERSION_MINOR 0
#define PARLEY_VERSION_PATCH 0
#define PARLEY_VERSION "1.0.0"

namespace parley {

inline constexpr int version_major = PARLEY_VERSION_MAJOR;
inline constexpr int version_minor = PARLEY_VERSION_MINOR;
inline constexpr int version_patch = PARLEY_VERSION_PATCH;

}  // namespace parley
