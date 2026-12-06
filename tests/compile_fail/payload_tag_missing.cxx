// Must not compile: fingerprinting needs a payload_tag.
#include <parley/parley.hxx>
struct S { std::uint32_t n; };
int main() {
    constexpr auto fp = parley::protocol_fingerprint_v<parley::send<S>>;
    (void)fp;
    return 0;
}
