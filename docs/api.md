# parley API

All names live in namespace `parley`. Include
`<parley/parley.hxx>` for everything, or the individual
headers: `protocol.hxx`, `endpoint.hxx`, `codec.hxx`,
`framing.hxx`, `memory_transport.hxx`, `result.hxx`,
`outcome.hxx`, `loop.hxx`, `flow.hxx`, `global.hxx`,
`local.hxx`, `projection.hxx`, `mp_transport.hxx`,
`mp_endpoint.hxx`, `version.hxx`.
`transport.hxx` includes the framing and memory-transport
headers.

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
`result<endpoint<Next, ...>>` (or a `received`/variant
carrying it). A failed operation also consumes the
endpoint: the byte stream's state is unknown after a
failure. Two failures are non-consuming, because no byte
was lost and the protocol state is unchanged:

- `error::would_block` from a receive operation: the
  operation may be retried on the same endpoint object;
  partial frame data is retained across the retry. With
  the raw endpoint API the retry is a second call on the
  same object: `auto r = std::move(ep).recv();` followed,
  on `would_block`, by `std::move(ep).recv()` again —
  `ep` remains the owner of the session state between
  the calls. Flow chains expose the same retry as
  `step.retry()`.
- `error::frame_too_large` from a send operation whose
  encoded payload exceeds `MaxFrame`: the limit check
  fires before any byte is written, so the send may be
  retried with a smaller payload. A `frame_too_large`
  reported for a received frame remains consuming. Flow
  chains record the failure as a chain error; recovery
  by retry is available on the raw endpoint.

Calling an operation
on a consumed endpoint returns `error::invalid_state`.
`alive()` reports whether the endpoint is unconsumed;
it is the only operation valid on a consumed endpoint.

- `send(msg) &&` → `result<endpoint<Next>>`. The argument
  must be constructible to the type the protocol's next
  send carries; an argument of the exact type is sent
  as-is, any other constructible argument is converted.
- `recv() &&` → `result<received<Msg, endpoint<Next>>>`.
  `received<Msg, Endpoint>` is an aggregate with members
  `msg` and `next`; structured bindings apply.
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
  compile-time error naming the problem. Handlers
  returning `result<U>` are flattened: `match` returns
  `result<U>` and handler errors propagate. Tagged
  handlers `parley::handler<Label>(fn)` (type
  `parley::tagged_handler<Label, Fn>`) may be passed
  instead of a visitor; `fn` receives the branch endpoint.
  `parley::overloaded` builds an overload set from
  lambdas. In a loop body, handlers may instead return a
  mix of `again(...)`, `done(value)`, an `error` or
  `error_info`, `result<loop_outcome<EP, R>>`, and flow
  steps carrying those: the result type `R` is deduced
  from the `done` branches, every branch is converted to
  `result<loop_outcome<EP, R>>`, and handlers that
  disagree on `R` are a compile-time error:

```
error: static assertion failed: parley: loop outcome handlers disagree on the loop result type
```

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

Member types: `endpoint::protocol` is `P`,
`endpoint::transport_type` is `Transport`, and
`endpoint::max_frame` is `MaxFrame`. In templated code
that serves both generations of a protocol, generation
checks compare `::protocol` against the endpoint's own
view: a server endpoint's protocol is the dual
(`offer<...>` where the client has `select<...>`), so
the comparison target is `dual_t<client_protocol>`, not
the client alias. The endpoint type at a loop state is
the loop-state endpoint type, which differs from the
session-start alias; store loop endpoints through
`auto` or templates rather than naming the start type.

Construction and storage: `endpoint<P, Transport>` is
constructible from a transport (`endpoint<P, Transport>
ep{std::move(transport)};`) for sessions without a
version handshake. An endpoint is not
default-constructible. A class that owns an endpoint
across operations stores the endpoint in its loop-state
type and moves it out for each operation, moving the
next-state endpoint back in; the type system checks
each operation, but a code path that fails to restore
the member leaves a consumed endpoint behind, and the
next operation returns `error::invalid_state` at
runtime. `std::optional<endpoint<...>>` provides an
empty state where one is needed.

`transport()` returns a reference to the owned
transport, for transport-level control the protocol
layer does not model: socket options, shutdown from
another thread, deadlines. The reference is valid while
the endpoint object is alive; operations move the
transport into the next-state endpoint, so the
reference must not be stored across an operation. The
synchronous endpoint has no cancellation: a blocked
synchronous receive is released by the transport (a
shutdown or an idle timeout, see Transports), not by
the endpoint.

```cpp
auto [client, server] = parley::make_pair<client_proto>();
auto c1 = parley::flow(std::move(client)).send(Auth{"reim"}).done();
if (!c1) { /* c1.error() */ }
auto s1 = parley::flow(std::move(server)).recv();
auto s2 = parley::flow(std::move(s1).value().next).send(Welcome{42}).done();
auto c2 = parley::flow(std::move(c1).value()).recv();
auto c3 = parley::flow(std::move(c2).value().next).select(Query{}).done();
```

### Loop driver

`parley::loop(endpoint, body)` drives a recursive protocol
with O(1) stack. `body` is called with the endpoint at the
loop state and returns `result<loop_outcome<EP, R>>`, built
with `parley::again(next_ep)` to continue or
`parley::done(value)` to finish; `loop` returns
`result<R>`. `again` returns `again_outcome<EP>` and
`done` returns `done_outcome<R>`; both convert to
`loop_outcome<EP, R>`. `loop_outcome<EP, R>` unifies the branch
return types of a `match` inside the body. The driver is a
single loop; the endpoint type after each iteration is the
loop state again.

`parley::body<R>(lambda)` (type `parley::loop_body<R, F>`)
wraps a loop body so the lambda
needs no trailing return type: the endpoint type is
deduced, and the lambda's return value may be `again(...)`,
`done(value)`, an `error` or `error_info`,
`result<loop_outcome<EP, R>>`, or a flow step carrying one
of those. A lambda with several `return` statements must
still return one common type, as in any C++ lambda; the
`match` unification above covers the branching case.

```cpp
auto r = parley::loop(
    std::move(ep),
    parley::body<int>([](auto&& at_select) {
        return parley::flow(std::move(at_select))
            .select(Query{})
            .send(Request{"select 1"})
            .recv_then([](auto&& resp) {
                return parley::flow(std::move(resp.next)).done();
            })
            .transform([](auto&& next) {
                return parley::again(std::move(next));
            });
    }));
```

### Flow chains

`parley::flow(ep)` returns a chain over a binary endpoint
(type `parley::flow_chain<EP, Steps, OrigEP>`; the step
list is an implementation detail of the type).
Each step performs one endpoint operation and returns the
chain in the next protocol state; a runtime failure is
recorded in the chain and later steps do not run. Chains
are built on the endpoint operations above, and protocol
misuse through a chain produces the same diagnostics as
endpoint misuse.

