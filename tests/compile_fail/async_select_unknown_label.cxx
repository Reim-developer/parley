// Must not compile: the label is not a branch of the choice.
#include <parley/async.hxx>
struct X {};
struct Y {};
int main() {
    using proto = parley::select<parley::branch<X, parley::end>>;
    auto [b, a] = parley::async_memory_pair<proto>();
    auto r = std::move(a).co_select(Y{});
    (void)r; (void)b;
    return 0;
}
