# Changelog

## 1.0.1

Bug-fix release from a post-1.0.0 adversarial audit of
the hostile-peer surface. No API additions; the wire
format, framing, codec encodings, and both hello
formats are unchanged. One fingerprint value changes
as a bug fix (see Fixed).

### Fixed

- Async multiparty `co_select` with an empty recipient
  set read out of bounds. Projection yields
  `lselect<roles<>, ...>` when no non-selector role
  needs notification; the async send driver indexed
  its peer list unchecked and read `send_peers[0]` on
  an empty vector instead of completing the selection
  (regression 022).
- The synchronous multiparty handshake accepted
  out-of-range receive byte counts. A transport
  reporting `{bytes, 0}` looped the hello exchange
  forever, and an overcount parsed a hello from an
  unfilled buffer. Both now yield
  `error::transport_error`, matching the frame reader
  and the async handshake (regression 023).
- Recursive codec decode had no depth budget. A
  hostile payload nested through a recursive message
  type (`struct Node { std::vector<Node> children; }`)
  recursed once per nesting level and overflowed the
  stack instead of returning `error::decode_failed`.
  The built-in composite codecs now reject payloads
  nested deeper than 128 composite levels, which also
  bounds the destruction depth of accepted values
  (regression 024).
- `payload_tag<std::vector<std::uint8_t>>` collided
  with `payload_tag<std::vector<char>>`: the element
  arithmetic tag assigns one kind to `char`,
  `signed char`, and `unsigned char`, although
  `vector<uint8_t>` encodes as raw bytes and
  `vector<char>` as a count plus framed elements.
  Protocols differing only in that payload shared a
  fingerprint and handshaked as each other.
  `vector<uint8_t>` payloads now carry a distinct
  tag; fingerprints of protocols using them change.
  The previous values claimed two different encodings
  were one, so this is a bug fix under the patch
  policy in `docs/stability.md`. Peers on 1.0.0 and
  1.0.1 interoperate except where a protocol uses a
  `vector<uint8_t>` payload (directly or as a struct
  field); those protocols must upgrade both sides
  (regression 025).
- Allocation failure on receive paths escaped as
  `std::bad_alloc`: the frame reader's buffer resize,
  the `std::string` and `std::vector<std::uint8_t>`
  decoders, and the async receive driver's payload
  resize inside a transport completion. Receive-path
  allocation failure is now an error value throughout
  (`error::transport_error` for frame assembly,
  `error::decode_failed` for decoding), including
  allocation failure inside user codecs reached
  through the built-in field decoding (regression
  026).
- The installed-package example in the README
  requested parley 0.8, and the CI coverage statement
  claimed MSVC on C++23; both now state the current
  facts. The CMake package version compatibility is
  SameMajorVersion (was SameMinorVersion), matching
  the additive-only 1.x line, and the install rules
  install `LICENSE` and `NOTICE` alongside the
  package config.

## 1.0.0

1.0.0 freezes the API and wire surface that 0.9.0
shipped; it contains no code changes beyond the
version bump. From 1.0.0, 1.x releases are additive
only and breaking changes require 2.0.0. The frozen
surface is stated in `docs/stability.md`: every public
name in `docs/api.md`, the wire format and framing, the
codec encodings, the fingerprint encoding and values,
both hello formats, and the curated diagnostic texts
for the pinned compile-fail cases.

The freeze follows the 0.8.0 validation round (a
dogfood service built from the public API and docs
only, a real-socket hostile-peer suite, committed fuzz
corpora) and the 0.9.0 closure of the last open design
question (explicit branch-label ids in fingerprinted
protocols). Performance claims and their measurement
methodology are stated in `docs/performance.md`.

## 0.9.0

Fingerprinted protocols require explicit branch-label
ids, and the benchmark suite moves to Google
Benchmark. The wire format, framing, codec encodings,
fingerprint encoding, and both hello formats are
unchanged: fingerprint values are identical to 0.8.0
for protocols that already assigned label ids, and a
0.9.0 peer interoperates with a 0.8.0 peer when both
sides assign the same ids. Protocols that relied on
the implicit label id no longer compile on
fingerprint paths (see Changed).

### Changed

