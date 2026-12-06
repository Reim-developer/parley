// Must not compile: invalid multiparty endpoint construction.
#include <parley/parley.hxx>
struct role_a {};
struct role_b {};
struct role_c {};
struct X {};
struct Y {};
struct M { std::uint32_t n; };
struct M2 { std::uint32_t n; };
struct L {};
using G = parley::global<parley::roles<role_a, role_b, role_c>, parley::gend>;

template <>
struct parley::codec<M> : parley::struct_codec<M, &M::n> {};

template <>
struct parley::codec<M2> : parley::struct_codec<M2, &M2::n> {};

int main() {
    parley::mp_memory_hub hub{3};
    parley::mp_endpoint<G, role_b, parley::mp_channel,
                        parley::default_max_frame, parley::lrec<L, parley::lseq<parley::lsend<role_a, M>, parley::lvar<L>, parley::lend>>>
        ep{hub.channel(1)};
    (void)ep;
    return 0;
}
