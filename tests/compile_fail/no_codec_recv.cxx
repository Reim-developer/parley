// Misuse: receiving a message type with no codec.
#include <parley/parley.hxx>

#include <cstdint>
#include <utility>

namespace {
struct Unregistered {
    const char* p;
    std::uint32_t n;
};
}  // namespace

int main() {
    auto [a, b] = parley::make_pair<parley::recv<Unregistered>>();
    auto r = std::move(a).recv();
    return r.has_value() ? 0 : 1;
}