- Explicit `label_id` requirement (breaking,
  compile-time): a branch label in a protocol whose
  fingerprint is computed — binary and multiparty
  handshakes, negotiated-generation dispatch, and
  direct `protocol_fingerprint_v`,
  `global_fingerprint_v`, or `local_fingerprint_v`
  instantiation — must have an explicit
  `parley::label_id<L>` specialization. A missing
  specialization is a compile-time error naming the
  label and the assignment form; two distinct labels
  in one protocol assigned the same id are likewise
  rejected. In 0.8.0 an unassigned label contributed
  id 0, so two protocols differing only in
  branch-label identity could share a fingerprint and
  handshake as each other (regression 021). Migration:
  add one specialization per branch label with an id
  distinct from the protocol's other labels, for
  example
  `template <> struct parley::label_id<MyLabel> : std::integral_constant<std::uint64_t, 1> {};`
  Id 0 is permitted when assigned explicitly and
  uniquely; the same label type may recur across
  branches. Protocols that are never fingerprinted
  (for example `make_pair` in-memory sessions) are
  unaffected and need no ids.
- Benchmark methodology: the hand-rolled timing
  harness under `bench/` is replaced by Google
  Benchmark v1.9.4 (CMake FetchContent; Meson wrap,
  XMake package, and Bazel `google_benchmark` module
  at the same version). Payload verification,
  parley/baseline checksum agreement, and allocation
  counting remain as a verification layer inside the
  benchmark binary; ctest runs a short smoke
  invocation. `tools/run_bench.py` records results
  as JSON with environment metadata, and
  `tools/compare_bench.py` diffs two result files
  with a regression threshold. `docs/performance.md`
  is restructured as claim substantiation with
  numbers re-measured under the new methodology.
  This is not an API change.

### Fixed

- `PARLEY_VERSION_MINOR` read 7 in the 0.8.0 headers
  while `PARLEY_VERSION` read `"0.8.0"`; the version
  macros now agree with the version string.

## 0.8.0

Validation round: an end-to-end example application,
real-socket hostile-peer tests, a libFuzzer campaign
with committed seed corpora, and measured performance
characterization. The wire format, framing, codec
encodings, fingerprint encoding, and both hello
formats are unchanged; a 0.8.0 peer interoperates with
a 0.7.0 peer.

### Added

- `transport()` accessors on `endpoint`,
  `mp_endpoint`, `async_endpoint`, and
  `async_mp_endpoint`, returning the owned transport
  for transport-level control (socket options,
  shutdown from another thread, deadlines).
- Payload tag derivation: when `codec<T>` derives
  from `struct_codec<T, Fields...>`, `payload_tag<T>`
  derives from the field types in declaration order.
  An explicit `payload_tag<T>` specialization takes
  precedence.
- `memory_transport::set_blocking(bool)` and
  `blocking()`: non-blocking receives report
  `would_block` when no byte is available and the
  peer is open.
- `examples/kv_service`: a key-value service over
  POSIX TCP (authentication, pipelined requests,
  server-push notifications, negotiated v1/v2
  generations) with a ctest-registered self-test.
- Real-socket hostile-peer tests over loopback TCP
  (POSIX): reset, half-close, trickle, stall,
  garbage, oversized frames, cancellation, and
  handshake abuse against the synchronous and
  asynchronous endpoints.
- Minimized libFuzzer seed corpora under
  `fuzz/corpus/` and `fuzz/corpus_handshake/`.
- `bench/` performance characterization
  (`PARLEY_BUILD_BENCH`, on by default for top-level
  builds; ctest runs a smoke invocation) and
  `docs/performance.md`.

### Changed

- Sender-side `frame_too_large` is non-consuming:
  a send whose encoded payload exceeds `MaxFrame`
  returns `frame_too_large` before any byte is
  written and leaves the endpoint alive, so the send
  may be retried with a smaller payload. Applies to
  `send`, `send_to`, `co_send`, and `co_send_to`.
  A `frame_too_large` reported for a received frame
  remains consuming. In 0.7.0 the sender-side
  failure consumed the endpoint.
- Diagnostics: negotiated-handshake misuse reports
  the predecessor diagnostic without an
  endpoint-protocol cascade; `recv` at an offer head
  reports the head-kind diagnostic without a codec
  cascade; a loop match missing a handler reports
  the coverage diagnostic without a loop-shape
  cascade. Select/offer width subtype diagnostics
  name negotiated generations as the remedy for
  protocol evolution.
