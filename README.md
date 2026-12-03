# parley

Session types for C++: communication protocols written once
as types, checked at compile time.

A session protocol describes one side of a conversation —
who sends what, in which order, and which choices each side
may make. parley encodes the protocol as a C++ type. An
endpoint's type is its current protocol state; every
send/recv/select/offer consumes the endpoint and returns it
in the next state. Sending in the wrong order, sending the
wrong message type, or forgetting a choice branch is a
compile-time error with a diagnostic naming what the
protocol expected. The peer endpoint is derived
automatically as the protocol's dual, so the two sides
cannot drift apart.

parley does no I/O. Transport is user-provided byte buffers;
parley frames messages itself (4-byte little-endian length
prefix), so stream transports work unchanged. Runtime
failures — a broken transport, a truncated frame, a peer
speaking another protocol — return error values, never
undefined behavior.

Header-only, C++17. C++20 concepts are available as a
guarded enhancement layer; nothing requires them.

## Example

```cpp
#include <parley/parley.hxx>

struct Loop {};
struct Ping { std::uint32_t n; };
struct Pong { std::uint32_t n; };

using ping_pong = parley::rec<
    Loop, parley::send<Ping, parley::recv<Pong, parley::var<Loop>>>>;

int main() {
    auto [a, b] = parley::make_pair<ping_pong>();  // b is the dual

    auto sent = std::move(a).send(Ping{1});
    if (!sent) return 1;                       // runtime failure
    auto got = std::move(b).recv();
    if (!got) return 1;
    auto replied = std::move(got).value().second.send(Pong{10});
    if (!replied) return 1;
    auto back = std::move(sent).value().recv();
    if (!back) return 1;
    return back.value().first.n == 10 ? 0 : 1;
}
```

Sending a `Pong` from `a`, or receiving before sending,
does not compile:

```
error: static assertion failed: parley: protocol expects recv here, not send
```

See `examples/` for complete programs: ping-pong, an
auth + query loop with choice and recursion, a file
transfer with accept/reject, and a FIX-like order flow.

## Build and consume

CMake, via FetchContent:

```cmake
include(FetchContent)
FetchContent_Declare(parley
    GIT_REPOSITORY https://github.com/Reim-developer/parley
    GIT_TAG v0.1.0)
FetchContent_MakeAvailable(parley)
target_link_libraries(your_target PRIVATE parley::parley)
```

Or install and `find_package(parley 0.1)`; the package
config uses SameMinorVersion compatibility. Including
`<parley/parley.hxx>` is enough for everything; the
individual headers under `include/parley/` may be included
directly.

## Documentation

- `docs/api.md` — the full API with compiled examples.
- `docs/design.md` — protocol algebra, duality, framing,
  diagnostics strategy, and the multiparty roadmap.
- `docs/stability.md` — what 0.x stability means here.

## License

Dual-licensed under MIT and Apache-2.0; see LICENSE-MIT
and LICENSE-APACHE.
