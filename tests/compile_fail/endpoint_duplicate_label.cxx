// Must not compile: invalid endpoint construction.
#include <parley/parley.hxx>
struct A {};
struct X {};
struct L {};
struct bad_transport {};
int main() {
    parley::endpoint<parley::select<parley::branch<X, parley::end>, parley::branch<X, parley::end>>, parley::memory_transport> ep;
    (void)ep;
    return 0;
}
