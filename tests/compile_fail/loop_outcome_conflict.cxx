// Loop match handlers naming different loop result types.
#include <parley/parley.hxx>

struct L {};
struct A {};
struct B {};
struct M {
    unsigned n;
};

namespace parley {
template <>
struct codec<M> : struct_codec<M, &M::n> {};
}  // namespace parley

using proto = parley::rec<
    L, parley::offer<parley::branch<A, parley::recv<M, parley::var<L>>>,
                     parley::branch<B, parley::end>>>;

int main() {
    parley::endpoint<proto, parley::memory_transport> ep{
        parley::memory_transport{}};
    auto r = parley::loop(
        std::move(ep), parley::body<int>([](auto&& e) {
            return std::move(e).match(
                parley::handler<A>(
                    [](auto&&) { return parley::done(1); }),
                parley::handler<B>(
                    [](auto&&) { return parley::done("x"); }));
        }));
    (void)r;
}
