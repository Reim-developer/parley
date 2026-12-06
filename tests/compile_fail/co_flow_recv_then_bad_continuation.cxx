// Must not compile: recv_then continuation returns a plain value.
#include <parley/async.hxx>
using proto = parley::recv<int>;
using ep_t = parley::async_endpoint<proto,
                                    parley::async_memory_transport>;

parley::task<void> run(ep_t ep) {
    auto r = co_await parley::co_flow(std::move(ep))
                 .recv_then([](auto&&) { return 42; });
    (void)r;
    co_return;
}

int main() {
    auto [a, b] = parley::async_memory_pair<proto>();
    (void)b;
    parley::sync_wait(run(std::move(a)));
    return 0;
}
