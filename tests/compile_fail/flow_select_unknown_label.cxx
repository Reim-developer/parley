// select of a label that is not a branch, through a chain.
#include <parley/parley.hxx>

struct A {};
struct B {};
struct C {};

int main() {
    using proto = parley::select<parley::branch<A, parley::end>,
                                 parley::branch<B, parley::end>>;
    parley::endpoint<proto, parley::memory_transport> ep{
        parley::memory_transport{}};
    auto r = parley::flow(std::move(ep)).select(C{}).done();
    (void)r;
}
