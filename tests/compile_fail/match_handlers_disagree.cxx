// Must not compile: match handlers return different types.
#include <parley/parley.hxx>
#include <string>
struct X {};
struct Y {};
using proto = parley::offer<parley::branch<X, parley::end>,
                             parley::branch<Y, parley::end>>;
int main() {
    auto [a, b] = parley::make_pair<proto>();
    auto r = std::move(a).match(
        parley::handler<X>([](auto&&) { return 1; }),
        parley::handler<Y>([](auto&&) { return std::string{"s"}; }));
    (void)r; (void)b;
    return 0;
}
