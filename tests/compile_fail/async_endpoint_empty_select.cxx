// Must not compile: invalid endpoint construction.
#include <parley/async.hxx>
struct A {};
struct X {};
struct L {};
struct bad_transport {};
int main() {
    parley::async_endpoint<parley::select<>, parley::async_memory_transport> ep;
    (void)ep;
    return 0;
}
