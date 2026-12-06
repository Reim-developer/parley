// Must not compile: co_handshake_as over a non-protocol type.
#include <parley/async.hxx>
parley::task<void> run() {
    auto r = co_await parley::co_handshake_as<int, parley::end>(
        parley::async_memory_transport{});
    (void)r;
    co_return;
}
int main() { return 0; }
