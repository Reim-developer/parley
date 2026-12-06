// Must not compile: wrong operation for the protocol head.
#include <parley/parley.hxx>
struct A {};
struct X {};
struct Y {};
int main() {
    auto [a, b] = parley::make_pair<parley::end>();
    auto r = std::move(a).select(X{});
    (void)r; (void)b;
    return 0;
}
