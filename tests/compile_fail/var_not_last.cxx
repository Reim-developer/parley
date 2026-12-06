// Must not compile: var is not the last seq element.
#include <parley/parley.hxx>
struct L {};
int main() {
    auto [a, b] = parley::make_pair<
        parley::rec<L, parley::seq<parley::send<int>, parley::var<L>,
                                   parley::send<int>>>>();
    (void)a; (void)b;
    return 0;
}
