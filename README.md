# parley

Header-only C++ session-types library. A communication
protocol is expressed as a type; protocol violations are
compile-time errors.

## Requirements

- C++17 or later. C++20 concepts are used where available
  as an enhancement layer; no feature requires them.
- CMake 3.16 or later for the CMake package. The headers
  under `include/parley/` may also be used directly.

## Installation

FetchContent:

```cmake
include(FetchContent)
FetchContent_Declare(parley
    GIT_REPOSITORY https://github.com/Reim-developer/parley
    GIT_TAG v0.1.1)
FetchContent_MakeAvailable(parley)
target_link_libraries(your_target PRIVATE parley::parley)
```

Installed package:

```cmake
find_package(parley 0.1 REQUIRED)
target_link_libraries(your_target PRIVATE parley::parley)
```

The package config uses SameMinorVersion compatibility:
`find_package(parley 0.1)` accepts 0.1.x and rejects 0.2.

## Quick start

```cpp
#include <parley/parley.hxx>

struct Loop {};
struct Ping { std::uint32_t n; };
struct Pong { std::uint32_t n; };

using ping_pong = parley::rec<
    Loop, parley::send<Ping, parley::recv<Pong, parley::var<Loop>>>>;

int main() {
    auto [a, b] = parley::make_pair<ping_pong>();

    auto sent = std::move(a).send(Ping{1});
    if (!sent) return 1;
    auto got = std::move(b).recv();
    if (!got) return 1;
    auto replied = std::move(got).value().second.send(Pong{10});
    if (!replied) return 1;
    auto back = std::move(sent).value().recv();
    if (!back) return 1;
    return back.value().first.n == 10 ? 0 : 1;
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
`auth_query`, `file_transfer`, `order_protocol`.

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

**Transport.** User-provided byte transport. parley
performs no I/O. A transport provides
`send_bytes(const std::uint8_t*, std::size_t)` and
`recv_bytes(std::uint8_t*, std::size_t)`. Messages are
framed with a 4-byte little-endian length prefix; the
maximum frame size is the endpoint's `MaxFrame` parameter
(default 16 MiB). `memory_transport` and `make_pair<P>()`
provide connected in-memory endpoints.

**Codec.** `parley::codec<T>` converts messages to and
from bytes. Built-in codecs cover arithmetic types,
`std::string`, `std::vector<std::uint8_t>`, and trivially
copyable types. Other types specialize `parley::codec<T>`
with `encode` and `decode` members.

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
| `endpoint::recv()` | operation | Returns `result<pair<Msg, endpoint<Next>>>` |
| `endpoint::select(label)` | operation | Chooses a `select` branch |
| `endpoint::offer()` | operation | Returns a variant of branch endpoints |
| `endpoint::match(visitor)` | operation | `offer` with exhaustive handler checking |
| `codec<T>` | customization point | Message serialization |
| `memory_transport` | class | In-memory transport |
| `make_pair<P>()` | function | Connected endpoint pair for `P` and `dual_t<P>` |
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
behavior. A failed operation consumes the endpoint.

## Compiler support

CI covers gcc, clang, and MSVC on C++17, C++20, and
C++23, plus an ASan+UBSan configuration. Diagnostics for
protocol misuse are `static_assert`-based on every
standard and are verified by compile-fail tests that
assert both rejection and diagnostic text.

## Documentation

- `docs/api.md` — API reference.
- `docs/design.md` — protocol algebra, duality, framing,
  diagnostics, roadmap.
- `docs/stability.md` — stability policy for 0.x.

## License

Dual-licensed under MIT and Apache-2.0. See
`LICENSE-MIT` and `LICENSE-APACHE`.
