// Must not compile: fingerprinting a global protocol
// whose branch labels have no explicit label_id
// (regression 021, multiparty path).
#include <parley/parley.hxx>

#include <cstdint>

struct Client {};
struct Server {};
struct Logger {};
struct Query {};
struct Quit {};
struct Loop {};

using g = parley::global<
    parley::roles<Client, Server, Logger>,
    parley::grec<
        Loop,
        parley::gchoice<
            Client,
            parley::gbranch<Query,
                            parley::gseq<parley::gmsg<Client, Server,
                                                      std::uint32_t>,
                                         parley::gmsg<Server, Logger,
                                                      std::uint8_t>,
                                         parley::gvar<Loop>>>,
            parley::gbranch<Quit,
                            parley::gseq<parley::gmsg<Client, Server,
                                                      std::uint32_t>,
                                         parley::gmsg<Server, Logger,
                                                      std::uint8_t>>>>>>;

int main() {
    constexpr auto fp = parley::global_fingerprint_v<g>;
    (void)fp;
    return 0;
}
