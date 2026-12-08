# Stability

parley 1.0.0 freezes the stability surface stated in
this document. The contract from 1.0.0 is:

- 1.x releases are additive only. The public API, the
  wire format, the fingerprint encoding, the hello
  formats, and the diagnostic contract stated below are
  preserved across 1.x releases; breaking changes
  require 2.0.0.
- Patch releases fix bugs. A bug fix may change
  behavior that the specification in `docs/api.md`
  defines as incorrect; such a fix is documented as a
  bug fix in the changelog.
- New API surface may be added in minor releases.
  Additions do not alter the meaning of existing
  protocols, fingerprints, or wire traffic.

## The 1.0.0 stability surface

The following are the stability surface. 1.x releases
preserve them; breaking changes require 2.0.0.

### API surface

Every public name documented in `docs/api.md`:

- Protocol combinators: `send`, `recv`, `select`,
  `offer`, `branch`, `rec`, `var`, `end`, `seq`,
  `dual_t`.
- Endpoints: `endpoint`, `received`, `offered`,
  `handler`, `tagged_handler`, `overloaded`, `make_pair`,
  and the endpoint operations `send`, `recv`, `select`,
  `offer`, `match`, `coerce`, `alive`.
- Loop driver: `loop`, `body`, `loop_body`, `again`,
  `done`, `again_outcome`, `done_outcome`, `loop_outcome`.
- Flow chains: `flow`, `mp_flow`, `flow_chain`,
  `mp_flow_chain`, `flow_step` and their step operations.
- Results and errors: `result`, `error`, `error_info`,
  `to_string`, and the combinators `and_then`,
  `transform`, `or_else`, `map_error`. `error`
  enumerators are append-only: new values are added at
  the end and existing values are never renumbered.
- Codecs: `codec`, `struct_codec`, `memcpy_codec`, the
  built-in codec encodings, and the field framing.
- Subtyping and fingerprints: `is_subtype`,
  `is_subtype_v`, `wire_compatible`, `wire_compatible_v`,
  `payload_subtype`, `payload_subtype_v`,
  `subtype_result_t`, `subtype_fail_kind`,
  `subtype_failure`, `subtype_success`, `assert_subtype`,
  `assert_wire_compatible`, `protocol_fingerprint`,
  `protocol_fingerprint_v`, `label_id`, `label_id_v`,
  `payload_tag`, `payload_tag_v`, `field_tags`,
  `mp_is_subtype`, `mp_is_subtype_v`,
  `mp_wire_compatible`, `mp_wire_compatible_v`,
  `interaction_mapping_equal`,
  `interaction_mapping_equal_v`, `mp_subtype_result_t`,
  `mp_subtype_fail_kind`, `mp_subtype_failure`,
  `mp_subtype_success`, `assert_mp_subtype`,
  `assert_mp_wire_compatible`, `lis_subtype`,
  `lis_subtype_v`, `lwire_compatible`,
  `lwire_compatible_v`, `lsubtype_result_t`,
  `lsubtype_fail_kind`, `lsubtype_failure`,
  `lsubtype_success`, `assert_lsubtype`,
  `assert_lwire_compatible`, `local_fingerprint`,
  `local_fingerprint_v`, `global_fingerprint`,
  `global_fingerprint_v`.
- Handshake: `handshake`, `handshake_as`, `predecessor`,
  `predecessor_t`, `protocol_version`,
  `protocol_version_v`, `negotiated_handshake`,
  `negotiated_endpoint`, `negotiated_generation`,
  `mp_handshake`, `mp_handshake_as`,
  `mp_negotiated_handshake`, `mp_negotiated_endpoint`,
  `global_predecessor`, `global_predecessor_t`,
  `global_protocol_version`,
  `global_protocol_version_v`.
- Transports: `memory_transport`, `make_memory_pair`,
  `recv_status`, `recv_outcome`, `default_max_frame`, and
  the transport contracts (synchronous, asynchronous,
  multiparty) stated in `docs/api.md`.