| Step | Returns |
| --- | --- |
| `send(msg)` | chain in the next state |
| `select(Label{})` / `select<Label>()` | chain in the branch state |
| `recv()` | `flow_step<EP, received<Msg, NextEP>, Chain>` |
| `recv_then(fn)` | `flow_step` of `fn`'s result |
| `match(visitor)` / `match(handlers...)` | the endpoint `match` result |
| `done()` | `result<EP>` |

`recv_then(fn)` calls `fn(received)` with the received
message and next endpoint; `fn` returns `result<NextEP>`
or a chain, and the step carries `NextEP` (a chain result
is normalized through its `done()`).

`flow_step<EP, T, Chain>` has three states:

- value: `has_value()` is true; `value() &&` extracts
  `T`; `operator bool` is true.
- retryable: the receive reported `error::would_block`.
  The endpoint was not consumed; the step retains it.
  `retry() &&` returns the chain with the endpoint in the
  pre-receive state, and the chain may run the receive
  again.
- failed: any other error. `error()` and `error_info()`
  report it; the endpoint is consumed.

`transform(fn)` maps the step's value and passes the
retryable and failed states through unchanged.
`to_result() &&` converts the step to `result<T>`; a
retryable step becomes the `would_block` error and the
retained endpoint is dropped.

`parley::mp_flow(ep)` (type `parley::mp_flow_chain<EP,
Steps, OrigEP>`) is the multiparty chain, with
`send_to(Role{}, msg)`, `recv_from(Role{})`,
`recv_then(Role{}, fn)`, `select(Label{})`, `match`, and
`done()`. Role and label arguments are values; the
template forms `send_to<To>(msg)` and `recv_from<From>()`
remain available on endpoints and chains.

### Session patterns

Binary session types are strict turn-taking: at any
state, exactly one side has the next operation. Two
common application shapes need explicit protocol
structure.

Server-push. On a request/response session (client
`select`, server `offer`) the server has no turn while
the client is idle, so server-initiated messages are
inexpressible on that session. Two patterns apply:

- A second session per client, driven by the server:
  its own handshake, an application-level correlation
  (for example a session id issued on the request
  session), and a server-driven loop of notifications
  acknowledged by the client. Push is immediate; the
  cost is a second connection and listener, and
  ordering between the two sessions is the
  application's responsibility. `examples/kv_service`
  implements this pattern.
- A poll branch in the main loop: the client selects
  a poll operation and the server replies with pending
  notifications. Delivery latency is bounded by the
  poll rate, and idle clients generate poll traffic.

Pipelining. A loop of `send<Req, recv<Rep, var<L>>>`
admits one request in flight; sending a second request
before the reply does not compile. Pipelining is a
phase protocol: a send phase (a loop of request
branches ending in a flush branch) followed by a reply
phase (a loop of replies), with `var` returning to the
outer loop. A nested `rec` may jump to an outer loop
label with `var<OuterLabel>`. The send phase has no
receive, so the pipeline discipline is enforced by the
types; the reply count is application state.
`examples/kv_service` implements this pattern.

## Results and errors

Operations return `parley::result<T, error>` (a minimal
expected type; C++17 has no `std::expected`). Check
`has_value()` / `operator bool`, read `value()` (aborts on
a failed result — check first), or `error()`. Results and
endpoint operations are `[[nodiscard]]`.

- `and_then(f) &&`: on success, applies `f` to the value;
  `f` returns `result<U>` and the chain continues with
  `U`. Errors propagate with their context.
- `transform(f) &&`: on success, wraps `f(value)` in a
  result.
- `or_else(f) &&`: on failure, applies `f` to the
  `error_info`; `f` returns a result of the same type,
  which becomes the result (recovery or a replacement
  failure). On success `f` is not called.
- `map_error(f) &&`: on failure, replaces the
  `error_info` with `f(error_info)` and keeps the
  failure. On success `f` is not called.
- `result<void>` has nullary forms of all four.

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
| `would_block` | transport has no bytes yet; retry the receive |
| `cancelled` | async operation cancelled through its token |
| `protocol_mismatch` | handshake fingerprint mismatch; no session byte exchanged |

`to_string(error)` returns the enumerator name.

A failed result also carries `error_info()`:
`error_info { error code; std::uint32_t expected;
std::uint32_t observed; }`. Fields are populated where
meaningful:

| Error | expected | observed |
|---|---|---|
| `frame_too_large` | frame limit (`MaxFrame`) | declared length |
| `truncated_frame` | bytes wanted | bytes received |
| `decode_failed` | 0 | payload bytes available |
| `protocol_violation` (branch index) | branch count | index received |
| `protocol_violation` (malformed branch frame) | 4 | payload bytes |
| `protocol_mismatch` | low 32 bits of the expected peer fingerprint | low 32 bits of the received fingerprint |

`to_string(error_info)` formats code and fields, e.g.
`frame_too_large (expected 1024, observed 5000)`. The
sender applies the same limit: sending a payload larger
than `MaxFrame` returns `frame_too_large` before any byte
is written, and the endpoint remains alive for a retry
with a smaller payload (see Endpoints). Application
limits below `MaxFrame` remain necessary where an
application-level error reply is required instead of a
parley error: a payload above `MaxFrame` cannot be sent
at all, so the application error semantics change at
the limit boundary.

Treat any parley error other than `would_block` (and
the sender-side `frame_too_large` retry above) as
session-fatal. The specific code for a peer that went
away depends on where the failure is observed:
`peer_closed`, `truncated_frame`, and `transport_error`
are all transport-class outcomes of the same event, and
consumers must not match one specific code for it.

Protocol misuse is never in this list: it does not compile.

## Protocol subtyping and version handshake

`parley::is_subtype_v<P, Q>` holds when an endpoint of
protocol `P` can be used where protocol `Q` is expected:
`P` simulates `Q` against a peer behaving as `dual_t<Q>`.
The rules are the Gay-Hole session subtyping rules
adapted to parley's algebra and wire:

| Relation | Holds iff |
|---|---|
| `end <: end` | always |
| `send<T, C> <: send<U, D>` | `payload_subtype<T, U>` and `C <: D` |
| `recv<T, C> <: recv<U, D>` | `payload_subtype<U, T>` and `C <: D` |
| `select<PB...> <: select<QB...>` | labels(P) ⊆ labels(Q), and `cont_P(L) <: cont_Q(L)` for L in P |
| `offer<PB...> <: offer<QB...>` | labels(Q) ⊆ labels(P), and `cont_P(L) <: cont_Q(L)` for L in Q |
| `rec` / `var` | coinductive: `rec<L, B>` is checked through its unfolding; a state pair already under check is assumed to hold |

Internal choice narrows (the subtype chooses among fewer
labels); external choice widens (the subtype handles
every label the peer may choose). `seq<...>` participates
through its expansion. Subtyping is reflexive and
transitive, and duality reverses it: `P <: Q` implies
`dual_t<Q> <: dual_t<P>`.

