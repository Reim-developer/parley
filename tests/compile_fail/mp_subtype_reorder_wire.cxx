// Must not compile: see mp_subtype_protocols.hxx.
#include "mp_subtype_protocols.hxx"

int main() {
    parley::assert_mp_wire_compatible<mp_fail::g_reordered, mp_fail::g1>();
    return 0;
}
