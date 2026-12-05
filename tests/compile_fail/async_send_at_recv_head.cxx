// Must not compile: the protocol expects recv first.
#include <parley/async.hxx>
struct A {};
int main() {
    auto [b, a] = parley::async_memory_pair<parley::recv<A>>();
    auto r = std::move(a).co_send(A{});
    (void)r; (void)b;
    return 0;
}