`payload_subtype<T, U>` is a wire relation: every
encoding of `T` decodes successfully as `U`. The default
is type identity. Built-in pairs: `bool -> std::uint8_t`,
and enums in both directions: `E ->
std::underlying_type_t<E>` and `std::underlying_type_t<E>
-> E` (the enum codec accepts any underlying value, so
both directions decode successfully).
Encodings that are bit-identical but reinterpret values
(`std::int32_t` / `std::uint32_t`) are not wire subtypes
by default. A user specialization of `payload_subtype`
asserts the wire property for a pair; the library cannot
verify user specializations. `payload_subtype_v<T, U>`
is the boolean form. The trait form is
`parley::is_subtype<P, Q>` / `parley::wire_compatible<P,
Q>`, with `is_subtype_v` / `wire_compatible_v` the
boolean forms.

`parley::wire_compatible_v<P, Q>` strengthens subtyping
with branch-index alignment: shared labels carry the
same positional index in both choices. Branch selections
travel as indices, so traffic already exchanged under
`P` is interpretable as `Q` traffic only under index
alignment.

`parley::assert_subtype<P, Q>()` and
`parley::assert_wire_compatible<P, Q>()` turn a failed
check into one curated `static_assert` per failure class
(operation mismatch, payload mismatch, select branch not
offered, offer branch missing, index mismatch, depth
budget exceeded); the failing subterms and label appear
in the instantiation context.
`parley::subtype_result_t<P, Q>` exposes the failure
record programmatically: `parley::subtype_success` when
the check holds, otherwise `parley::subtype_failure<Kind,
P, Q, Label>` with `::kind` a `parley::subtype_fail_kind`
(`none`, `head_mismatch`, `payload_mismatch`,
`select_extra_label`, `offer_missing_label`,
`index_mismatch`, `depth_exceeded`), `::lhs` / `::rhs`
the failing subterms, and `::label` the branch label
involved where one applies. The check bounds assumed
state pairs at 128; exceeding the budget yields
`depth_exceeded`. Under C++20, `subtype_of` and
`wire_compatible_with` concepts mirror the traits.

