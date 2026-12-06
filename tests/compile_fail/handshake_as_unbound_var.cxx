// Must not compile: handshake_as wire protocol has an unbound var.
#include <parley/parley.hxx>
struct L {};
int main() {
    auto transports = parley::make_memory_pair();
    auto r = parley::handshake_as<parley::send<int>, parley::var<L>>(
        std::move(transports.first));
    (void)r;
    return 0;
}
