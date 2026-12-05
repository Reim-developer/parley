// Must not compile: the protocol expects recv first,
// and the flow chain step carries the same diagnostic
// as the raw operation.
#include <parley/async.hxx>
struct A {};
int main() {
    auto [b, a] = parley::async_memory_pair<parley::recv<A>>();
    auto chain = parley::co_flow(std::move(a)).send(A{});
    (void)chain; (void)b;
    return 0;
}