Multiparty protocols have a restricted subtyping
relation, specified under
[Multiparty sessions](#multiparty-sessions).

### Coercion

`endpoint::coerce<Q>()` and `async_endpoint::coerce<Q>()`
rewrap an endpoint as protocol `Q`, moving the session
state unchanged. Requirements and properties:

- `wire_compatible_v<P, Q>` must hold; a violation is a
  compile-time error naming the failure class.
- The alive flag is preserved: coercing a consumed
  endpoint yields a consumed endpoint, and operations on
  it return `error::invalid_state`.
- Coercion performs no transport I/O and allocates
  nothing. A coerced session produces transport bytes
  identical to the same session run uncoerced under `Q`.
- Coerced endpoints compose with flow chains and loops
  unchanged.

### Protocol fingerprints

`parley::protocol_fingerprint_v<P>` is a 64-bit FNV-1a
hash over a canonical structural encoding of `P` (trait
form: `parley::protocol_fingerprint<P>`):

| Protocol | Encoding |
|---|---|
| `end` | `0x00` |
| `send<T, C>` | `0x01`, payload tag u64 LE, `enc(C)` |
| `recv<T, C>` | `0x02`, payload tag u64 LE, `enc(C)` |
| `select<B...>` | `0x03`, count u32 LE, per branch: label id u64 LE, `enc(continuation)` |
| `offer<B...>` | `0x04`, as `select` |
| `rec<L, B>` | `0x05`, `enc(B)` with `L` bound |
| `var<L>` | `0x06`, de Bruijn index of `L` u32 LE |

The encoding uses no compiler-specific type names, so
the value is identical across compilers and platforms
for the same protocol, payload tags, and label ids.
Fingerprints are directional (`send` and `recv` encode
differently); `rec` label names do not contribute, so
alpha-renamed protocols fingerprint equally.

Customization points:

- `parley::label_id<L>::value` (boolean form
  `parley::label_id_v<L>`) distinguishes branch
  labels. Every branch label in a fingerprinted
  protocol requires an explicit specialization with
  an id distinct from the protocol's other labels;
  fingerprinting a protocol with an unassigned label
  id, or with two distinct labels carrying the same
  id, is a compile-time error. The requirement
  applies wherever a fingerprint is computed: binary
  and multiparty handshakes (including predecessor
  and negotiated-generation fingerprints) and direct
  use of `protocol_fingerprint_v`,
  `global_fingerprint_v`, or `local_fingerprint_v`.
  Protocols that are never fingerprinted, such as
  in-memory sessions from `make_pair`, need no label
  ids. Assign ids as integral constants:

  ```cpp
  template <>
  struct parley::label_id<Get>
      : std::integral_constant<std::uint64_t, 1> {};
  ```

  Any `std::uint64_t` value is accepted, including
  0, provided it is assigned explicitly and no other
  label in the protocol uses it. The same label type
  may appear in several choices of one protocol; it
  keeps one id.
- `parley::payload_tag<T>::value` (form
  `parley::payload_tag_v<T>`) identifies a payload
  type by its wire encoding. Built in for arithmetic
  types (kind and width), enums (underlying tag mixed
  with `0xe0`), `std::string`, `std::vector<T>`,
  `std::optional<T>`, `std::array<T, N>`, `std::pair`,
  and `std::tuple`. Two distinct enums with the same
  underlying type share a tag by default. When
  `codec<T>` derives from `parley::struct_codec<T,
  Fields...>`, the tag derives from the field types in
  declaration order and no specialization is required;
  an explicit `payload_tag<T>` specialization takes
  precedence over the derivation. Struct payloads with
  a hand-written codec have no default tag and fail to
  compile until `payload_tag` is specialized;
  `parley::field_tags<...>` derives a tag from field
  types in declaration order.

The 64-bit hash detects version skew and
misconfiguration; it is not authentication, and
collisions are possible in principle.

### Version handshake

`parley::handshake<P>(transport)` exchanges a 22-byte
hello with the peer before any session byte, verifies
compatibility, and returns `result<endpoint<P>>`. A
custom frame limit is the second template argument:
`handshake<P, MaxFrame>(transport)`, and likewise
`handshake_as<P, Q, MaxFrame>(transport)`,
`negotiated_handshake<P, MaxFrame>(transport)`, and
the `co_` forms. The limit applies to the returned
endpoint.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `"PRLY"` |
| 4 | 2 | protocol version, u16 little-endian |
| 6 | 8 | protocol fingerprint, u64 little-endian |
| 14 | 8 | compat fingerprint, u64 little-endian (0 when no predecessor is declared) |

Each side sends its hello, then reads the peer's.
Acceptance: the peer's fingerprint or compat fingerprint
equals `protocol_fingerprint_v<dual_t<Q>>` for `Q` the
local protocol or its declared predecessor.

- `parley::predecessor<P>::type` (alias
  `parley::predecessor_t<P>`) declares the previous
  generation of `P`. The native handshake requires
  `wire_compatible_v<P, predecessor_t<P>>`: accepting a
  predecessor peer natively means speaking `P`'s wire
  form to it, which is sound only under branch-index
  alignment. The declaration is checked at compile time.
  The compat fingerprint is the predecessor's
  fingerprint. The older side of a version skew needs no
  knowledge of the newer protocol. The declaration is
  per direction: `predecessor<dual_t<P>>` is a separate
  declaration from `predecessor<P>`, and each side
  declares the predecessor of its own view
  (`predecessor<client_v2>` on the client,
  `predecessor<server_v2>` where
  `server_v2 = dual_t<client_v2>`).
- `parley::protocol_version<P>::value` (form
  `parley::protocol_version_v<P>`, default 1) is
  carried in the hello for diagnostics; acceptance is
  fingerprint-based.
- `parley::handshake_as<P, Q>(transport)` declares `Q`
  on the wire with `P` as its compat protocol and
  returns `endpoint<Q>`. It requires `is_subtype_v<P, Q>`
  and accepts peers speaking `dual_t<Q>`. Session-start
  coercion through the handshake needs subtyping only,
  not wire compatibility: every branch index on the wire
  is `Q`'s from the first byte.

Failure behavior: a mismatch returns
`error::protocol_mismatch` and produces no endpoint; no
session byte is exchanged. A peer that closes before the
hello completes yields `peer_closed` (no byte received)
or `truncated_frame` (expected 22, observed = bytes
received). Bad magic yields `protocol_mismatch`. The
synchronous handshake requires a transport that does not
report `would_block` during the 22-byte hello;
`would_block` is reported as `transport_error` because a
partial hello cannot be resumed. The async handshake
(`co_handshake`, below) is the non-blocking path.

One predecessor deep: multi-generation skew is handled
by upgrading the oldest side, or by bridging with
`handshake_as` (subtyping is transitive, so a v3
implementation can speak v1 to a v1 peer).

### Negotiated-generation dispatch

`parley::negotiated_handshake<P>(transport)` performs
the version handshake and reports the generation both
sides speak, instead of always speaking the older
protocol. It requires a declared `predecessor<P>` (a
negotiated handshake without one is a compile-time
error; use `handshake<P>`). The result is
`parley::negotiated_endpoint<P, Transport, MaxFrame>`:

- `generation()` returns a `parley::negotiated_generation`
  (`current` or `predecessor`): the highest generation
  the peer speaks, from the peer hello's fingerprint
  fields.
- `dispatch(visitor)` calls the visitor with an
  `endpoint<P>` for the current generation or an
  `endpoint<predecessor_t<P>>` for the predecessor
  generation, and returns the visitor's result. The
  visitor must return the same type for both
  generations.

Member types: `current_endpoint` and
`predecessor_endpoint` name the two endpoint types;
`protocol` is `P`, `predecessor_protocol` is
`predecessor_t<P>`, and `transport_type` is the
transport. The multiparty and async negotiated
endpoints carry the same member names (with
`global_protocol` for the global protocol type).

The negotiated path imposes no subtyping relation
between `P` and its predecessor: each generation is
spoken in full. Adding an operation to the choosing
side — a client widening its `select` with a new
branch, append-only or not — is a generation change:
the widened protocol is not a subtype of its
predecessor, so the native handshake rejects it, and
both sides serve the two generations through
negotiated dispatch. The newer client switches to
`negotiated_handshake` and dispatches to a current- or
predecessor-generation client object; it does not keep
the plain handshake of the older generation. The same
holds in mirror image for a server widening a
`select` it chooses on (a supertype of the older
protocol, for which the native handshake is likewise
ill-formed):

```cpp
auto negotiated = parley::negotiated_handshake<S2>(transport);
if (!negotiated) { /* negotiated.error() */ }
auto served = std::move(negotiated).value().dispatch(
    [](auto&& ep) { return serve(std::move(ep)); });
```

Acceptance and failure behavior match the native
handshake: a peer speaking neither generation yields
`error::protocol_mismatch` before any session byte.

## Transports

A transport is any type with:

```cpp
bool send_bytes(const std::uint8_t* data, std::size_t size);
parley::recv_outcome recv_bytes(std::uint8_t* data, std::size_t size);
```

`send_bytes` writes all bytes or returns false.
`recv_bytes` returns a `recv_outcome { recv_status status;
std::size_t bytes; }`:

| Status | Meaning |
|---|---|
| `bytes` | `bytes` bytes were read (at least 1) |
| `closed` | peer closed; no more bytes will arrive |
| `would_block` | no bytes available yet; retry later |
| `error` | transport failure |

A `would_block` result may arrive mid-frame; frame
assembly resumes where it stopped on the next receive.
The endpoint owns its transport (moved in) and destroys
it with the endpoint; `endpoint::transport()` reaches
the owned transport while the endpoint is alive (see
Endpoints). The shape is checked at compile
time with a diagnostic naming the required signatures.

The synchronous contract has no timeout or
cancellation concept. Bounding a synchronous operation
against a silent or stalled peer is a transport
property: a production transport enforces an idle
timeout (for example a `poll` deadline) and reports
expiry as `recv_status::error` or send failure, which
parley surfaces as `error::transport_error` —
indistinguishable from a hard transport failure.
Releasing a blocked synchronous receive from another
thread likewise goes through the transport (socket
shutdown through `transport()` or through state the
transport shares with the application). The async
contract provides cancellation instead; see Async
endpoints. An async socket transport implements
`abort()` with `shutdown`, not `close`, so the file
descriptor cannot be reused while an operation is in
flight, and still delivers the pending completion
exactly once.

parley frames every message: a 4-byte little-endian length
prefix followed by the payload, written with one
`send_bytes` call. `MaxFrame` (default
`parley::default_max_frame`, 16 MiB) caps the accepted
length; the check fires before any payload byte is read.
Branch selections are frames whose payload is the 4-byte
little-endian branch index, in the order branches are
written in the protocol — identical on both sides by
duality. Branch order is part of the wire format; see
`docs/stability.md` for the evolution rule.

`memory_transport` is a thread-safe in-memory byte queue
pair for tests and examples; `make_memory_pair()` creates
the two ends. Receives block by default;
`set_blocking(false)` makes `recv_bytes` report
`would_block` when no byte is available and the peer is
still open, so one thread can poll both ends (frame
assembly resumes across `would_block` returns, as with
any non-blocking transport). Destroying or closing one
end makes the peer's reads return peer-closed once its
queue drains.

## Codecs

`parley::codec<T>` converts messages to payload bytes:

```cpp
template <>
struct parley::codec<Auth> {
    static std::vector<std::uint8_t> encode(const Auth& a);
    static parley::result<Auth> decode(const std::uint8_t* d, std::size_t n);
};
```

A codec may additionally provide:

- `encode_into(const T&, std::vector<std::uint8_t>&)`:
  appends the encoding to the buffer. Detected by trait;
  codecs providing only `encode`/`decode` keep working.
- A fixed-size path: `static constexpr std::size_t
  encoded_size` and `encode_fixed(const T&,
  std::uint8_t*)`. Encodings up to 128 bytes use a stack
  buffer on the send path.

`decode` must return `error::decode_failed` for malformed
input, must never read past `size`, and must reject
trailing bytes. Sending or receiving a type with no codec
is a compile-time error.

A `codec<T>` specialization must be declared before the
first use of `T` in a protocol operation in the
translation unit, as with any explicit specialization:
declare message types and their codecs before the
protocol aliases and endpoint operations that use them.
A specialization declared after its first use is
ill-formed; some compilers accept it silently and others
reject it with the primary template's diagnostic.

### Field framing and struct_codec

Composite encodings frame each field: a 4-byte
little-endian length prefix followed by the field payload.
Decoders validate every length before reading.

`parley::struct_codec<T, &T::field...>` derives a codec
from member pointers:

```cpp
template <>
struct parley::codec<Auth>
    : parley::struct_codec<Auth, &Auth::user> {};
```

`T` must be default-constructible and each field
assignable from its decoded type. When every field codec
is fixed-size, the struct codec is fixed-size. Field order
is part of the encoding; see `docs/stability.md`.
`struct_codec::parley_field_types` is a
`std::tuple` of the field types in declaration order;
the payload-tag derivation reads it.

### Built-in codecs

- Arithmetic types except `long double`: fixed-width
  little-endian encoding of the bit pattern (portable
  across architectures). `bool` decodes only 0/1.
  `long double` has no portable encoding and is rejected
  at compile time; specialize `codec<T>` to send one.
- `std::string`, `std::vector<std::uint8_t>`: raw bytes;
  the frame length delimits them.
- `std::vector<T>`: element count prefix, then one framed
  field per element. Counts exceeding the available bytes
  are rejected.
- `std::optional<T>`: tag byte 0 (empty) or 1 (value),
  then the payload. Other tags are rejected. When the
  inner codec is fixed-size the encoding is always
  1 + inner-size bytes.
- `std::array<T, N>`: one framed field per element.
- Enumerations (scoped and unscoped): the underlying
  type's encoding. Any underlying value decodes;
  enumerator validity is not checkable portably in C++17,
  so validate after decoding if the value set matters.
- `std::pair<A, B>`, `std::tuple<Ts...>`: one framed field
  per element.
- `parley::memcpy_codec<T>`: opt-in base encoding the
  object representation by memcpy; `T` must be trivially
  copyable. Same-architecture only — endianness,
  alignment, and padding are assumed identical on both
  peers. There is no default codec for unregistered
  types.

## Multiparty sessions

A multiparty session is one global protocol over named
roles, projected to a local protocol per role.

### Global protocols

`global<roles<R...>, Body>` (member type
`global::roles_list` is the `roles<R...>` list):

| Combinator | Meaning |
|---|---|
| `gmsg<From, To, T, Cont>` | `From` sends a `T` to `To`, then `Cont` |
| `gchoice<From, B...>` | `From` selects a branch |
| `gbranch<L, Cont>` | one labeled branch |
| `grec<L, Body>` | recursive protocol; `gvar<L>` jumps back |
| `gvar<L>` | recursion variable, tail position only |
| `gend` | protocol finished |

`gseq<Steps...>` composes steps as `seq` does. Continuations
default to `gend`.

Well-formedness is checked at compile time: the roles list
is non-empty and duplicate-free; every role named is in
the list; a message's sender and receiver differ; branch
labels are distinct; recursion is guarded and every
`gvar` is bound. Violations produce diagnostics naming the
rule, e.g.:

```
error: static assertion failed: parley: global message from a role to itself is not allowed
error: static assertion failed: parley: duplicate branch label in global choice
```

### Projection

`project_t<G, Role>` is Role's local protocol, in the
local algebra `lsend<To, T, Cont>`, `lrecv<From, T, Cont>`,
`lselect<Recipients, B...>`, `loffer<From, B...>`,
`lbranch<L, Cont>`, `lrec<L, Body>`, `lvar<L>`, `lend`
(with `lseq` sugar). `Recipients` is the `roles<...>` list
of roles whose local protocol branches on the choice.

Projection of a choice for a role that does not select
merges the branch projections:

- identical local types merge;
- offers from the same selector merge branch-wise,
  matching branches by label; the label sequences must
  be identical (a merge whose offers order the same
  labels differently is not projectable);
- sends/receives involving the same role with the same
  message merge their continuations;
- recursion binders merge when labels match.

Where continuations diverge, an offer of the selector's
branch is inserted after the merged action, and the role
becomes a selection recipient. Where branches do not
merge at the head, the offer is placed first when the
role's next action involves the selector (the selection
frame precedes branch messages on that channel).
Otherwise the choice is not projectable:

