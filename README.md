# parley

Header-only C++ session-types library. A communication
protocol is expressed as a type; protocol violations are
compile-time errors.

## Requirements

- C++17 or later. C++20 concepts are used where available
  as an enhancement layer; no feature requires them. The
  async (coroutine) layer requires C++20.
- One of the supported build systems below, or direct use
  of the headers under `include/parley/`.

## Consuming

### CMake: installed package

CMake 3.16 or later:

```cmake
find_package(parley 1.0 REQUIRED)
target_link_libraries(your_target PRIVATE parley::parley)
```

The package config uses SameMajorVersion compatibility:
`find_package(parley 1.0)` accepts any 1.x release and
rejects 2.0. The 1.x line is additive only, so a newer
1.x package satisfies an older 1.x request.
The `parley::parley` target propagates the C++17
requirement to consumers.

### CMake: FetchContent

```cmake
include(FetchContent)
FetchContent_Declare(parley
    GIT_REPOSITORY https://github.com/Reim-developer/parley
    GIT_TAG v1.0.0)
FetchContent_MakeAvailable(parley)
target_link_libraries(your_target PRIVATE parley::parley)
```

As a subproject, parley builds only the library target:
tests, examples, and install rules default to off.

### Bazel

Bzlmod (Bazel 7 or later), via a git override until
parley is published to a registry:

```python
bazel_dep(name = "parley", version = "1.0.0")
git_override(
    module_name = "parley",
    remote = "https://github.com/Reim-developer/parley",
    tag = "v1.0.0",
)
```

```python
cc_library(
    name = "your_target",
    deps = ["@parley//:parley"],
)
```

The toolchain must provide C++17 or later (C++20 for the
async layer), for example via `--cxxopt=-std=c++17`.

### Meson

As a subproject (wrap or `subprojects/parley`):

```meson
parley_dep = dependency('parley')
```

Installed builds also provide a pkg-config file
(`pkg-config --cflags parley`). Tests and examples are
opt-in: `-Dtests=true`, `-Dexamples=true`.

### XMake

From a checkout, vendored or as a submodule:

```lua
includes("parley")
target("your_target")
    add_deps("parley")
```

Building parley's own targets from a checkout:
`xmake f --tests=y --examples=y`, then `xmake build`
and `xmake test`.

The compile-fail test harness and the simulnetx chaos
tests are CMake-only; the other build systems run the
unit and async test suites.

## Quick start

```cpp
#include <parley/parley.hxx>

struct Loop {};
struct Ping { std::uint32_t n; };
struct Pong { std::uint32_t n; };

using ping_pong = parley::rec<
    Loop, parley::send<Ping, parley::recv<Pong, parley::var<Loop>>>>;

template <>
struct parley::codec<Ping> : parley::struct_codec<Ping, &Ping::n> {};

template <>
struct parley::codec<Pong> : parley::struct_codec<Pong, &Pong::n> {};

int main() {
    auto [a, b] = parley::make_pair<ping_pong>();

    auto sent = parley::flow(std::move(a)).send(Ping{1}).done();
    if (!sent) return 1;
    auto got = parley::flow(std::move(b)).recv();
    if (!got) return 1;
    auto replied = parley::flow(std::move(got).value().next)
                       .send(Pong{10})
                       .done();
    if (!replied) return 1;
    auto back = parley::flow(std::move(sent).value()).recv();
    if (!back) return 1;
    return std::move(back).value().msg.n == 10 ? 0 : 1;
}
```

`make_pair<P>()` returns an endpoint for `P` and an
endpoint for its dual. Calling `recv()` on `a` before
`send()`, or sending a `Pong` from `a`, is a compile-time
error:

```
error: static assertion failed: parley: protocol expects recv here, not send
```

Complete programs are in `examples/`: `ping_pong`,
`auth_query`, `file_transfer`, `order_protocol`,
`flow_tour`, `protocol_evolution`, the multiparty examples `mp_auth_log`,
`mp_trade`, `mp_two_phase`, and the C++20 async examples
`async_ping_pong`, `async_file_transfer`, and
`async_asio_ping_pong` (Asio TCP adapter; builds with
`-DPARLEY_BUILD_ASIO_EXAMPLE=ON`). The `kv_service`
example is a complete key-value service over POSIX TCP:
authentication, pipelined requests, server-push watch
notifications on a second session, and a v1-to-v2
protocol evolution served through negotiated-generation
dispatch, with a self-test that runs scripted scenarios
on loopback.

