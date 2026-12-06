// Must not compile: select widening is not a local
// subtype refinement.
#include <parley/parley.hxx>

namespace {
struct Server {};
struct Query {};
struct Quit {};
}  // namespace

int main() {
    parley::assert_lsubtype<
        parley::lselect<parley::roles<Server>, parley::lbranch<Query>,
                        parley::lbranch<Quit>>,
        parley::lselect<parley::roles<Server>, parley::lbranch<Query>>>();
    return 0;
}
