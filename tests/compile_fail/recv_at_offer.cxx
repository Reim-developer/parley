// Must not compile: recv() at an offer head. The
// head-kind diagnostic is the only parley diagnostic;
// no codec cascade follows it.
#include <parley/parley.hxx>

struct L1 {};
struct L2 {};
struct A {};
struct B {};

using proto = parley::offer<parley::branch<L1, parley::send<A>>,
                            parley::branch<L2, parley::send<B>>>;

int main() {
    auto t = parley::make_memory_pair();
    parley::endpoint<proto, parley::memory_transport> ep(
        std::move(t.first));
    auto r = std::move(ep).recv();
    return r.has_value() ? 0 : 1;
}
