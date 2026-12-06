// Must not compile: handshake_as<P, Q> requires
// P <: Q; here P selects a label Q does not offer.
#include <parley/parley.hxx>
struct Query {};
struct Extra {};
template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Extra> : std::integral_constant<std::uint64_t, 2> {};
int main() {
    using P = parley::select<parley::branch<Query, parley::end>,
                             parley::branch<Extra, parley::end>>;
    using Q = parley::select<parley::branch<Query, parley::end>>;
    auto t = parley::make_memory_pair();
    auto ep = parley::handshake_as<P, Q>(std::move(t.first));
    return ep.has_value() ? 0 : 1;
}