```
error: static assertion failed: parley: global choice is not projectable: a role cannot learn the choice
```

A recursion in which a role never occurs projects to
`lend` for that role.

### Endpoints and transport

`mp_endpoint<G, Role, Transport = mp_channel, MaxFrame>`
runs Role's projection. It is move-only and consumed per
operation, with the same failure discipline as the binary
endpoint (including the `would_block` exception):

- `send_to(To{}, msg) &&` (or `send_to<To>(msg)`) →
  `result<mp_endpoint<...>>`. Argument conversion follows
  `send`.
- `recv_from(From{}) &&` (or `recv_from<From>()`) →
  `result<received<Msg, mp_endpoint<...>>>`.
- `select(Label{}) &&` / `select<Label>()` → sends the
  branch-index frame to every recipient role, in
  roles-list order. A failure partway leaves earlier
  recipients notified; the endpoint is consumed either
  way.
- `offer() &&` → `result<std::variant<mp_offered<Label,
  mp_endpoint<...>>...>>`.
- `match(visitor) &&` / `match(handlers...)` → as the
  binary `match`, over `mp_offered` alternatives.

Wrong role, wrong message type, unknown label, and
unhandled branches are compile-time errors naming the
rule:

```
error: static assertion failed: parley: protocol expects send to a different role here
error: static assertion failed: parley: protocol expects recv from a different role here
```

A multiparty transport provides:

```cpp
bool send_to(std::size_t role, const std::uint8_t* data, std::size_t size);
parley::recv_outcome recv_from(std::size_t role, std::uint8_t* data, std::size_t size);
```

`role` is the peer's index in the roles list. Framing is
identical to the binary endpoint, per ordered role pair:
bytes from one role arrive in send order, and channels
between different pairs are independent.

`mp_memory_hub` is a thread-safe in-memory hub;
`hub.channel(role)` returns that role's `mp_channel`.
Channels block by default; `set_blocking(false)` makes
`recv_from` report `would_block` instead of waiting, so a
single thread can poll several roles.

`make_mp_session<G>()` returns a tuple of endpoints over
a hub, one per role in roles-list order.
`make_mp_session<G>(parley::nonblocking)` returns
non-blocking endpoints for polling drivers.

```cpp
auto session = parley::make_mp_session<auth_log>();
auto client = std::move(std::get<0>(session));
auto sent = parley::mp_flow(std::move(client))
                .send_to(Server{}, Auth{"reim"})
                .done();
```

### Multiparty subtyping

