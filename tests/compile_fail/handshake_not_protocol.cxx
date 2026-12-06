// Must not compile: handshake over a non-protocol type.
#include <parley/parley.hxx>
int main() {
    auto transports = parley::make_memory_pair();
    auto r = parley::handshake<int>(std::move(transports.first));
    (void)r;
    return 0;
}
