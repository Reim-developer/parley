// Must not compile: fingerprinting a protocol whose
// branch labels have no explicit label_id. Two
// protocols differing only in label identity would
// otherwise fingerprint identically (regression 021).
#include <parley/parley.hxx>

struct Get {};
struct Delete {};
struct Fetch {};
struct Remove {};

using proto_a = parley::select<parley::branch<Get, parley::end>,
                               parley::branch<Delete, parley::end>>;
using proto_b = parley::select<parley::branch<Fetch, parley::end>,
                               parley::branch<Remove, parley::end>>;

int main() {
    constexpr auto fa = parley::protocol_fingerprint_v<proto_a>;
    constexpr auto fb = parley::protocol_fingerprint_v<proto_b>;
    (void)fa;
    (void)fb;
    return 0;
}
