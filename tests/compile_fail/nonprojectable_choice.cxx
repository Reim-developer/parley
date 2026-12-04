// Misuse: a choice a role cannot learn. Logger receives a
// log entry only in the Query branch and has no interaction
// with Client, so its branches cannot merge and no
// selection offer can be placed.
#include <parley/projection.hxx>

namespace {
struct Client {};
struct Server {};
struct Logger {};
struct Loop {};
struct Query {};
struct Quit {};
struct LogEntry {};
}  // namespace

int main() {
    using G = parley::global<
        parley::roles<Client, Server, Logger>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<
                    Query,
                    parley::gseq<parley::gmsg<Server, Logger, LogEntry>,
                                 parley::gvar<Loop>>>,
                parley::gbranch<Quit, parley::gend>>>>;
    using local = parley::project_t<G, Logger>;
    local l;
    (void)l;
    return 0;
}
