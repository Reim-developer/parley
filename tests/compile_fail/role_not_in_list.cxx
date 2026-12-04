// Misuse: a global message names a role outside the roles list.
#include <parley/global.hxx>

namespace {
struct A {};
struct B {};
struct C {};
struct M {};
}  // namespace

int main() {
    parley::global<parley::roles<A, B>, parley::gmsg<A, C, M>> g;
    (void)g;
    return 0;
}
