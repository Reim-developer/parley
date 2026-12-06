// Must not compile: mp_handshake requires a global
// protocol type.
#include "mp_subtype_protocols.hxx"

int main() {
    parley::mp_memory_hub hub{3};
    auto ep = parley::mp_handshake<int, mp_fail::Client>(hub.channel(0));
    (void)ep;
    return 0;
}