- `codec<std::string>::encode_into`,
  `codec<std::vector<std::uint8_t>>::encode_into`,
  and little-endian field appends copy with
  `memcpy`/indexed writes instead of element-wise
  insertion; encodings are unchanged.

### Fixed

- `sync_wait` data race on cross-thread completion:
  the task final awaiter published completion before
  its last promise access, so `sync_wait` could
  return and destroy the task while the completing
  thread still read the promise. The final awaiter
  now captures the continuation and sync state
  before publishing completion. Found by the
  real-socket hostile suite under ThreadSanitizer.

## 0.7.0

Multiparty subtyping, negotiated generations, and
transport examples. The binary wire format, framing,
codec encodings, fingerprint encoding, and the 22-byte
binary hello are unchanged; a 0.7.0 binary peer
interoperates with a 0.6.0 peer. The 32-byte
multiparty hello is new.

### Added

- Restricted multiparty subtyping:
  `mp_is_subtype_v`, `mp_wire_compatible_v`,
  `interaction_mapping_equal_v`, the local relation
  (`lis_subtype_v`, `lwire_compatible_v`), failure
  records (`mp_subtype_result_t`,
  `mp_subtype_fail_kind`, `lsubtype_result_t`), and
  curated diagnostics naming the failing role and
  mismatch kind. Width changes at observed choice
  points are rejected; width evolution is served by
  negotiated generations.
- Multiparty coercion: `mp_endpoint::coerce<G2>()`
  (session start) and `coerce_local<NewLocal>()`, with
  async parity. Coerced sessions produce transport
  bytes identical to uncoerced sessions.
- Multiparty fingerprints and handshake:
  `global_fingerprint_v`, `local_fingerprint_v`,
  `global_predecessor`, `global_protocol_version`,
  `mp_handshake`, `mp_handshake_as`, and
  `mp_negotiated_handshake` returning
  `mp_negotiated_endpoint` with generation dispatch.
  Async parity: `co_mp_handshake`, `co_mp_handshake_as`,
  `co_mp_negotiated_handshake`,
  `async_mp_negotiated_endpoint`.
- Binary negotiated-generation dispatch:
  `negotiated_handshake` returning
  `negotiated_endpoint` (`generation()`, `dispatch()`),
  with async parity (`co_negotiated_handshake`,
  `async_negotiated_endpoint`). The
  `protocol_evolution` example uses dispatch.
- Symmetric enum payload subtyping: the built-in
  `payload_subtype` holds in both directions between
  an enum and its underlying type.
- Transport examples: `posix_sockets` (blocking TCP,
  loopback self-test mode) and `windows_iocp`
  (overlapped I/O on an I/O completion port).
- Mixed-generation chaos scenarios on the simulnetx
  multiparty hub, hostile-peer tests for the
  multiparty hello, and multiparty hello fuzzing.

### Changed

- Projection offer merge (behavior change): merging
  offers during projection now matches branches by
  label and requires identical label sequences.
  Protocols in this class previously passed projection
  and failed late, at endpoint use, with a malformed
  local protocol; they now report "not projectable"
  at projection time (regression 015). No
  currently-working protocol changes behavior.
- The native handshake predecessor requirement is
  tightened from subtyping to wire compatibility
  (binary `handshake` / `co_handshake` and multiparty
  `mp_handshake` / `co_mp_handshake`): accepting a
  predecessor peer natively speaks the current wire
  form, which requires branch-index alignment.
  Declarations that relied on subtyping without index
  alignment now fail to compile; the negotiated
  handshake serves those generations in full.

### Fixed

- Default-constructed `mp_endpoint` and
  `async_mp_endpoint` reported alive; operations on
  them now return `error::invalid_state`
  (regression 017).

## 0.6.0

Hardening round toward 1.0.0: API freeze audit,
adversarial testing expansion, diagnostics
completeness, multiparty chaos tests, and a
compile-time budget. The wire format, framing, and
fingerprint encoding are unchanged; a 0.6.0 peer
interoperates with a 0.5.0 peer.

Breaking changes (pre-1.0 bold fixes; each is a
compile-time or error-value change, never a wire
change):

