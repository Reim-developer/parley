// Must not compile: transport lacks the multiparty interface.
#include <parley/parley.hxx>
struct role_a {};
struct role_b {};
struct role_c {};
struct X {};
struct Y {};
struct M { std::uint32_t n; };
struct M2 { std::uint32_t n; };
struct L {};
using G = parley::global<parley::roles<role_a, role_b, role_c>, parley::gend>;
struct bad_transport {};
int main() {
    parley::mp_endpoint<G, role_b, bad_transport> ep{bad_transport{}};
    (void)ep;
    return 0;
}
