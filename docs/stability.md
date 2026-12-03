# Stability

parley is pre-1.0. The stability contract for 0.x:

- The public API may change between minor versions,
  including breaking changes. While the user base is small,
  correctness and diagnostic quality beat backward
  compatibility: wrong behavior is fixed boldly and
  documented as a bug fix, never preserved for
  compatibility.
- Within a minor version (patch releases), the API is
  stable and fixes are behavior-preserving except for
  genuine bug fixes.
- The wire framing (4-byte little-endian length prefix,
  branch index payloads) and the built-in codec encodings
  are part of the compatibility surface: two parley
  versions that frame differently cannot talk. Framing
  changes, if ever needed, land only in minor releases and
  are called out in the changelog.
- C++17 is the baseline and will not be raised in 0.x.
  C++20 features are guarded enhancements only.

1.0.0 will be declared when the API is frozen and the
library has survived real use without serious bugs. From
1.0.0, 1.x releases are additive only; breaking changes
require 2.0.0.