- Degenerate protocol shapes are rejected at compile
  time: a bare `branch<...>` / `lbranch<...>` outside
  a choice, and empty `select<>` / `offer<>` /
  `lselect<>` / `loffer<>` / `gchoice<>` no longer
  form valid protocols (regression 014).
- `parley::seq_t` is removed; `seq` is the
  composition alias. `seq_impl` moved to
  `parley::detail`, matching `gseq_impl` and
  `lseq_impl`.
- The subtype failure records moved from
  `parley::detail` to `parley::`: `subtype_fail_kind`,
  `subtype_failure`, `subtype_success`. Code naming
  the `detail::` forms must update.
- The subtype depth budget is 128 assumed state pairs
  (was 512), so over-deep checks report the parley
  diagnostic instead of a compiler
  instantiation-depth error.
- `result<T, E>` combinators preserve a custom error
  type `E` through `and_then`, `transform`, `or_else`,
  and `map_error`; `transform` no longer resets `E` to
  `parley::error`. A chain that changes the error type
  is a compile-time error (regression 006).
- `memory_transport::send_bytes` returns false after
  `close()` (regression 010).
- Async operations contain synchronous transport
  throws as `error::transport_error`, and a duplicate
  completion no longer overwrites the first outcome
  (regression 013).

Fixed:

- Sender frame limit: with `MaxFrame` above the wire
  limit, an over-limit payload passed the check and
  its length was truncated on the wire; the effective
  limit is now `min(MaxFrame, 0xffffffff)`
  (regression 007).
- `codec<std::vector<T>>::decode` bounds the element
  count by the full field size before reserving, maps
  allocation failure to `decode_failed`, and decodes
  into a heap element slot so the decode frame is not
  sized by `sizeof(T)` (regression 008).
- An out-of-range `recv_status` from a transport is
  `error::transport_error` instead of falling through
  the receive loop (regression 009).
- Out-of-range multiparty hub roles yield a closed
  channel instead of indexing hub state out of bounds
  (regression 011).
- A moved-from async awaitable resumes with
  `error::invalid_state` instead of dereferencing null
  operation state (regression 012).
- Diagnostics shadowed by harder errors are now
  curated: bare-branch heads, loop bodies returning
  non-outcome values, and `recv_then` continuations
  returning plain values report their dedicated
  messages.

Added:

- Hostile-peer test suites (sync, async, multiparty):
  truncation at every frame boundary, branch-index
  violations, label payload confusion, handshake
  abuse, adversarial codec payloads, lying transports,
  and endpoint reuse after every error class.
- `fuzz_handshake` libFuzzer target for the hello
  parser, with a generated seed corpus
  (`gen_handshake_corpus`). Local session: 486191
  runs, no crashes.
- Multiparty chaos tests over a three-node simulnetx
  TCP mesh: per-link loss/reorder/jitter profiles,
  determinism double-runs with pinned trace hashes,
  and a logger node-death scenario.
- Compile-time budgets: representative translation
  units (binary protocol, multiparty projection,
  async chain, subtyping) with pinned wall-time
  budgets under `PARLEY_COMPILE_BUDGET`.
- 79 compile-fail cases; the suite now pins 121
  curated diagnostics.
- A handshake steady-state allocation pin: handshaked
  sessions allocate zero after warm-up, as plain
  sessions do.
- `docs/stability.md` rewritten as the 1.0.0 contract
  draft: enumerated stability surface and explicit
  non-guarantees. `docs/api.md` documents every public
  name.

## 0.5.0

Protocol subtyping and version handshake. No breaking
changes; framing and existing diagnostics are unchanged.
The license change below takes effect with this
release.

Build system:

- CMakeLists.txt split into internal modules under
  `cmake/` (options, warnings, sanitizers, tests,
  examples, fuzz, install). Behavior is unchanged:
  target lists, test lists, compile commands, and the
  installed file set are identical.
- Headers install through a `FILE_SET HEADERS` file
  set on CMake 3.23 and later; earlier versions keep
  the previous install path. The CMake minimum
  remains 3.16.
- Bazel (Bzlmod), Meson, and XMake builds added. Each
  provides the header-only library target and runs
  the unit and async test suites; the compile-fail
  harness and the simulnetx chaos tests remain
  CMake-only.
