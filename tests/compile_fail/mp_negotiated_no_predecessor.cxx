// Must not compile: negotiated generations require a
// predecessor declaration.
#include "mp_subtype_protocols.hxx"

namespace parley {
template <>
struct payload_tag<mp_fail::Auth> : field_tags<std::uint32_t> {};
template <>
struct payload_tag<mp_fail::Welcome> : field_tags<std::uint32_t> {};
}  // namespace parley

int main() {
    parley::mp_memory_hub hub{3};
    auto ep = parley::mp_negotiated_handshake<mp_fail::g1,
                                              mp_fail::Client>(
        hub.channel(0));
    (void)ep;
    return 0;
}
