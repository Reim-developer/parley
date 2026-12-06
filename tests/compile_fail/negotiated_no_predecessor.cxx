// Must not compile: negotiated generations require a
// predecessor declaration.
#include <parley/parley.hxx>

struct Ping {};

using proto = parley::send<Ping>;

int main() {
    auto t = parley::make_memory_pair();
    auto ep = parley::negotiated_handshake<proto>(std::move(t.first));
    return ep.has_value() ? 0 : 1;
}
