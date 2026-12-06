// Must not compile: a refinement must preserve who
// interacts with whom.
#include <parley/parley.hxx>

namespace {
struct Server {};
struct Logger {};
}  // namespace

int main() {
    parley::assert_lsubtype<parley::lsend<Server, bool>,
                            parley::lsend<Logger, bool>>();
    return 0;
}
