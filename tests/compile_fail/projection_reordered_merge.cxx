// Must not compile: the Logger cannot observe the outer
// choice before the inner one, and the inner offers carry
// different label sequences ({InnerX, InnerY} against
// {InnerY, InnerX}). Merging them would misread positional
// selection indices, so the choice is not projectable.
#include <parley/parley.hxx>

#include <cstdint>

namespace {

struct Client {};
struct Server {};
struct Logger {};
struct OuterA {};
struct OuterB {};
struct InnerX {};
struct InnerY {};

using roles3 = parley::roles<Client, Server, Logger>;

using inner_a = parley::gchoice<
    Server,
    parley::gbranch<InnerX, parley::gmsg<Server, Logger, std::uint8_t>>,
    parley::gbranch<InnerY,
                    parley::gseq<parley::gmsg<Server, Logger, std::uint8_t>,
                                 parley::gmsg<Server, Logger, std::uint8_t>>>>;

using inner_b = parley::gchoice<
    Server,
    parley::gbranch<InnerY,
                    parley::gseq<parley::gmsg<Server, Logger, std::uint8_t>,
                                 parley::gmsg<Server, Logger, std::uint8_t>>>,
    parley::gbranch<InnerX, parley::gmsg<Server, Logger, std::uint8_t>>>;

using g_incoherent = parley::global<
    roles3,
    parley::gchoice<
        Client,
        parley::gbranch<OuterA,
                        parley::gseq<parley::gmsg<Client, Server,
                                                  std::uint32_t>,
                                     inner_a>>,
        parley::gbranch<OuterB,
                        parley::gseq<parley::gmsg<Client, Server,
                                                  std::uint32_t>,
                                     inner_b>>>>;

}  // namespace

int main() {
    auto session = parley::make_mp_session<g_incoherent>();
    (void)session;
    return 0;
}
