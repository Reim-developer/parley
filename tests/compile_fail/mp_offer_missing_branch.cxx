// match visitor does not handle every branch.
#include <parley/mp_endpoint.hxx>

struct A {};
struct B {};
struct X {};
struct Y {};

using G = parley::global<
    parley::roles<A, B>,
    parley::gseq<parley::gmsg<A, B, unsigned>,
                 parley::gchoice<
                     A, parley::gbranch<X, parley::gmsg<A, B, unsigned>>,
                     parley::gbranch<Y, parley::gend>>>>;

int main() {
    parley::mp_endpoint<G, B> ep;
    auto r0 = std::move(ep).recv_from<A>();
    auto r = std::move(r0).value().next.match(
        [](parley::mp_offered<
               X, parley::mp_endpoint<G, B, parley::mp_channel,
                                      parley::default_max_frame,
                                      parley::lrecv<A, unsigned,
                                                    parley::lend>>>&&) {
            return 0;
        });
    (void)r;
}
