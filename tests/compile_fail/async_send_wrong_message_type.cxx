// Must not compile: co_send carries the wrong message type.
#include <parley/async.hxx>
struct A {};
struct B {};
int main() {
    auto [b, a] = parley::async_memory_pair<parley::send<A>>();
    auto r = std::move(a).co_send(B{});
    (void)r; (void)b;
    return 0;
}
