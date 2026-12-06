// Must not compile: co_handshake over a non-protocol type.
#include <parley/async.hxx>
parley::task<void> run() {
    auto r = co_await parley::co_handshake<int>(
        parley::async_memory_transport{});
    (void)r;
    co_return;
}
int main() { return 0; }
