// Must not compile: mid-session local replacement
// requires wire compatibility (branch index alignment).
#include "mp_subtype_protocols.hxx"

namespace {
using reordered = parley::lselect<
    parley::roles<mp_fail::Server>,
    parley::lbranch<mp_fail::Quit>, parley::lbranch<mp_fail::Query>>;
using ordered = parley::lselect<
    parley::roles<mp_fail::Server>,
    parley::lbranch<mp_fail::Query>, parley::lbranch<mp_fail::Quit>>;
}  // namespace

int main() {
    parley::mp_endpoint<mp_fail::g1, mp_fail::Client, parley::mp_channel,
                        parley::default_max_frame, ordered>
        ep;
    auto replaced = std::move(ep).template coerce_local<reordered>();
    (void)replaced;
    return 0;
}
