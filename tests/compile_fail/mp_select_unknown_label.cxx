// select with a label that is not a branch.
#include <parley/mp_endpoint.hxx>

struct A {};
struct B {};
struct X {};
struct Y {};
struct Z {};

using G = parley::global<
    parley::roles<A, B>,
    parley::gchoice<A, parley::gbranch<X, parley::gend>,
                     parley::gbranch<Y, parley::gend>>>;

int main() {
    parley::mp_endpoint<G, A> ep;
    auto r = std::move(ep).select<Z>();
    (void)r;
}