- Fixed an MSVC C4702 unreachable-code error in the
  handshake acceptance check, and C++17-illegal
  structured-binding captures in the handshake tests
  and the protocol_evolution example.

Added:

- Protocol subtyping: `parley::is_subtype_v<P, Q>`
  (Gay-Hole rules: send covariant, recv contravariant,
  select narrows, offer widens, coinductive recursion),
  `parley::wire_compatible_v<P, Q>` (subtyping with
  branch-index alignment), and the `payload_subtype`
  customization point (identity, `bool -> uint8_t`, and
  enum -> underlying defaults). Curated compile-time
  diagnostics per failure class; C++20 concepts
  `subtype_of` and `wire_compatible_with` mirror the
  traits. Binary protocols only; multiparty subtyping
  is not provided.
- `endpoint::coerce<Q>()` and
  `async_endpoint::coerce<Q>()`: rewrap an endpoint
  under a wire-compatible subtype with no I/O and no
  allocation; coerced sessions are byte-identical to
  uncoerced ones.
- Protocol fingerprints:
  `parley::protocol_fingerprint_v<P>` (FNV-1a over a
  canonical structural encoding, identical across
  compilers), with `label_id` and `payload_tag`
  customization points and `field_tags` for struct
  payloads.
- Version handshake: `parley::handshake<P>(transport)`
  and `parley::handshake_as<P, Q>(transport)` exchange
  a 22-byte hello (magic, version, fingerprint, compat
  fingerprint) before any session byte. `predecessor<P>`
  declares the previous generation (compile-checked:
  `P` must be a subtype of it); `protocol_version<P>`
  is carried for diagnostics. `co_handshake` and
  `co_handshake_as` are the async forms, with
  cancellation support.
- `error::protocol_mismatch` (appended; existing values
  unchanged). `error_info` carries the low 32 bits of
  the expected and received fingerprints.

Fixed:

- `result<void, E>` failed to compile when constructed
  from a custom error enum; the error constructor now
  assigns the error context under `if constexpr`, as
  `result<T, E>` already did. Regression 005 covers it.

Changed:

- License changed to Apache-2.0 only (previously MIT
  OR Apache-2.0). Releases up to v0.4.0 remain
  available under their original terms.

Tests:

- Deterministic chaos tests over simulnetx (opt-in,
  `PARLEY_BUILD_SIM_TESTS`): seeded loss/reorder/jitter,
  node-death, cancellation, and version-handshake
  scenarios for the async transport seam. Test
  infrastructure only; the library API is unchanged by
  the chaos tests themselves.

## 0.4.0

Async flow chains and error-handling abstraction. No
breaking changes; framing, diagnostics, and error
context are unchanged.

Added:

- `parley::co_flow(ep[, token])` and
  `parley::co_mp_flow(ep[, token])`: async operations
  written as one chain expression. `send`/`select`
  (multiparty: `send_to`/`select`) steps continue the
  chain; `recv`/`offer`/`match` (multiparty:
  `recv_from`/`offer`/`match`) are terminal;
  `recv_then` continues from a received message.
  Awaiting a chain yields the last step's result. The
  first failure short-circuits the chain without
  touching the transport, one cancellation token
  applies to every step, and protocol misuse keeps the
  raw operations' compile-time diagnostics. Each step
  is a coroutine frame awaiting the previous step.
- `result::or_else(f)` and `result::map_error(f)` for
  `result<T>` and `result<void>`: error-path chaining
  and error-context transformation, complementing
  `and_then`/`transform`.
- `examples/async_asio_ping_pong.cxx`: a ping-pong
  protocol over loopback TCP with standalone Asio. The
  transport wraps `asio::ip::tcp::socket`
  (`async_write`/`async_read_some`/`cancel`), and
  `io_context` drives the endpoint coroutines. Builds
  only with `-DPARLEY_BUILD_ASIO_EXAMPLE=ON` (fetches
  Asio 1.32.0); CI builds it in the gcc and MSVC C++20
  jobs.

Changed:

- Frame validation for hostile input (length limit,
  truncated/closed mapping, byte-count contract,
  branch-index frames, decode context) is defined once
  in `parley/framing.hxx` and shared by the
  synchronous frame reader, the endpoint cores, and
  the async operation state machine. Error codes and
  `error_info` fields are unchanged.
