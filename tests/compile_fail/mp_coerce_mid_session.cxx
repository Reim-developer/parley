// Must not compile: coerce requires a session-start
// endpoint.
#include "mp_subtype_protocols.hxx"

int main() {
    auto session = parley::make_mp_session<mp_fail::g1>();
    auto sent = std::move(std::get<0>(session))
                    .send_to(mp_fail::Server{}, mp_fail::Auth{1});
    auto coerced = std::move(sent).value().template coerce<mp_fail::g1>();
    (void)coerced;
    return 0;
}
