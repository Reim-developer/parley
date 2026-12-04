// Misuse: a global message from a role to itself.
#include <parley/global.hxx>

namespace {
struct A {};
struct B {};
struct M {};
}  // namespace

int main() {
    parley::global<parley::roles<A, B>, parley::gmsg<A, A, M>> g;
    (void)g;
    return 0;
}