`parley::mp_is_subtype_v<G2, G>` is the restricted
multiparty subtyping relation. It holds when all of
the following hold:

- `G2` and `G` have identical roles lists (same roles,
  same order);
- the interaction mapping is equal
  (`parley::interaction_mapping_equal_v<G2, G>`): the
  same ordered role pairs exchange messages, and each
  choice is made by the same role with the same label
  set;
- for every role, the projection of `G2` is a local
  subtype of the projection of `G` under the Gay-Hole
  rules extended to the local algebra: message heads
  must name the same peer role, payloads follow
  `payload_subtype` (send covariant, receive
  contravariant), selection recipients must be
  identical, and recursion is coinductive.

`parley::mp_wire_compatible_v<G2, G>` strengthens the
relation with per-channel branch-index alignment: at
every choice point, shared labels carry the same
positional index in both projections.

The relation's boundary: width changes at choice
points observed by any role (adding or removing a
branch a role can observe) are outside the relation
and are rejected. Width evolution is served by
negotiated generations (below), not by subtyping.
Expressible refinements are wire-equivalent payload
changes, continuation refinements, recursion
refinements, and changes absorbed by projection
merging.

Diagnostics: `parley::assert_mp_subtype<G2, G>()` and
`parley::assert_mp_wire_compatible<G2, G>()` produce
one curated `static_assert` naming the failing role
and the mismatch kind. The underlying local relation
is exposed directly: `parley::lis_subtype_v<L2, L>`
and `parley::lwire_compatible_v<L2, L>` (trait forms
`parley::lis_subtype` / `parley::lwire_compatible`),
with `parley::lsubtype_result_t<L2, L>` yielding
`parley::lsubtype_success` or
`parley::lsubtype_failure<Kind, L2, L, Label>` with
`::kind` a `parley::lsubtype_fail_kind`, and
`parley::assert_lsubtype<L2, L>()` /
`parley::assert_lwire_compatible<L2, L>()` for curated
diagnostics. `coerce_local` requires
`lwire_compatible_v`. Programmatic access:
`parley::mp_subtype_result_t<G2, G>` is
`parley::mp_subtype_success` or
`parley::mp_subtype_failure<Kind, Role, L2, L, Label>`
with `::kind` a `parley::mp_subtype_fail_kind`
(`none`, `head_mismatch`, `role_mismatch`,
`payload_mismatch`, `select_width_mismatch`,
`offer_width_mismatch`, `recipients_mismatch`,
`index_mismatch`, `var_mismatch`, `roles_mismatch`,
`mapping_mismatch`, `invalid_global`,
`projection_failed`). The trait forms are
`parley::mp_is_subtype<G2, G>` /
`parley::mp_wire_compatible<G2, G>`. Under C++20,
`mp_subtype_of` and `mp_wire_compatible_with` concepts
mirror the traits. Checks are total: invalid global
protocols and unprojectable roles yield failure records
(`invalid_global`, `projection_failed`), never
instantiation errors.

### Multiparty coercion

`mp_endpoint::coerce<G2>()` rewraps a session-start
endpoint (local protocol equal to `project_t<G, Role>`)
as global protocol `G2`, requiring
`mp_wire_compatible_v<G, G2>`. `coerce_local<NewLocal>()`
replaces the local protocol with a wire-compatible one
at any session position. Both preserve the alive flag,
perform no transport I/O, and produce transport bytes
identical to the same session run uncoerced. The async
endpoint provides the same operations. Mid-session
coercion to a different global protocol is not
provided: `coerce<G2>` is session-start only, and
`coerce_local` is a local replacement that does not
change the session's global protocol.

### Multiparty fingerprints and handshake

`parley::local_fingerprint_v<L, Roles>` (trait form
`parley::local_fingerprint<L, Roles>`) is a 64-bit
FNV-1a hash over a canonical structural encoding of a
local protocol (head kind, peer role index, payload
tag, recipients bitmask for selections, de Bruijn
indices for recursion variables; branch order is
significant). `parley::global_fingerprint_v<G>` (trait
form `parley::global_fingerprint<G>`) mixes
the role count and every role's local fingerprint in
roles-list order. Role identity is positional: role
names and recursion label names do not contribute, so
renamed protocols fingerprint equally; label ids and
payload tags follow the binary fingerprint
customization points.

`parley::mp_handshake<G, Role>(channel)` exchanges a
32-byte hello with every other role, in roles-list
order, before any session byte:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `"PRLY"` |
| 4 | 2 | protocol version, u16 little-endian, with the high bit (`0x8000`) set as the multiparty marker |
| 6 | 8 | global fingerprint, u64 little-endian |
| 14 | 8 | compat fingerprint, u64 little-endian (0 when no predecessor is declared) |
| 22 | 2 | sender's role index, u16 little-endian |
| 24 | 8 | sender's local fingerprint, u64 little-endian |

The first 22 bytes share the binary hello layout. A
binary peer rejects the multiparty hello with
`error::protocol_mismatch` (the marker bit makes the
version field differ), and a multiparty peer reading a
22-byte binary hello reports `truncated_frame`
(expected 32). No silent cross-mode session is
possible.

Acceptance, per peer channel: magic and marker bit
valid, the role index equals the expected peer, and
the peer speaks a generation the local side accepts:
its global fingerprint matches that generation and its
local fingerprint matches the generation's projection
for its role, or its compat fingerprint matches the
generation.

- `parley::global_predecessor<G>::type` (alias
  `parley::global_predecessor_t<G>`) declares the
  previous generation of `G`. The native handshake
  requires `mp_wire_compatible_v<G,
  global_predecessor_t<G>>`, checked at compile time.
- `parley::global_protocol_version<G>::value` (form
  `parley::global_protocol_version_v<G>`, default 1) is
  carried in the hello for diagnostics; acceptance is
  fingerprint-based.
- `parley::mp_handshake_as<G2, G, Role>(channel)`
  declares `G` on the wire with `G2` as its compat
  protocol and returns an endpoint for `G`. It
  requires `mp_is_subtype_v<G2, G>`.
- `parley::mp_negotiated_handshake<G, Role>(channel)`
  requires a declared `global_predecessor<G>` and
  identical roles lists between generations. It
  returns `parley::mp_negotiated_endpoint<G, Role,
  Transport, MaxFrame>`: `generation()` reports the
  negotiated `parley::negotiated_generation` — the
  highest generation every role can speak (each role's
  speakable set is its own generation and its declared
  predecessor) — and `dispatch(visitor)` calls the
  visitor with the endpoint of the negotiated
  generation. Width evolution (a branch added in the
  newer generation) is served this way: the newer
  generation is spoken in full to current peers and
  the predecessor in full to older peers.

Failure behavior matches the binary handshake: a
mismatch returns `error::protocol_mismatch` and no
session byte is exchanged; truncation yields
`truncated_frame` with the expected size 32.

## Async endpoints (C++20)

The async layer mirrors the synchronous endpoints with
operations as awaitables. It requires C++20 coroutines;
the rest of parley remains C++17. Including
`<parley/async.hxx>` under an older standard fails with:

