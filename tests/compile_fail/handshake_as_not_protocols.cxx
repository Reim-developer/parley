// Must not compile: handshake_as over a non-protocol type.
#include <parley/parley.hxx>
int main() {
    auto transports = parley::make_memory_pair();
    auto r = parley::handshake_as<int, parley::end>(std::move(transports.first));
    (void)r;
    return 0;
}
