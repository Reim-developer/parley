// Must not compile: wrong operation for the local protocol head.
#include <parley/parley.hxx>
struct role_a {};
struct role_b {};
struct role_c {};
struct X {};
struct Y {};
struct M { std::uint32_t n; };
struct M2 { std::uint32_t n; };
struct L {};
using G = parley::global<parley::roles<role_a, role_b, role_c>, parley::gchoice<role_a, parley::gbranch<X, parley::gmsg<role_a, role_b, M>>, parley::gbranch<Y, parley::gmsg<role_a, role_b, M2>>>>;

template <>
struct parley::codec<M> : parley::struct_codec<M, &M::n> {};

template <>
struct parley::codec<M2> : parley::struct_codec<M2, &M2::n> {};

int main() {
    parley::mp_memory_hub hub{3};
    parley::mp_endpoint<G, role_b> ep{hub.channel(1)};
    auto r = std::move(ep).template send_to<role_a>(M{1});
    (void)r;
    return 0;
}
