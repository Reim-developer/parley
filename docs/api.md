# parley API

All names live in namespace `parley`. Include
`<parley/parley.hxx>` for everything, or the individual
headers (`protocol.hxx`, `endpoint.hxx`, `codec.hxx`,
`transport.hxx`, `result.hxx`, `version.hxx`).

## Protocols

A protocol is a type built from combinators:

| Combinator | Meaning |
|---|---|
| `send<T, Cont>` | send a `T`, then continue as `Cont` |
| `recv<T, Cont>` | receive a `T`, then continue as `Cont` |
| `select<B...>` | this side chooses a branch (internal choice) |
| `offer<B...>` | the peer chooses; handle every branch (external choice) |
| `branch<L, Cont>` | one labeled branch; `L` is a tag type |
| `rec<L, Body>` | recursive protocol; `var<L>` jumps back |
| `var<L>` | recursion variable, tail position only |
| `end` | protocol finished |

Continuations default to `end`. `seq<Steps...>` composes
steps left-to-right as sugar over the same core: it splices
each step's continuation into the next, distributing into
choice branches. `rec` and `var` may only appear as the
last element of a `seq`.

```cpp
struct Loop {};
struct Auth { std::string user; };
struct Welcome { std::uint32_t session; };
struct Query {};
struct Quit {};
struct Request { std::string text; };
struct Response { std::string rows; };

using client_proto = parley::seq<
    parley::send<Auth>, parley::recv<Welcome>,
    parley::rec<Loop,
                parley::select<parley::branch<
                                   Query, parley::seq<parley::send<Request>,
                                                      parley::recv<Response>,
                                                      parley::var<Loop>>>,
                               parley::branch<Quit, parley::end>>>>;
```

Recursion must be guarded: every `var<L>` sits under a
send/recv/select/offer inside its `rec<L, ...>`, so each
loop iteration communicates at least once. Unguarded
recursion, a `var` outside its `rec`, and duplicate branch
labels are compile-time errors.

`dual_t<P>` is the peer's protocol: send/recv and
select/offer swap, labels and recursion structure are
preserved, and `dual_t<dual_t<P>>` is `P`.

## Endpoints

`endpoint<P, Transport, MaxFrame = default_max_frame>` is
one side of a session. It is move-only; every operation is
`&&`-qualified, consumes the endpoint, and returns
`result<endpoint<Next, ...>>` (or a pair/variant carrying
it). A failed operation also consumes the endpoint: the
byte stream's state is unknown after a failure. Calling an
operation on a consumed endpoint returns
`error::invalid_state`.

- `send(msg) &&` → `result<endpoint<Next>>`. `msg` must
  have exactly the type the protocol's next send carries.
- `recv() &&` → `result<std::pair<Msg, endpoint<Next>>>`.
- `select(Label{}) &&` (or `select<Label>()`) →
  `result<endpoint<BranchCont>>`. Sends the branch index
  as a frame.
- `offer() &&` → `result<std::variant<offered<Label,
  endpoint<Cont>>...>>`. Reads the peer's branch index;
  an out-of-range index or malformed label frame is
  `error::protocol_violation`.
- `match(visitor) &&` → `result<R>`: offer + visit in one
  step. The visitor must be callable with every
  `offered<...>` alternative and all handlers must return
  the same type (or all void); a missing handler is a
  compile-time error naming the problem. `parley::overloaded`
  builds an overload set from lambdas.

Operations the protocol forbids at the current state do
not compile. The diagnostic names the expected operation:

```
error: static assertion failed: parley: protocol expects recv here, not send
error: static assertion failed: parley: wrong message type for send; the protocol's next send carries a different type
error: static assertion failed: parley: offer handler missing: the visitor must be callable with every branch of this offer
error: static assertion failed: parley: protocol has ended; send is not allowed here
```

`make_pair<P>()` returns two connected endpoints over
`memory_transport`: `endpoint<P>` and `endpoint<dual_t<P>>`.
`make_pair<P, Q>()` checks at compile time that `Q` is
`dual_t<P>`.

```cpp
auto [client, server] = parley::make_pair<client_proto>();
auto c1 = std::move(client).send(Auth{"reim"});
if (!c1) { /* c1.error() */ }
auto s1 = std::move(server).recv();
auto s2 = std::move(s1).value().second.send(Welcome{42});
auto c2 = std::move(c1).value().recv();
auto c3 = std::move(c2).value().second.select(Query{});
```

Loop-shaped protocols are driven by recursive function
templates: after a loop iteration the endpoint type is the
loop state again, so one instantiation serves every
iteration. See `examples/auth_query.cxx`.

## Results and errors

Operations return `parley::result<T, error>` (a minimal
expected type; C++17 has no `std::expected`). Check
`has_value()` / `operator bool`, read `value()` (aborts on
a failed result — check first), or `error()`.

`parley::error` values:

| Value | Meaning |
|---|---|
| `ok` | no error |
| `transport_error` | transport send failed |
| `peer_closed` | peer closed between frames |
| `truncated_frame` | peer closed mid-frame |
| `frame_too_large` | length prefix exceeds the frame limit |
| `decode_failed` | codec rejected the payload |
| `protocol_violation` | branch label outside the protocol |
| `invalid_state` | operation on a consumed endpoint |

`to_string(error)` returns the enumerator name.

Protocol misuse is never in this list: it does not compile.

## Transports

A transport is any type with:

```cpp
bool send_bytes(const std::uint8_t* data, std::size_t size);
std::size_t recv_bytes(std::uint8_t* data, std::size_t size);
```

`send_bytes` writes all bytes or returns false.
`recv_bytes` reads up to `size` bytes and returns the
count; 0 means peer closed or transport failure. It may
block until at least one byte is available or the peer
closes. The endpoint owns its transport (moved in) and
destroys it with the endpoint. The shape is checked at
compile time with a diagnostic naming the required
signatures.

parley frames every message: a 4-byte little-endian length
prefix followed by the payload. `MaxFrame` (default
`parley::default_max_frame`, 16 MiB) caps the accepted
length; the check fires before any payload byte is read.
Branch selections are frames whose payload is the 4-byte
little-endian branch index, in the order branches are
written in the protocol — identical on both sides by
duality.

`memory_transport` is a thread-safe in-memory byte queue
pair for tests and examples; `make_memory_pair()` creates
the two ends. Destroying or closing one end makes the
peer's reads return peer-closed once its queue drains.

## Codecs

`parley::codec<T>` converts messages to payload bytes:

```cpp
template <>
struct parley::codec<Auth> {
    static std::vector<std::uint8_t> encode(const Auth& a);
    static parley::result<Auth> decode(const std::uint8_t* d, std::size_t n);
};
```

Built in:

- Arithmetic types: fixed-width little-endian encoding of
  the bit pattern (portable across architectures). `bool`
  decodes only 0/1.
- `std::string`, `std::vector<std::uint8_t>`: raw bytes;
  the frame length delimits them.
- Other trivially copyable types: object representation by
  memcpy. Same-architecture only — endianness, alignment,
  and padding are assumed identical on both peers.
  Specialize `codec<T>` for anything crossing a machine
  boundary.

`decode` must return `error::decode_failed` for malformed
input and must never read past `size`.

## C++20 layer

With concepts available (`__cpp_concepts`), parley also
provides `parley::protocol<P>` and `parley::transport<T>`
concepts mirroring the static_assert checks, for use in
user signatures. The curated static_assert diagnostics
remain the primary error surface on every standard; no API
requires C++20.

## Version

`PARLEY_VERSION` / `parley::version_major` etc. in
`version.hxx`. 0.x stability posture: see
`docs/stability.md`.
