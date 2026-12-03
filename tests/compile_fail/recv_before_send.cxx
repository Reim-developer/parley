// Must not compile: the protocol expects send first.
#include <parley/parley.hxx>
struct A {};
int main() {
    auto [a, b] = parley::make_pair<parley::send<A>>();
    auto r = std::move(a).recv();
    (void)r; (void)b;
    return 0;
}
