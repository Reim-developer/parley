// Must not compile: co_loop body outcome names a different endpoint.
#include <parley/async.hxx>
struct L {};
using proto = parley::rec<L, parley::send<int, parley::var<L>>>;
using wrong_ep = parley::async_endpoint<parley::end,
                                        parley::async_memory_transport>;
using ep_t = parley::async_endpoint<proto,
                                    parley::async_memory_transport>;

parley::task<parley::result<parley::loop_outcome<wrong_ep, int>>>
bad_body(ep_t) {
    co_return parley::error::transport_error;
}

parley::task<void> run(ep_t ep) {
    auto r = co_await parley::co_loop(std::move(ep), &bad_body);
    (void)r;
    co_return;
}

int main() {
    auto [a, b] = parley::async_memory_pair<proto>();
    (void)a;
    parley::sync_wait(run(std::move(b)));
    return 0;
}
