// Must not compile: multiparty subtyping requires
// global protocol types.
#include "mp_subtype_protocols.hxx"

int main() {
    parley::assert_mp_subtype<int, mp_fail::g1>();
    return 0;
}