## Concepts

**Protocol.** A type composed from `send<T, Cont>`,
`recv<T, Cont>`, `select<Branch...>`, `offer<Branch...>`,
`rec<Label, Body>`, `var<Label>`, and `end`.
`seq<Step...>` composes steps without explicit
continuations. A protocol describes one side of a
two-party conversation.

**Duality.** `dual_t<P>` is the peer's protocol: `send`
and `recv` are exchanged, as are `select` and `offer`.
Duality is an involution: `dual_t<dual_t<P>>` is `P`.

**Endpoint.** `endpoint<P, Transport>` is a move-only
value whose type is the current protocol state.
`send`, `recv`, `select`, `offer`, and `match` consume
the endpoint (`&&`-qualified) and return a `result`
holding the endpoint in the next state. An operation the
protocol does not permit at the current state does not
compile. A consumed endpoint reports
`error::invalid_state` on reuse.

**Flow.** `flow(ep)` sequences endpoint operations as a
chain: each step performs one operation and returns the
chain in the next protocol state, and a runtime failure
short-circuits the remaining steps. `recv()` and
`recv_then(fn)` return a `flow_step`; a step whose
transport reported `would_block` is retryable, and
`retry()` resumes the chain with the endpoint unconsumed.
`mp_flow(ep)` is the multiparty form. Role and label
arguments are passed as values: `send_to(Server{}, msg)`,
`recv_from(Client{})`, `select(Quit{})`. Chains are built
on the endpoint operations, which remain available
directly. Loop bodies use `body<R>(lambda)` and return
`again(...)`, `done(value)`, or an error; `match()`
handlers may mix those forms and the loop result type is
deduced.

**Transport.** User-provided byte transport. parley
performs no I/O. A transport provides
`send_bytes(const std::uint8_t*, std::size_t)` and
`recv_bytes(std::uint8_t*, std::size_t)` returning a
`recv_outcome` (`bytes`, `closed`, `would_block`, or
`error`). Messages are framed with a 4-byte little-endian
length prefix; the maximum frame size is the endpoint's
`MaxFrame` parameter (default 16 MiB), enforced on both
sides. `memory_transport` and `make_pair<P>()` provide
connected in-memory endpoints.

**Subtyping and handshake.** `is_subtype_v<P, Q>` holds
when `P` can be used where `Q` is expected: internal
choice narrows, external choice widens, payloads vary
by the wire relation `payload_subtype`, and recursion
is checked coinductively. `endpoint::coerce<Q>()`
rewraps an endpoint under a wire-compatible subtype
with no I/O and no allocation. `handshake<P>(transport)`
exchanges a 22-byte hello (protocol fingerprint plus a
compat fingerprint naming the declared predecessor)
before any session byte, so a newer peer interoperates
with an older one and a mismatched peer fails with
`error::protocol_mismatch`. `co_handshake` is the async
form. Adding an operation to the choosing side (a
client widening its `select`) is a generation change:
both sides then serve the two generations through
`negotiated_handshake` and `dispatch`.

Before the first handshake, a protocol needs:

- a codec for every message type (`struct_codec`
  covers struct payloads);
- a payload tag for every message type: built in for
  arithmetic, enum, string, and container payloads,
  derived from the field list for `struct_codec`
  payloads, otherwise a `parley::payload_tag<T>`
  specialization;
- an explicit `parley::label_id<L>` specialization
  with a distinct id for every branch label
  (fingerprinting a protocol with an unassigned or
  duplicated label id does not compile);
- for version skew, a `parley::predecessor<P>`
  declaration per direction: the client declares
  `predecessor<client_v2>`, the server declares
  `predecessor<server_v2>` for its own view.