- Multiparty: `global`, `roles`, `gmsg`, `gchoice`,
  `gbranch`, `grec`, `gvar`, `gend`, `gseq`, `project_t`,
  the local combinators `lsend`, `lrecv`, `lselect`,
  `loffer`, `lbranch`, `lrec`, `lvar`, `lend`, `lseq`,
  `mp_endpoint` (including `coerce` and
  `coerce_local`), `mp_offered`, `mp_memory_hub`,
  `mp_channel`, `make_mp_session`.
- Async (C++20): `async_endpoint`, `async_mp_endpoint`,
  `task`, `sync_wait`, `cancellation_source`,
  `cancellation_token`, `cancellation_registration`,
  `co_loop`, `co_body`, `co_loop_body`, `co_flow`,
  `co_mp_flow`, `co_flow_chain`, `co_mp_flow_chain`,
  `co_handshake`, `co_handshake_as`,
  `co_negotiated_handshake`, `async_negotiated_endpoint`,
  `co_mp_handshake`, `co_mp_handshake_as`,
  `co_mp_negotiated_handshake`,
  `async_mp_negotiated_endpoint`,
  `async_memory_transport`, `async_memory_pair`,
  `async_mp_memory_hub`, `async_mp_channel`,
  `make_async_mp_session`, and the async operation
  semantics (consumption, cancellation, lifetime) stated
  in `docs/api.md`.
- C++20 concepts: `protocol`, `transport`, `subtype_of`,
  `wire_compatible_with`, `mp_subtype_of`,
  `mp_wire_compatible_with`.
- Version: `PARLEY_VERSION`, `PARLEY_VERSION_MAJOR`,
  `PARLEY_VERSION_MINOR`, `PARLEY_VERSION_PATCH`,
  `version_major`, `version_minor`, `version_patch`.

### Wire surface

- Frame format: 4-byte little-endian length prefix,
  branch selections as 4-byte little-endian indices.
- Built-in codec encodings and `struct_codec` field
  framing, including field order.
- The fingerprint encoding (canonical structural
  encoding, payload tags, label ids): two parley
  versions compute the same fingerprint for the same
  protocol and tags. This includes the local and
  global multiparty fingerprint encodings.
- The 22-byte hello format and the handshake acceptance
  rule, and the 32-byte multiparty hello format (22-byte
  shared prefix with the multiparty marker bit, role
  index, local fingerprint) with its acceptance rule.

### Behavioral guarantees

- Protocol misuse fails to compile. Every curated
  diagnostic is pinned by a compile-fail test; the
  existence of a diagnostic for each misuse class is
  guaranteed, its exact wording is not (see below).
- Hostile or broken peers produce error values, never
  undefined behavior: malformed frames, oversized length
  prefixes, out-of-range branch indices, undecodable
  payloads, and invalid handshake hellos are reported
  through `error` / `error_info`. Payloads nested
  deeper than 128 composite codec levels are rejected
  with `error::decode_failed`, and allocation failure
  on a receive path is reported as an error value
  rather than escaping as an exception.
- Transports that violate their contract (byte counts
  outside 1..requested, out-of-range status values,
  synchronous throws at the async boundary) produce
  `error::transport_error`. A transport that reports
  success for bytes it never delivered violates the
  contract in a way indistinguishable from a silent
  peer; the receiving side then observes `peer_closed`
  or `truncated_frame` when the channel closes.
- Endpoint consumption semantics: a failed operation
  consumes the endpoint except `error::would_block`
  from a receive and the sender-side
  `error::frame_too_large` (payload over `MaxFrame`,
  rejected before any byte is written); both leave the
  endpoint alive for a retry. Operations on a consumed
  endpoint return `error::invalid_state`.
- Zero steady-state allocation: after warm-up, endpoint
  operations over `memory_transport` perform no heap
  allocation beyond what the message type itself owns.
  This holds for plain, handshaked, and coerced
  sessions and is pinned by tests.
