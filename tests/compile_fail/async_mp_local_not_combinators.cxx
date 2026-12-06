// Must not compile: invalid async multiparty endpoint construction.
#include <parley/async.hxx>
struct role_a {};
struct role_b {};
using G = parley::global<parley::roles<role_a, role_b>, parley::gend>;
int main() {
    parley::async_mp_memory_hub hub{2};
    parley::async_mp_endpoint<G, role_b, parley::async_mp_channel,
                              parley::default_max_frame, int>
        ep{hub.channel(1)};
    (void)ep;
    return 0;
}
