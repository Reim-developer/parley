// Must not compile: wrong operation for the protocol head.
#include <parley/parley.hxx>
struct A {};
struct X {};
struct Y {};
int main() {
    auto [a, b] = parley::make_pair<parley::select<parley::branch<X, parley::end>, parley::branch<Y, parley::end>>>();
    auto r = std::move(a).send(A{});
    (void)r; (void)b;
    return 0;
}
