// send_to after the protocol has ended.
#include <parley/mp_endpoint.hxx>

struct A {};
struct B {};
struct M {
    unsigned n;
};

namespace parley {
template <>
struct codec<M> : struct_codec<M, &M::n> {};
}  // namespace parley

using G = parley::global<parley::roles<A, B>,
                          parley::gmsg<A, B, M>>;

int main() {
    parley::mp_endpoint<G, A> ep;
    auto r1 = std::move(ep).send_to<B>(M{1});
    auto r2 = std::move(r1).value().send_to<B>(M{2});
    (void)r2;
}