```
error: static assertion failed: parley: the async API requires C++20 coroutines
```

`<parley/parley.hxx>` includes the async header when
coroutines are available.

### Async transport contract

parley supplies no runtime and no executor. An async
transport is any type with:

```cpp
void async_send(const std::uint8_t* data, std::size_t size, F&& done);
void async_recv(std::uint8_t* data, std::size_t size, F&& done);
```

| Operation | Contract |
|---|---|
| `async_send` | writes all `size` bytes, then calls `done(true)`; on failure calls `done(false)`. An adapter over a partial-write API loops internally. |
| `async_recv` | reads up to `size` bytes, then calls `done(outcome)` with a `recv_outcome`: `bytes` (1..size bytes read), `closed`, or `error`. Partial reads are expected; parley loops until the frame completes. |
| `abort()` (optional) | abandons the pending operation; its completion still runs exactly once, with `closed` or an error. parley calls it when an operation is cancelled. |

Every completion runs exactly once, on any thread,
possibly synchronously inside `async_send`/`async_recv`.
Buffers parley passes stay valid until the completion
runs. `would_block` is not part of the async contract: a
completion reporting it fails the operation with
`error::transport_error`. The shape is checked at compile
time with a diagnostic naming the required signatures.

A multiparty async transport addresses roles by index in
the roles list:

```cpp
void async_send_to(std::size_t role, const std::uint8_t* data, std::size_t size, F&& done);
void async_recv_from(std::size_t role, std::uint8_t* data, std::size_t size, F&& done);
```

with the same completion contract and optional `abort()`.

Framing is identical to the synchronous endpoints
(4-byte little-endian length prefix, branch-index
frames, `MaxFrame` applied on send and receive, the same
`error_info` fields). An async endpoint and a
synchronous endpoint over compatible byte streams
interoperate.

### Async handshake

`parley::co_handshake<P>(transport, token = {})` is the
async form of `handshake<P>`: it exchanges the 22-byte
hello over an async transport and returns
`task<result<async_endpoint<P>>>`.
`parley::co_handshake_as<P, Q>(transport, token = {})`
is the async form of `handshake_as`. The hello format,
acceptance rule, and error mapping match the synchronous
handshake. Cancellation through the token finishes the
handshake with `error::cancelled` and aborts the
channel. The exchange runs through one operation state
with the same exactly-once completion discipline as
endpoint operations.
`parley::co_negotiated_handshake<P>(transport, token
= {})` is the async form of `negotiated_handshake`,
returning `task<result<parley::async_negotiated_endpoint<P,
T, MaxFrame>>>`; `co_dispatch(visitor)` calls the
visitor with the negotiated generation's async endpoint
and returns a task of the visitor's result (the visitor
may return a value or a task of it).

### Operations

`async_endpoint<P, T, MaxFrame = default_max_frame>` is
move-only and consumed per operation, with the same
compile-time diagnostics as `endpoint`. Every operation
accepts an optional trailing `cancellation_token`.

| Operation | Awaited result |
|---|---|
| `co_send(msg, token?) &&` | `result<async_endpoint<Next, T, MaxFrame>>` |
| `co_recv(token?) &&` | `result<received<Msg, async_endpoint<Next, T, MaxFrame>>>` |
| `co_select(Label{}, token?) &&` / `co_select<Label>(token?)` | `result<async_endpoint<BranchCont, T, MaxFrame>>` |
| `co_offer(token?) &&` | `result<std::variant<offered<Label, async_endpoint<Cont, T, MaxFrame>>...>>` |
| `co_match(visitor, token?) &&` | `task<result<Value>>` |

```cpp
auto sent = co_await std::move(ep).co_send(Ask{42});
if (!sent) { /* sent.error() */ }
auto got = co_await std::move(sent).value().co_recv();
```

A failed operation consumes the endpoint, as in the
synchronous API. Using a consumed endpoint yields
`error::invalid_state`. `co_send` accepts arguments
constructible to the message type, as `send` does.

`co_match` mirrors `match`: handlers receive the branch
endpoint and may return `task<U>` or a plain `U`, where
`U` follows the synchronous rules — a uniform type,
`result<U>` flattening, or loop-outcome unification over
`again`/`done`/error returns. Coverage and agreement are
checked at compile time with the same diagnostics.

`co_loop(ep, body)` drives a recursive async endpoint:
`body(endpoint)` returns
`task<result<loop_outcome<EP, R>>>`, and `co_loop`
returns `task<result<R>>`. `co_body<R>(lambda)` (type
`parley::co_loop_body<R, F>`) wraps a
coroutine lambda returning a loop-shaped `task<U>` and
converts its result, as `body<R>` does synchronously.

### Flow chains

`parley::co_flow(ep)` (type `parley::co_flow_chain<EP,
Steps, OrigEP>`) starts a chain of async
operations written as one expression. Each step awaits
the previous step's result and runs its operation only
on success: the first failure short-circuits the chain
and later steps do not touch the transport. The chain
is awaitable; awaiting it yields the last step's
result. `parley::co_flow(ep, token)` applies one
cancellation token to every step.

```cpp
auto pong = co_await parley::co_flow(std::move(ep))
                .select(More{})
                .send(Ping{i})
                .recv();
if (!pong) { /* pong.error() */ }
ep = std::move(pong).value().next;
```

| Step | Awaited result |
|---|---|
| `send(msg)` | chain; awaiting yields `result<async_endpoint<Next, T, MaxFrame>>` |
| `select(Label{})` / `select<Label>()` | chain in the branch state |
| `recv()` | terminal: `task<result<received<Msg, NextEP>>>` |
| `offer()` | terminal: `task<result<std::variant<offered<...>>>>` |
| `match(visitor)` / `match(handlers...)` | terminal: `task<result<Value>>`, as `co_match` |
| `recv_then(fn)` | chain; `fn(received)` returns `result<EP>`, `task<result<EP>>`, or a chain |

Terminal steps return the operation's task; `match` is
terminal because it yields a unified value rather than
an endpoint. A chain ending in `send` or `select` is
awaited directly, and a chain may be stored and
awaited later. Chains compose with `co_loop` bodies:
a body returns `again(...)` or `done(...)` from the
awaited chain result as from a raw operation.

Endpoint consumption, cancellation, and compile-time
diagnostics are identical to the raw operations: a
step at the wrong protocol head, with the wrong
message type, or with an unknown label fails to
compile with the operation's diagnostic. The message
argument of `send` is stored by decayed value in the
step until it runs.

One coroutine frame drives a whole chain, in
addition to the operation state the raw operations
allocate. `recv_then` continuations and `match`
handlers run in their own coroutine frames, as they
may await. Measured over the in-memory transport, a
three-step chain costs about one extra allocation per
round trip over the raw operations.

`parley::co_mp_flow(ep[, token])` (type
`parley::co_mp_flow_chain<EP, Steps, OrigEP>`) is the multiparty
chain, with `send_to(Role{}, msg)` / `send_to<To>(msg)`,
`recv_from(Role{})` / `recv_from<From>()`,
`recv_then(Role{}, fn)`, `select(Label{})` /
`select<Label>()`, `offer()`, and `match`, under the
same semantics.

