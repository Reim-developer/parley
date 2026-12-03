// Must not compile: no operation is allowed after end.
#include <parley/parley.hxx>
struct A {};
int main() {
    auto [a, b] = parley::make_pair<parley::end>();
    auto r = std::move(a).send(A{});
    (void)r; (void)b;
    return 0;
}