- Examples write sequential operations as flow chains
  and use `and_then`/`transform` at result boundaries
  instead of manual `error_info` propagation.
- Documentation corrected: `asio::awaitable` restricts
  `co_await` to Asio async operations, so Asio
  integration is at the transport seam, not by
  `co_await` of parley operations inside
  `asio::awaitable`.

## 0.3.1

Changed:

- Internal header organization: `parley/async.hxx` is
  now an umbrella over `async_task.hxx`,
  `async_cancellation.hxx`, `async_core.hxx`,
  `async_endpoint.hxx`, `async_loop.hxx`, and
  `async_mp_endpoint.hxx`, each usable on its own. The
  offer and match machinery shared by the synchronous,
  multiparty, and async endpoints is unified in
  `parley/match_machinery.hxx`; `task<T>`/`task<void>`
  share one implementation, and the in-memory async
  transports share one mailbox type. No API, diagnostic,
  or behavior change.

## 0.3.0

Coroutine async layer (C++20). No breaking changes; the
core library remains C++17.

Added:

- `parley/async.hxx`: `async_endpoint<P, T>` with
  awaitable operations `co_send`, `co_recv`, `co_select`,
  `co_offer`, and `co_match` (handlers may return
  `task<U>` or plain values; loop-outcome unification as
  in `match`), plus `co_loop`/`co_body<R>` loop drivers.
  Diagnostics, consumption semantics, framing, and error
  context mirror the synchronous endpoint; async and
  synchronous peers interoperate on the wire.
- Runtime-agnostic async transport contract:
  `async_send`/`async_recv` with exactly-once completions
  on any thread (inline completion included), partial
  reads looped by parley, optional `abort()` for
  cancellation. Multiparty form: `async_send_to`/
  `async_recv_from`.
- `async_mp_endpoint<G, Role, T>` with `co_send_to`,
  `co_recv_from`, `co_select`, `co_offer`, `co_match`;
  selections are sent to every recipient role.
- Cancellation: `cancellation_source`/`cancellation_token`
  passed per operation. Cancellation fails the operation
  with the new `error::cancelled` (appended to the error
  enum; existing values unchanged) and consumes the
  endpoint. `cancel()` is thread-safe.
- `parley::task<T>` (minimal lazy coroutine type) and
  `sync_wait`. parley awaitables are plain standard
  awaitables and work inside other runtimes' coroutine
  types.
- In-memory async transports: `async_memory_transport`
  with `async_memory_pair<P>()`, and
  `async_mp_memory_hub`/`async_mp_channel` with
  `make_async_mp_session<G>()` (inline completions).
- C++20 gating: the umbrella header includes the async
  header when coroutines are available; including it
  under C++17 is a compile-time error naming the
  requirement. CMake builds async tests and examples
  only at C++20 or later.
- Examples: `async_ping_pong`, `async_file_transfer`
  (the latter defines an executor and queued pipe
  transport showing the adapter pattern).

## 0.2.0

Multiparty sessions, a wider codec set, and a hardened
runtime core.

Added:

- Multiparty session types: `global<roles<R...>, Body>`
  with `gmsg`/`gchoice`/`gbranch`/`grec`/`gvar`/`gend`
  and `gseq` sugar; `project_t<G, Role>` projection with
  merge (identical types, branch-wise offers, merged
  continuations, inserted selection offers) and a curated
  diagnostic for choices a role cannot learn;
  `mp_endpoint<G, Role, Transport>` with `send_to`,
  `recv_from`, `select`, `offer`, `match`;
  `mp_memory_hub`/`mp_channel` and `make_mp_session<G>()`
  (blocking and non-blocking forms).
- Codecs for `std::vector<T>`, `std::optional<T>`,
  `std::array<T, N>`, enumerations, `std::pair`, and
  `std::tuple`, all using length-prefixed field framing.
- `parley::struct_codec<T, &T::field...>` derives a codec
  from member pointers.
- `encode_into` and a fixed-size codec path
  (`encoded_size`/`encode_fixed`); endpoint operations
  allocate nothing in steady state after warm-up.
- Error context: `result::error_info()` and
  `to_string(error_info)`.
- `parley::loop(endpoint, body)` O(1)-stack loop driver
  with `again`/`done`/`loop_outcome`.
