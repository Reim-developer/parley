// Must not compile: a refinement must notify exactly
// the roles the supertype notifies.
#include <parley/parley.hxx>

namespace {
struct Server {};
struct Logger {};
struct Query {};
}  // namespace

int main() {
    parley::assert_lsubtype<
        parley::lselect<parley::roles<Server>, parley::lbranch<Query>>,
        parley::lselect<parley::roles<Server, Logger>,
                        parley::lbranch<Query>>>();
    return 0;
}
