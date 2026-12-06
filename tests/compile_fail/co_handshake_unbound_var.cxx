// Must not compile: co_handshake over an unbound var.
#include <parley/async.hxx>
struct L {};
parley::task<void> run() {
    auto r = co_await parley::co_handshake<parley::var<L>>(
        parley::async_memory_transport{});
    (void)r;
    co_return;
}
int main() { return 0; }