**Multiparty.** `global<roles<R...>, Body>` describes a
conversation among named roles with `gmsg`, `gchoice`,
`grec`, `gvar`, and `gend`. `project_t<G, Role>` derives
Role's local protocol, merging branch projections for
roles that do not select; choices a role cannot learn are
compile-time errors. `mp_endpoint<G, Role>` runs the
projection over a role-addressed transport;
`make_mp_session<G>()` returns one endpoint per role over
an in-memory hub.

**Async (C++20).** `async_endpoint<P, T>` mirrors the
synchronous endpoint with operations as awaitables:
`co_send`, `co_recv`, `co_select`, `co_offer`, and
`co_match`, driven by `co_loop`/`co_body<R>`.
`co_flow` and `co_mp_flow` write sequential operations
as one chain expression whose first failure
short-circuits the rest. parley
supplies no runtime: an async transport provides
`async_send`/`async_recv` with exactly-once completions
(and an optional `abort()`), so any executor or coroutine
runtime can drive the operations. Operations accept a
`cancellation_token`; cancellation fails the operation
with `error::cancelled`. `async_mp_endpoint<G, Role>`
is the multiparty form over `async_send_to`/
`async_recv_from`. Framing is identical to the
synchronous endpoints, so async and synchronous peers
interoperate.

```cpp
auto got = co_await parley::co_flow(std::move(ep))
               .send(Ping{1})
               .recv();
if (!got) { /* got.error() */ }
```

**Codec.** `parley::codec<T>` converts messages to and
from bytes. Built-in codecs cover arithmetic types (except
`long double`), `std::string`, `std::vector<T>`,
`std::optional<T>`, `std::array<T, N>`, enumerations,
`std::pair`, and `std::tuple`. Composite encodings frame
each field with a length prefix. Other types specialize
`parley::codec<T>`, derive from
`parley::struct_codec<T, &T::field...>`, or opt into
`parley::memcpy_codec<T>`. A message type with no codec
does not compile.

## API summary

| Name | Kind | Description |
| --- | --- | --- |
| `send<T, Cont>` | protocol | Send a `T`, continue as `Cont` |
| `recv<T, Cont>` | protocol | Receive a `T`, continue as `Cont` |
| `select<Branch...>` | protocol | This side chooses a branch |
| `offer<Branch...>` | protocol | The peer chooses a branch |
| `branch<Label, Cont>` | protocol | One labeled choice branch |
| `rec<Label, Body>` | protocol | Recursion binder |
| `var<Label>` | protocol | Recursion reference |
| `end` | protocol | Protocol termination |
| `seq<Step...>` | protocol | Sequential composition |
| `dual_t<P>` | type | The dual protocol |
| `endpoint<P, Transport>` | class | Protocol-state endpoint |
| `endpoint::send(msg)` | operation | Returns `result<endpoint<Next>>` |
| `endpoint::recv()` | operation | Returns `result<received<Msg, endpoint<Next>>>` |
| `endpoint::select(label)` | operation | Chooses a `select` branch |
| `endpoint::offer()` | operation | Returns a variant of branch endpoints |
| `endpoint::match(visitor)` | operation | `offer` with exhaustive handler checking |
| `endpoint::coerce<Q>()` | operation | Rewrap as `Q` under wire-compatible subtyping |
| `is_subtype_v<P, Q>` | trait | Protocol subtyping (Gay-Hole rules) |
| `wire_compatible_v<P, Q>` | trait | Subtyping with branch-index alignment |
| `payload_subtype<T, U>` | customization point | Payload wire relation |
| `protocol_fingerprint_v<P>` | value | Canonical protocol fingerprint (FNV-1a) |
| `handshake<P>(transport)` | function | Version handshake; returns `result<endpoint<P>>` |
| `handshake_as<P, Q>(transport)` | function | Handshake speaking `Q`, compat `P` |
| `predecessor<P>` | customization point | Previous protocol generation |
| `co_handshake<P>(transport, token)` | function | Async handshake (C++20) |
| `codec<T>` | customization point | Message serialization |
| `memory_transport` | class | In-memory transport |
| `make_pair<P>()` | function | Connected endpoint pair for `P` and `dual_t<P>` |
| `loop(endpoint, body)` | function | O(1)-stack driver for recursive protocols |
| `flow(ep)` | function | Chain over a binary endpoint |
| `mp_flow(ep)` | function | Chain over a multiparty endpoint |
| `flow_step<EP, T, Chain>` | class | Chain receive outcome: value, retryable, or failure |
| `body<R>(lambda)` | function | Loop body wrapper; deduces the endpoint type |
| `global<roles<R...>, Body>` | protocol | Multiparty global protocol |
| `gmsg<From, To, T, Cont>` | protocol | Role-addressed message |
| `gchoice<From, Branch...>` | protocol | Role-addressed choice |
| `project_t<G, Role>` | type | Role's local protocol |
| `mp_endpoint<G, Role>` | class | Multiparty endpoint |
| `mp_endpoint::send_to(To{}, msg)` | operation | Send to role `To` |
| `mp_endpoint::recv_from(From{})` | operation | Receive from role `From` |
| `make_mp_session<G>()` | function | One endpoint per role over a hub |
| `mp_memory_hub` | class | In-memory multiparty transport |
| `async_endpoint<P, T>` | class | Async endpoint (C++20); operations are awaitables |
| `async_endpoint::co_send(msg)` | operation | Awaits `result<async_endpoint<Next>>` |
| `async_endpoint::co_recv()` | operation | Awaits `result<received<Msg, async_endpoint<Next>>>` |
| `async_endpoint::co_match(visitor)` | operation | Async `offer` with exhaustive handler checking |
| `co_loop(ep, body)` | function | Async loop driver |
| `co_body<R>(lambda)` | function | Async loop body wrapper |
| `co_flow(ep[, token])` | function | Async chain over a binary endpoint |
| `co_mp_flow(ep[, token])` | function | Async chain over a multiparty endpoint |
| `async_mp_endpoint<G, Role>` | class | Async multiparty endpoint (C++20) |
| `make_async_mp_session<G>()` | function | One async endpoint per role over a hub |
| `async_memory_transport` | class | In-memory async transport |
| `async_memory_pair<P>()` | function | Connected async endpoint pair |
| `cancellation_source` / `cancellation_token` | class | Per-operation cancellation |
| `task<T>` | class | Minimal lazy coroutine type |
| `sync_wait(task)` | function | Blocks until the task completes |
| `struct_codec<T, &T::field...>` | codec | Codec derived from member pointers |
| `result<T>` | class | Value or `parley::error` |
| `error` | enum | Runtime error codes |

