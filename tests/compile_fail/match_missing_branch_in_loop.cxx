// Must not compile: a loop match missing one offer
// handler. The coverage diagnostic is the only parley
// diagnostic; no loop-shape cascade follows it.
#include <parley/parley.hxx>

#include <cstdint>

struct L1 {};
struct L2 {};
struct L3 {};
struct Loop {};

using proto = parley::rec<
    Loop, parley::offer<
              parley::branch<L1, parley::seq<parley::recv<std::uint32_t>,
                                             parley::var<Loop>>>,
              parley::branch<L2, parley::seq<parley::recv<std::uint32_t>,
                                             parley::var<Loop>>>,
              parley::branch<L3, parley::recv<std::uint32_t>>>>;

int main() {
    auto t = parley::make_memory_pair();
    parley::endpoint<proto, parley::memory_transport> ep(
        std::move(t.first));
    auto r = parley::loop(std::move(ep), [](auto ep2) {
        return std::move(ep2).match(
            parley::handler<L1>([](auto e) {
                auto got = std::move(e).recv();
                return parley::again(std::move(got).value().next);
            }),
            parley::handler<L2>([](auto e) {
                auto got = std::move(e).recv();
                return parley::again(std::move(got).value().next);
            }));
    });
    return r.has_value() ? 0 : 1;
}
