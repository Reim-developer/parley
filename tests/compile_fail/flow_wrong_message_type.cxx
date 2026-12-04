// Wrong message type sent through a chain.
#include <parley/parley.hxx>

struct M {
    unsigned n;
};
struct Other {
    unsigned n;
};

namespace parley {
template <>
struct codec<M> : struct_codec<M, &M::n> {};
template <>
struct codec<Other> : struct_codec<Other, &Other::n> {};
}  // namespace parley

int main() {
    parley::endpoint<parley::send<M, parley::end>,
                     parley::memory_transport>
        ep{parley::memory_transport{}};
    auto r = parley::flow(std::move(ep)).send(Other{1}).done();
    (void)r;
}
