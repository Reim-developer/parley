// Must not compile: the label is not a branch of the
// choice, selected through a flow chain.
#include <parley/async.hxx>
struct X {};
struct Y {};
int main() {
    using proto = parley::select<parley::branch<X, parley::end>>;
    auto [b, a] = parley::async_memory_pair<proto>();
    auto chain = parley::co_flow(std::move(a)).select(Y{});
    (void)chain; (void)b;
    return 0;
}