- `result::and_then`/`transform`, `[[nodiscard]]` on
  results and operations, `parley::handler<Label>(fn)`
  tagged handlers, `match` flattening of `result`-returning
  handlers, and `send` accepting arguments constructible
  to the message type.
- Flow chains: `parley::flow(ep)` and `parley::mp_flow(ep)`
  sequence endpoint operations with error short-circuiting;
  `flow_step` carries value, retryable (`would_block`, the
  endpoint retained for `retry()`), and failed states;
  `recv_then` continues from a received message;
  `transform` maps step values.
- `parley::body<R>(lambda)` loop-body wrapper: no trailing
  return type; `again`/`done`/error/flow-step returns are
  converted to `result<loop_outcome<EP, R>>`.
- `match` loop-outcome unification: handlers may mix
  `again(...)`, `done(value)`, errors, and
  `result<loop_outcome<EP, R>>`; `R` is deduced and a
  disagreement on `R` is a single compile-time error.
- Value-form role and label arguments:
  `send_to(Role{}, msg)`, `recv_from(Role{})`, and
  `select(Label{})` on endpoints and chains. The template
  forms remain available.
- The `flow_tour` example.
- `error::would_block` and the `recv_outcome` receive
  contract: a would-block receive does not consume the
  endpoint and may be retried; frame assembly resumes
  mid-frame.
- Sender-side frame-limit checks; one `send_bytes` call
  per frame; `framing.hxx` split out of the memory
  transport.
- Verification: `fuzz_frame` libFuzzer target
  (`PARLEY_FUZZING`), 50 generated property protocols,
  allocation-counting tests, regression tests 001-004.

Breaking changes:

- The default memcpy codec is removed. Types without a
  codec are rejected at compile time; memcpy encoding is
  the explicit opt-in `parley::memcpy_codec<T>`. Migrate
  message structs to `struct_codec`.
- `recv`/`recv_from` return `received<Msg, Endpoint>`
  (`msg`/`next` members; structured bindings still work)
  instead of `std::pair`.
- Transport `recv_bytes`/`recv_from` return
  `recv_outcome` instead of a byte count.
- `long double` messages are rejected at compile time
  (the 0.1 arithmetic codec overflowed its bit buffer for
  `long double`); specialize `codec<T>` to send one.

Fixed:

- Sender-side `frame_too_large` was not checked: an
  oversized payload was written and only rejected by the
  peer.
- Recursive loop drivers overflowed the stack after
  roughly 50,000 iterations; `parley::loop` is O(1).

## 0.1.1

- Fix the compile-fail test harness under MSVC: a bare
  `cl.exe` invocation does not know where the standard
  library headers live, so the harness now builds each
  misuse source as a one-file CMake project with the
  outer build's generator, compiler, and standard.
- Fix two MSVC diagnostics that buried the curated
  static_asserts: `match()` with a missing branch
  handler now reports "parley: offer handler missing"
  instead of a hard error inside `invoke_result_t`
  instantiation, and `send()` on an ended protocol now
  reports "parley: protocol has ended" instead of a
  message-type mismatch. No API or behavior change for
  valid programs.

## 0.1.0

First release: binary (two-party) session types for C++17.

- Protocol combinators: `send`, `recv`, `select`, `offer`,
  `branch`, `rec`, `var`, `end`, with `seq` composition
  sugar and `dual_t` duality (an involution).
- Move-only endpoints whose type is the protocol state;
  wrong order, wrong message type, unknown select label,
  missing offer handler, use after `end`, non-dual pairing,
  and unguarded recursion are compile-time errors with
  curated diagnostics, pinned by a compile-fail test
  harness.
- Length-prefixed framing over user transports with a
  configurable frame limit; branch selections as index
  frames; hostile-peer inputs (truncated frames, oversized
  lengths, unknown branch labels) return error values.
- `codec<T>` customization point; portable fixed-width
  little-endian arithmetic encoding; raw string/byte
  codecs; documented same-architecture memcpy codec for
  other trivially copyable types.
- `memory_transport` pair and `make_pair` for tests and
  examples; four examples (ping-pong, auth/query loop,
  file transfer, order protocol) built and run in CI.
- C++20 concepts (`protocol`, `transport`) as a guarded
  enhancement layer; the core is C++17.
