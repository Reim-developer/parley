// send through a chain whose protocol expects recv.
#include <parley/parley.hxx>

struct M {
    unsigned n;
};

namespace parley {
template <>
struct codec<M> : struct_codec<M, &M::n> {};
}  // namespace parley

int main() {
    parley::endpoint<parley::recv<M, parley::end>,
                     parley::memory_transport>
        ep{parley::memory_transport{}};
    auto r = parley::flow(std::move(ep)).send(M{1}).done();
    (void)r;
}
