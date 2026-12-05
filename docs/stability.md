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

## Protocol evolution

The supported evolution path is protocol subtyping with
the version handshake (0.5.0):

- A new protocol generation `P` declares the previous
  generation through `predecessor<P>`; the declaration
  requires `P` to be a subtype of its predecessor
  (internal choice narrows, external choice widens,
  payloads vary by the wire relation), checked at
  compile time.
- `handshake<P>` verifies compatibility before any
  session byte through the protocol fingerprint and
  the predecessor's compat fingerprint, so a newer peer
  interoperates with an older one and a mismatched peer
  fails with `error::protocol_mismatch`.
- The fingerprint encoding (canonical structural
  encoding, payload tags, label ids) and the 22-byte
  hello format are part of the wire compatibility
  surface: two parley versions compute the same
  fingerprint for the same protocol and tags. Encoding
  changes, if ever needed, land only in minor releases
  and are called out in the changelog.

Branch order remains part of the wire format of a
protocol: a branch selection travels as the branch's
index, its position in the order branches are written
in the protocol type. Append-only evolution stays
compatible within the subtyping rules:

- New branches are added at the end of a choice. Existing
  branches keep their positions and indices.
- Branches are not inserted, removed, or reordered.

A peer running the older protocol that receives a new
branch index rejects it with `error::protocol_violation`
(the received index and the branch count are reported in
the error context), so an append-only extension fails
cleanly at the choice point instead of desynchronizing
the stream. The same rule applies to `struct_codec` field
order and to the field order of composite codecs: fields
are positional, and compatible evolution appends fields
only when both peers decode the extended form.
- C++17 is the baseline and will not be raised in 0.x.
  C++20 features are guarded enhancements only.
- The async layer requires C++20 coroutines. The core
  library remains C++17; including the async header
  under an older standard is a compile-time error. The
  async transport contract (operations, exactly-once
  completion, optional `abort()`), the cancellation
  semantics, and the lifetime contract in
  `docs/api.md` are part of the compatibility surface.
- The flow chains (`flow`, `mp_flow`, `co_flow`,
  `co_mp_flow`) and the `result` combinators
  (`and_then`, `transform`, `or_else`, `map_error`)
  are part of the public API surface.
- The Asio example is example code only: the library
  has no Asio dependency, and the example builds only
  when `PARLEY_BUILD_ASIO_EXAMPLE` is enabled.
- `error` enumerators are append-only: new values are
  added at the end and existing values are never
  renumbered. `error::cancelled` was added in 0.3.0;
  `error::protocol_mismatch` was added in 0.5.0.
- The subtyping traits (`is_subtype_v`,
  `wire_compatible_v`, `payload_subtype`), endpoint
  coercion, protocol fingerprints (`protocol_fingerprint_v`,
  `label_id`, `payload_tag`), and the handshake
  (`handshake`, `handshake_as`, `co_handshake`,
  `co_handshake_as`, `predecessor`, `protocol_version`)
  are part of the public API surface from 0.5.0.

1.0.0 will be declared when the API is frozen and the
library has survived real use without serious bugs. From
1.0.0, 1.x releases are additive only; breaking changes
require 2.0.0.
