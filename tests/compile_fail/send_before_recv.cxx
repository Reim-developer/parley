// Must not compile: the protocol expects recv first.
#include <parley/parley.hxx>
struct A {};
int main() {
    auto [a, b] = parley::make_pair<parley::recv<A>>();
    auto r = std::move(a).send(A{});
    (void)r; (void)b;
    return 0;
}
