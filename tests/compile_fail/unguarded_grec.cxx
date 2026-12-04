// Misuse: unguarded recursion in a global protocol.
#include <parley/global.hxx>

namespace {
struct A {};
struct B {};
struct L {};
}  // namespace

int main() {
    parley::global<parley::roles<A, B>,
                   parley::grec<L, parley::gvar<L>>> g;
    (void)g;
    return 0;
}
