// Must not compile: send carries the wrong message type.
#include <parley/parley.hxx>
struct A {};
struct B {};
int main() {
    auto [a, b] = parley::make_pair<parley::send<A>>();
    auto r = std::move(a).send(B{});
    (void)r; (void)b;
    return 0;
}