Full signatures and semantics: `docs/api.md`.

## Error model

Protocol violations by the local program are compile-time
errors. Runtime failures return `parley::error` values:
transport failure, truncated or oversized frames, decode
failure, protocol violations by the peer (for example an
out-of-range branch index), and use of a consumed
endpoint. No runtime failure path exhibits undefined
behavior. A failed operation consumes the endpoint, with
two exceptions: a receive reporting `error::would_block`
leaves the endpoint unchanged and may be retried, and a
send rejected by the sender-side frame limit
(`error::frame_too_large` before any byte is written)
may be retried with a smaller payload.

## Compiler support

CI covers gcc and clang on C++17, C++20, and C++23,
MSVC on C++17 and C++20, and macOS clang on C++17 and
C++20, plus an ASan+UBSan configuration. Diagnostics for
protocol misuse are `static_assert`-based on every
standard and are verified by compile-fail tests that
assert both rejection and diagnostic text.

## Testing

The test suite builds by default for top-level builds.
Deterministic chaos tests over
[simulnetx](https://github.com/Reim-developer/simulnetx)
are available as an opt-in: configure with
`-DPARLEY_BUILD_SIM_TESTS=ON` at C++20 to build
`parley_sim_tests`, which runs async sessions over
simulated TCP under seeded loss, reorder, jitter, node
death, and cancellation, including version-handshake
scenarios under the same link conditions. simulnetx 1.1.1 is located with
`find_package` when installed and fetched at the pinned
v1.1.1 tag otherwise. The library itself does not depend
on simulnetx.

## Documentation

- `docs/api.md` — API reference.
- `docs/stability.md` — the 1.x stability contract.
- `docs/performance.md` — measured performance
  characterization.

## License

Licensed under the Apache License, Version 2.0. See
[LICENSE](LICENSE) for the license text and
[NOTICE](NOTICE) for attribution notices.
