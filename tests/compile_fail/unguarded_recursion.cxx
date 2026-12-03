// Must not compile: rec<Loop, var<Loop>> loops without ever
// communicating.
#include <parley/parley.hxx>
struct Loop {};
int main() {
    auto [a, b] = parley::make_pair<parley::rec<Loop, parley::var<Loop>>>();
    (void)a; (void)b;
    return 0;
}
