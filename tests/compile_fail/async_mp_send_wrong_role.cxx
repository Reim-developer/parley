// co_send_to addressed to a role the protocol does not
// expect here.
#include <parley/async.hxx>

struct A {};
struct B {};
struct C {};
struct M {
    unsigned n;
};

namespace parley {
template <>
struct codec<M> : struct_codec<M, &M::n> {};
}  // namespace parley

using G = parley::global<parley::roles<A, B, C>,
                          parley::gmsg<A, B, M>>;

int main() {
    parley::async_mp_endpoint<G, A> ep;
    auto r = std::move(ep).co_send_to<C>(M{1});
    (void)r;
}
