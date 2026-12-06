// Must not compile: offer narrowing is not a local
// subtype refinement.
#include <parley/parley.hxx>

namespace {
struct Client {};
struct Query {};
struct Quit {};
}  // namespace

int main() {
    parley::assert_lsubtype<
        parley::loffer<Client, parley::lbranch<Query>>,
        parley::loffer<Client, parley::lbranch<Query>,
                       parley::lbranch<Quit>>>();
    return 0;
}
