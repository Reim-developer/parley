// Must not compile: native acceptance of a
// width-evolved predecessor requires wire
// compatibility; width evolution uses negotiated
// generations.
#include "mp_subtype_protocols.hxx"

namespace {
// g1 plus a projectable Ping branch appended.
using g3 = parley::global<
    mp_fail::roles3,
    parley::gseq<
        parley::gmsg<mp_fail::Client, mp_fail::Server, mp_fail::Auth>,
        parley::gmsg<mp_fail::Server, mp_fail::Client, mp_fail::Welcome>,
        parley::grec<
            mp_fail::Loop,
            parley::gchoice<
                mp_fail::Client,
                parley::gbranch<mp_fail::Query,
                                parley::gseq<parley::gmsg<mp_fail::Client,
                                                          mp_fail::Server,
                                                          std::uint32_t>,
                                             parley::gmsg<mp_fail::Server,
                                                          mp_fail::Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<mp_fail::Server,
                                                          mp_fail::Client,
                                                          std::uint32_t>,
                                             parley::gvar<mp_fail::Loop>>>,
                parley::gbranch<mp_fail::Quit,
                                parley::gseq<parley::gmsg<mp_fail::Client,
                                                          mp_fail::Server,
                                                          std::uint32_t>,
                                             parley::gmsg<mp_fail::Server,
                                                          mp_fail::Logger,
                                                          std::uint8_t>>>,
                parley::gbranch<mp_fail::Ping,
                                parley::gseq<parley::gmsg<mp_fail::Client,
                                                          mp_fail::Server,
                                                          std::uint32_t>,
                                             parley::gmsg<mp_fail::Server,
                                                          mp_fail::Logger,
                                                          std::uint8_t>,
                                             parley::gvar<mp_fail::Loop>>>>>>>;
}  // namespace

namespace parley {
template <>
struct global_predecessor<g3> {
    using type = mp_fail::g1;
};
template <>
struct payload_tag<mp_fail::Auth> : field_tags<std::uint32_t> {};
template <>
struct payload_tag<mp_fail::Welcome> : field_tags<std::uint32_t> {};
}  // namespace parley

int main() {
    parley::mp_memory_hub hub{3};
    auto ep = parley::mp_handshake<g3, mp_fail::Client>(hub.channel(0));
    (void)ep;
    return 0;
}
