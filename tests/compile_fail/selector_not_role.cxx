// Misuse: choice selector is not a listed role.
#include <parley/global.hxx>

namespace {
struct A {};
struct B {};
struct C {};
struct Yes {};
struct No {};
}  // namespace

int main() {
    parley::global<parley::roles<A, B>,
                   parley::gchoice<C, parley::gbranch<Yes>,
                                   parley::gbranch<No>>> g;
    (void)g;
    return 0;
}
