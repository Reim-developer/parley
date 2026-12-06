// Must not compile: loop body returns a plain value.
#include <parley/parley.hxx>
struct L {};
using proto = parley::rec<L, parley::send<int, parley::var<L>>>;
int main() {
    auto [a, b] = parley::make_pair<proto>();
    auto r = parley::loop(std::move(a), [](auto&&) { return 42; });
    (void)r; (void)b;
    return 0;
}
