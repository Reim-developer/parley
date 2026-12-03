# parley design

## Why session types

Two programs that communicate must agree on a script: who
sends what, in which order, and which choices each side may
make. In ordinary C++ that script lives in documentation,
comments, and runtime checks, so script violations —
sending before authenticating, answering twice, forgetting
a branch — surface as deadlocks and desynchronization in
production.

Session types write the script once, as a type. The
endpoint's type is its position in the script; each
operation moves the endpoint to the next position, and
operations the script forbids at the current position do
not exist on that type. The peer's script is the dual,
derived mechanically, so the two sides cannot disagree
about the script itself. What remains at runtime is only
what types cannot know: whether the transport works and
whether the peer's bytes decode.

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

Diagnostics are a designed surface, because a session
types library whose errors are template traces will not be
used. The techniques, in order of importance:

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

Template metaprogramming is the mechanism, so compile time
is measured like a benchmark. Example translation units
compile in roughly 1.4–2.7 s (gcc/clang, C++17/C++20,
-O2); a generated 50-step sequential protocol and a
5-deep nested recursion compile in about 1.3 s. The
metafunctions are linear structural recursions; the main
cost drivers are the standard headers parley pulls in
(`<variant>`, `<condition_variable>` for the memory
transport), not the protocol algebra.

## Scope and roadmap

v0.1.0 is binary (two-party) session types. Deliberately
out of scope, in roadmap order:

- **Multiparty session types (v0.2)**: a global protocol
  over named roles, projected to per-role local types,
  with compile-time checks that the projection is
  well-formed (every choice is known to the roles it
  affects). This is the main theoretical step beyond
  binary duality.
- **Subtyping**: using an endpoint where a supertype
  protocol is expected (e.g. an offer with extra branches).
- **Asynchronous subtyping / buffering**: relaxing strict
  alternation where message reordering is safe.
- **Protocol evolution checks**: static_asserts that a new
  protocol version is dual-compatible with the old one
  where intended.

Non-goals: I/O and transports beyond the in-memory pair,
serialization frameworks (codecs stay a thin customization
point), and runtime protocol reflection.
