// Must not compile: recv<A> is not the dual of recv<A>.
#include <parley/parley.hxx>
struct A {};
int main() {
    auto [a, b] = parley::make_pair<parley::recv<A>, parley::recv<A>>();
    (void)a; (void)b;
    return 0;
}
