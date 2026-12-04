// Misuse: gvar used outside its grec.
#include <parley/global.hxx>

namespace {
struct A {};
struct B {};
struct M {};
struct L {};
}  // namespace

int main() {
    parley::global<parley::roles<A, B>,
                   parley::gmsg<A, B, M, parley::gvar<L>>> g;
    (void)g;
    return 0;
}
