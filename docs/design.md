# parley design

## Model

A session protocol specifies, for one side of a two-party
conversation, the sequence of sends, receives, and choices
that side performs. parley represents the protocol as a
C++ type. An endpoint's type is its position in the
protocol; each operation consumes the endpoint and returns
it at the next position. An operation not permitted at the
current position does not compile. The peer's protocol is
the dual of the local protocol, computed by `dual_t`, so
both sides are derived from one definition. Runtime checks
cover only what types cannot determine: transport success
and decodability of the peer's bytes.

## Protocol algebra

Protocols are built from continuation-style combinators:
`send<T, Cont>` and `recv<T, Cont>` carry their
continuation explicitly, `select`/`offer` take labeled
branches, `rec<L, Body>`/`var<L>` give recursion, `end`
terminates. Continuation style is the core because duality
and substitution are structural recursions over it with no
special cases. `seq<Steps...>` is sugar: an `append`
metafunction splices each step's continuation into the
next, distributing into choice branches. `rec` and `var`
are only meaningful in tail position, so `seq` requires
them last, with a diagnostic saying so.

Duality swaps send/recv and select/offer and recurses;
labels and recursion binders are preserved. It is an
involution by construction, and the test suite pins
`dual_t<dual_t<P>> == P` including through nested choices
and recursion.

Recursion uses mu-types with lazy unfolding. The endpoint
never materializes the infinite unfolding: a `head`
metafunction unfolds `rec` one step at a time (substituting
the whole `rec` for its `var`, respecting shadowing by
inner binders) until the head action is exposed, and each
operation's continuation already has the substitution
applied, so loop iterations reuse one endpoint
instantiation. Unfolding carries a depth budget; exhausting
it means the recursion is unguarded — a `var` reachable
without an intervening communication step — which is
rejected with a diagnostic naming the rule.

Well-formedness is checked where endpoints are formed:
protocol shape, every `var` bound by an enclosing `rec`,
distinct branch labels per choice, transport shape. Each
check has its own message.

## Endpoints and linearity

An endpoint is a linear resource: move-only, operations
`&&`-qualified, each operation consuming the endpoint and
returning the next state. C++ cannot enforce linearity
fully — a moved-from object still exists — so parley
tracks consumption with a flag: operating on a consumed
endpoint returns `error::invalid_state` instead of
undefined behavior. A failed operation also consumes the
endpoint, because after a transport failure the byte
stream's position is unknown; continuing would silently
desynchronize the session.

`offer` returns a variant of `offered<Label, Endpoint>`
alternatives. `match` layers a compile-time completeness
check over the same variant: the visitor must be callable
with every alternative and all handlers must agree on the
return type, so a missing branch handler is a compile
error with a curated message rather than a variant
instantiation trace.

## Framing and codecs

The library frames every message with a 4-byte
little-endian length prefix, so any byte-stream transport
works; message-boundary transports simply see one frame
per message. The length is checked against the endpoint's
frame limit before payload bytes are read, so a hostile
peer cannot force unbounded buffering. Branch selections
are frames carrying the 4-byte branch index; index order
is branch order in the protocol text, identical on both
sides by duality. An out-of-range index is
`error::protocol_violation`.

Codecs are a customization point (`parley::codec<T>`).
Arithmetic types get a portable fixed-width little-endian
encoding. Trivially copyable types get an object-
representation encoding documented as same-architecture
only. Everything else is the user's specialization, with
decode failure reported as `error::decode_failed`. Peer
misbehavior is always an error value: truncated frames,
oversized lengths, garbage payloads, and unknown branch
labels are covered by hostile-peer tests.

## Diagnostics strategy

Diagnostics are part of the specified interface. The
techniques, in order of importance:

1. Per-case `static_assert` messages naming the expected
   operation ("parley: protocol expects recv here, not
   send"), selected by head kind so exactly one fires.
2. Fallback types (monostate message type, end
   continuation, monostate variant) so return-type
   computation never hard-errors before the curated assert
   fires.
3. The compile-fail test harness: eight misuse programs
   must fail compilation with a required diagnostic
   substring, on every compiler and standard in CI. A
   regression in message quality fails the build.
4. C++20 concepts (`protocol`, `transport`) as named
   constraints for user signatures. The static_assert
   surface stays primary: concept-failure notes do not
   beat a sentence naming the expected operation.

`select` takes the label as a deduced value argument
(`select(Quit{})`) so generic code — recursive serve
functions, match visitors — needs no `template` keyword;
the explicit `select<Quit>()` form remains.

## Compile-time cost

Measured with gcc 13.3, C++17, -O2. Example translation
units compile in 1.4–2.6 s. Protocol types alone are
cheap: a generated 400-step sequential protocol with its
dual compiles in 0.7 s, because the head and duality
metafunctions unfold lazily. Executing every step costs
per-step endpoint instantiation: generated programs
performing 50, 100, and 200 sequential steps compile in
6.6 s, 13.0 s, and 29.7 s respectively, with the majority
of the time in optimization and code generation of the
per-state endpoint instantiations. Reducing per-state
instantiation cost is a v0.2 objective (see Scope and
roadmap).

## Runtime cost

Each send encodes into a freshly allocated buffer and
each receive allocates the frame payload: one allocation
per operation (measured: 4.0 allocations per
send/recv/send/recv round trip over the memory transport).
Eliminating steady-state allocation — reusable endpoint
buffers and stack encoding for fixed-size codecs — is a
v0.2 objective.

## Scope and roadmap

v0.1 is binary (two-party) session types. The v0.2 scope,
in order:

- **Multiparty session types**: a global protocol over
  named roles, projected to per-role local types by
  `project_t<G, Role>`. Projection checks are compile-time:
  every choice must be known to the roles it affects, and
  branch merges for uninvolved roles must be compatible;
  non-projectable global protocols are rejected with
  curated diagnostics. Endpoints are per role, over a
  role-addressed transport.
- **Zero steady-state allocation**: reusable encode and
  frame buffers owned by the endpoint; fixed-size codecs
  encode without allocation. Target: zero allocations per
  operation after warm-up.
- **Lower per-state compile cost**: endpoint operations
  delegate to a runtime core instantiated per
  (transport, message) pair rather than per protocol
  state, so code generation cost stops scaling with
  protocol length.
- **Codec coverage**: built-in codecs for
  `std::vector<T>`, `std::optional<T>`, `std::array<T, N>`,
  scoped enums, and pairs/tuples of codec-supported types.
- **Error context**: runtime errors carry the expected and
  observed values where applicable (frame length, branch
  index).
- **Verification**: a libFuzzer target for framing and
  codec decoding; property tests over generated protocols
  (duality involution, execution of generated legal
  traces, rejection of sampled illegal traces).

Later, in roadmap order:

- **Coroutine endpoints (C++20 layer)**: `co_await` forms
  of send/recv over the same protocol algebra; the C++17
  synchronous core is unchanged.
- **Subtyping**: using an endpoint where a supertype
  protocol is expected (e.g. an offer with extra branches).
- **Asynchronous subtyping / buffering**: relaxing strict
  alternation where message reordering is safe.
- **Protocol evolution checks**: static_asserts that a new
  protocol version is dual-compatible with the old one
  where intended.

Non-goals: I/O in the core library (transports remain
user-provided; adapters ship as examples), serialization
frameworks (codecs stay a thin customization point), and
runtime protocol reflection.
