// Must not compile: two distinct branch labels in one
// fingerprinted protocol carry the same label_id
// value, so the fingerprint cannot distinguish them.
#include <parley/parley.hxx>

#include <cstdint>

struct Get {};
struct Delete {};

template <>
struct parley::label_id<Get> : std::integral_constant<std::uint64_t, 7> {};
template <>
struct parley::label_id<Delete> : std::integral_constant<std::uint64_t, 7> {};

using proto = parley::select<parley::branch<Get, parley::end>,
                             parley::branch<Delete, parley::end>>;

int main() {
    constexpr auto fp = parley::protocol_fingerprint_v<proto>;
    (void)fp;
    return 0;
}
