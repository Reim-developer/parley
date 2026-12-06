// Must not compile: a uint8_t send does not refine a
// bool send.
#include <parley/parley.hxx>

#include <cstdint>

namespace {
struct Server {};
}  // namespace

int main() {
    parley::assert_lsubtype<parley::lsend<Server, std::uint8_t>,
                            parley::lsend<Server, bool>>();
    return 0;
}
