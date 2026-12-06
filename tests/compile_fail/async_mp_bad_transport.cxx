// Must not compile: transport lacks the async multiparty interface.
#include <parley/async.hxx>
struct role_a {};
struct role_b {};
using G = parley::global<parley::roles<role_a, role_b>, parley::gend>;
struct bad_transport {};
int main() {
    parley::async_mp_endpoint<G, role_b, bad_transport> ep{bad_transport{}};
    (void)ep;
    return 0;
}
