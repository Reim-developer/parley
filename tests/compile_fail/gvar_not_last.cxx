// Must not compile: invalid global protocol shape.
#include <parley/parley.hxx>
struct role_a {};
struct role_b {};
struct role_c {};
struct X {};
struct Y {};
struct M { std::uint32_t n; };
struct M2 { std::uint32_t n; };
struct L {};
using G = parley::global<parley::roles<role_a, role_b>, parley::grec<X, parley::gseq<parley::gmsg<role_a, role_b, M>, parley::gvar<X>, parley::gmsg<role_a, role_b, M>>>>;
int main() {
    auto session = parley::make_mp_session<G>();
    (void)session;
    return 0;
}
