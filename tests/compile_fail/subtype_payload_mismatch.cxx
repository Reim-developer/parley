// Must not compile: send<uint8_t> is not a subtype of
// send<bool> (a uint8_t encoding need not decode as bool).
#include <parley/parley.hxx>
#include <cstdint>
int main() {
    parley::assert_subtype<parley::send<std::uint8_t>,
                           parley::send<bool>>();
    return 0;
}
