// Must not compile: a reordered predecessor is a
// subtype but not wire-compatible; native handshake
// acceptance requires wire compatibility. Serving the
// reordered generation requires negotiated_handshake.
#include <parley/parley.hxx>
struct Query {};
struct Quit {};
template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};
using P1 = parley::select<parley::branch<Query, parley::end>,
                           parley::branch<Quit, parley::end>>;
using P2 = parley::select<parley::branch<Quit, parley::end>,
                           parley::branch<Query, parley::end>>;
template <>
struct parley::predecessor<P2> {
    using type = P1;
};
int main() {
    auto t = parley::make_memory_pair();
    auto ep = parley::handshake<P2>(std::move(t.first));
    return ep.has_value() ? 0 : 1;
}
