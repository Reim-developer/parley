// Misuse: duplicate branch label in a global choice.
#include <parley/global.hxx>

namespace {
struct A {};
struct B {};
struct Yes {};
}  // namespace

int main() {
    parley::global<parley::roles<A, B>,
                   parley::gchoice<A, parley::gbranch<Yes>,
                                   parley::gbranch<Yes>>> g;
    (void)g;
    return 0;
}
