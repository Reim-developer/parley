// Must not compile: coercing to a protocol with an
// added branch is not a subtype refinement.
#include "mp_subtype_protocols.hxx"

int main() {
    auto session = parley::make_mp_session<mp_fail::g1>();
    auto coerced =
        std::move(std::get<0>(session)).template coerce<mp_fail::g_ping>();
    (void)coerced;
    return 0;
}
