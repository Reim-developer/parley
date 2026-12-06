// Must not compile: MP recv_then continuation returns a plain value.
#include <parley/async.hxx>
struct role_a {};
struct role_b {};
using G = parley::global<parley::roles<role_a, role_b>,
                          parley::gmsg<role_a, role_b, int>>;
using ep_t = parley::async_mp_endpoint<G, role_b>;

parley::task<void> run(ep_t ep) {
    auto r = co_await parley::co_mp_flow(std::move(ep))
                 .recv_then<role_a>([](auto&&) { return 42; });
    (void)r;
    co_return;
}

int main() {
    auto session = parley::make_async_mp_session<G>();
    parley::sync_wait(run(std::move(std::get<1>(session))));
    return 0;
}
