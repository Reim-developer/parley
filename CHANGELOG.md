# Changelog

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
