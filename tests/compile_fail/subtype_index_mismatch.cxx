// Must not compile: the protocols are subtypes but the
// shared Quit label carries different positional indices,
// so mid-protocol coercion is not wire-compatible.
#include <parley/parley.hxx>
struct Query {};
struct Quit {};
int main() {
    using quit_only = parley::select<parley::branch<Quit, parley::end>>;
    using both = parley::select<parley::branch<Query, parley::end>,
                                parley::branch<Quit, parley::end>>;
    parley::assert_wire_compatible<quit_only, both>();
    return 0;
}