### Cancellation

`cancellation_source` cancels its `cancellation_token`s.
Tokens are passed per operation; a default-constructed
token never cancels. `cancel()` is thread-safe and may
run on any thread. `cancellation_registration(token, fn)`
registers a callback: destroying the registration (or
calling `reset()`) unregisters it; a callback
registered on an already-cancelled token runs
immediately. Registered callbacks run outside the
internal lock.

Cancelling an operation fails it with `error::cancelled`
(`error_info{cancelled, 0, 0}`) and consumes the
endpoint. An operation started with an already-cancelled
token fails immediately without touching the transport.
When the transport provides `abort()`, cancellation
calls it so the pending completion runs and operation
state is released; a completion arriving after
cancellation is ignored.

### Lifetime

An operation's buffers and transport are held by shared
operation state until the transport's completion runs.
A completion never touches freed memory and never
resumes a destroyed coroutine frame.

`async_endpoint::transport()` (and
`async_mp_endpoint::transport()`) returns the owned
transport for transport-level control. Call it only
while no operation is in flight: an in-flight
operation owns the channel, and the reference is valid
only while the endpoint object is alive and idle.

Destroying a task whose operation is still pending is
permitted only when no completion can run concurrently
with the destruction: cancel the operation first and
destroy the task after the completion has run, or keep
the task alive until the operation completes.

A coroutine lambda's captures must outlive the task the
lambda creates: the lambda object and anything it
captures by reference are used through the coroutine
frame. Bind capturing lambdas to named variables before
invoking them.

### task and sync_wait

`parley::task<T>` is a minimal lazy coroutine type: it
starts on `start()` or on first `co_await`, completion
transfers symmetrically to the awaiting coroutine, and
an exception escaping the body is rethrown by
`await_resume`. `sync_wait(task<T>&&)` starts the task
and blocks the calling thread until it completes;
completions must be driven inline by the task's own
operations or by other threads — `sync_wait` pumps
nothing.

parley awaitables are plain standard awaitables and
work inside coroutine types whose promise does not
restrict `co_await` through `await_transform`, without
`parley::task`. `asio::awaitable` restricts `co_await`
to Asio async operations and other `asio::awaitable`
values, so Asio integration is at the transport seam:
the endpoint coroutines are `parley::task`, started
from Asio completion handlers, and Asio drives the
transport completions.

### In-memory async transports

`async_memory_transport` is a thread-safe in-memory pair
with inline completions: `async_send` delivers to the
peer's inbox and completes a pending peer receive
synchronously; `async_recv` completes synchronously when
bytes are available and stays pending otherwise.
`close()` completes the peer's pending receive with
`closed` once its inbox is drained; `abort()` completes
this end's pending receive with `closed`.
`make_async_memory_pair()` creates the two ends;
`async_memory_pair<P>()` returns the dual endpoint
first, then the endpoint for `P`:

```cpp
auto [server, client] = parley::async_memory_pair<proto>();
```

### Asio adapter

`examples/async_asio_ping_pong.cxx` runs a protocol
over loopback TCP with standalone Asio. The transport
wraps an `asio::ip::tcp::socket`:

| parley operation | Asio mapping |
|---|---|
| `async_send(data, size, done)` | `asio::async_write`; the handler calls `done(!ec)` |
| `async_recv(data, size, done)` | `socket.async_read_some`; the handler calls `done({bytes, n})`, `done({closed, 0})` on `asio::error::eof`, `done({error, 0})` otherwise |
| `abort()` | `socket.cancel()` |

The endpoint coroutines are `parley::task`, started
from the accept/connect completion handlers;
`io_context::run()` drives every completion. The
example builds only with
`-DPARLEY_BUILD_ASIO_EXAMPLE=ON`, which fetches
standalone Asio 1.32.0; the library has no Asio
dependency.

### Multiparty async endpoints

`async_mp_endpoint<G, Role, T = async_mp_channel,
MaxFrame>` runs Role's projection with awaitable
operations, mirroring `mp_endpoint`:

| Operation | Awaited result |
|---|---|
| `co_send_to(To{}, msg, token?) &&` / `co_send_to<To>(msg, token?)` | `result<async_mp_endpoint<...>>` |
| `co_recv_from(From{}, token?) &&` / `co_recv_from<From>(token?)` | `result<received<Msg, async_mp_endpoint<...>>>` |
| `co_select(Label{}, token?) &&` / `co_select<Label>(token?)` | sends the branch-index frame to every recipient role, in roles-list order |
| `co_offer(token?) &&` | `result<std::variant<mp_offered<Label, async_mp_endpoint<...>>...>>` |
| `co_match(visitor, token?) &&` | `task<result<Value>>`, as the binary `co_match` |

Wrong role, wrong message type, unknown label, and
unhandled branches are compile-time errors with the
same diagnostics as the synchronous multiparty endpoint.

`async_mp_memory_hub` provides role-addressed channels
with inline completions; `make_async_mp_session<G>()`
returns a tuple of endpoints over a hub, one per role
in roles-list order:

```cpp
auto [client, server, logger] =
    parley::make_async_mp_session<auth_log>();
auto sent = co_await std::move(client).co_send_to(Server{}, Auth{7});
```

`parley::co_mp_handshake<G, Role>(channel, token = {})`
is the async form of `mp_handshake`, returning
`task<result<async_mp_endpoint<G, Role>>>`; per-peer
hello exchanges run in roles-list order with
exactly-once completion, and cancellation finishes
with `error::cancelled` and aborts the channel.
`parley::co_mp_handshake_as<G2, G, Role>(channel, token
= {})` is the async form of `mp_handshake_as`.
`parley::co_mp_negotiated_handshake<G, Role>(channel,
token = {})` returns
`task<result<parley::async_mp_negotiated_endpoint<G,
Role, T, MaxFrame>>>`; `generation()` reports the
negotiated generation and `co_dispatch(visitor)` calls
the visitor with the negotiated generation's endpoint.
`async_mp_endpoint` also provides `coerce<G2>()` and
`coerce_local<NewLocal>()` with the synchronous
endpoint's requirements.

## C++20 layer

With concepts available (`__cpp_concepts`), parley also
provides `parley::protocol<P>` and `parley::transport<T>`
concepts mirroring the static_assert checks, and
`parley::subtype_of<P, Q>` / `parley::wire_compatible_with<P, Q>`
concepts mirroring the subtyping traits, for use in
user signatures. The curated static_assert diagnostics
remain the primary error surface on every standard; no API
requires C++20.

## Version

`version.hxx` provides the macros `PARLEY_VERSION`,
`PARLEY_VERSION_MAJOR`, `PARLEY_VERSION_MINOR`, and
`PARLEY_VERSION_PATCH`, and the constants
`parley::version_major`, `parley::version_minor`, and
`parley::version_patch`. Stability posture: see
`docs/stability.md`.