- Compile-time budget: representative translation
  units compile within the budgets pinned in
  `tests/compile_budget/` (roughly twice the measured
  values at the time of pinning).
- C++17 is the baseline for the core library and will
  not be raised in 1.x. C++20 features are guarded
  enhancements only. The async layer requires C++20
  coroutines; including the async header under an older
  standard is a compile-time error.

## Explicitly not guaranteed

- Anything in namespace `parley::detail`, and macros
  named `PARLEY_DETAIL_*`.
- Endpoint construction helpers that take `detail::`
  types (for example `endpoint::adopt`): they exist
  for the library's own machinery and may change in
  any release.
- The exact wording of `static_assert` diagnostics.
  The misuse classes diagnosed and the requirement
  that misuse fails to compile are guaranteed; the
  message text may be reworded in any release.
- Fingerprint values across major versions. Within
  1.x the encoding is frozen; 2.0.0 may change it.
- The step-list types inside flow chain types
  (`flow_chain<EP, Steps, OrigEP>` and counterparts):
  the chain type names and operations are surface, the
  `Steps` representation is not.
- Compile times beyond the pinned budgets, and
  diagnostic quality of compiler-generated errors
  outside the curated diagnostics.
- The Asio example is example code only: the library
  has no Asio dependency, and the example builds only
  when `PARLEY_BUILD_ASIO_EXAMPLE` is enabled.
- The POSIX sockets and Windows IOCP examples are
  example code only; the library has no dependency on
  either platform API.

## Protocol evolution

The supported evolution path is protocol subtyping with
the version handshake, and negotiated generations where
subtyping does not reach:

- A new protocol generation `P` declares the previous
  generation through `predecessor<P>`. The native
  handshake requires `P` to be wire-compatible with its
  predecessor (subtyping with branch-index alignment),
  checked at compile time, because accepting a
  predecessor peer natively means speaking `P`'s wire
  form to it.
- `handshake<P>` verifies compatibility before any
  session byte through the protocol fingerprint and
  the predecessor's compat fingerprint, so a newer peer
  interoperates with an older one and a mismatched peer
  fails with `error::protocol_mismatch`.
- `negotiated_handshake<P>` reports the generation both
  sides speak and dispatches to that generation's
  endpoint. The negotiated path requires no subtyping
  relation between generations; each generation is
  spoken in full. Adding an operation to the choosing
  side (widening a `select`) is a generation change of
  this kind: the widened protocol is not a subtype of
  its predecessor, and both sides serve the two
  generations through negotiated dispatch. Predecessor
  declarations are per direction: each side declares
  the predecessor of its own view.

Multiparty evolution follows the same structure, with
four contract decisions:

- Roles-list identity: a multiparty session's roles
  list is part of its identity. Role-set evolution
  (adding, removing, or reordering roles between
  generations) is not supported; the multiparty
  handshake rejects peers whose generation has a
  different roles list.
- Width evolution via negotiated generations: the
  multiparty subtyping relation covers wire-equivalent
  payload refinements, continuation refinements,
  recursion refinements, and merge-absorbed changes.
  Width changes at choice points observed by any role
  are outside the relation; they are served by
  `mp_negotiated_handshake`, which speaks each
  generation in full.
- Mid-session multiparty coercion is out of scope:
  `mp_endpoint::coerce<G2>` applies at session start
  only. `coerce_local` replaces the local protocol
  with a wire-compatible one and does not change the
  session's global protocol.
- Fingerprint identity limits: multiparty fingerprints
  identify roles positionally (by index in the roles
  list); role names and recursion label names do not
  contribute. Branch order is significant. Branch
  labels in a fingerprinted protocol always carry
  explicit, distinct label ids (an unassigned or
  duplicated id does not compile), so protocols
  differing in label identity fingerprint
  differently. Payload tags follow the binary
  customization points: protocols differing only in
  same-underlying enum payloads fingerprint equally
  unless distinct tags are assigned.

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
