// Must not compile: handshake over an unbound var.
#include <parley/parley.hxx>
struct L {};
int main() {
    auto transports = parley::make_memory_pair();
    auto r = parley::handshake<parley::var<L>>(std::move(transports.first));
    (void)r;
    return 0;
}
