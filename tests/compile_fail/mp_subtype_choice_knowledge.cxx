// Must not compile: see mp_subtype_protocols.hxx.
#include "mp_subtype_protocols.hxx"

int main() {
    parley::assert_mp_subtype<mp_fail::g_no_quit_log, mp_fail::g1>();
    return 0;
}
