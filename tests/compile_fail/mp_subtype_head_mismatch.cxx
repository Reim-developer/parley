// Must not compile: send does not refine recv.
#include <parley/parley.hxx>

namespace {
struct Server {};
}  // namespace

int main() {
    parley::assert_lsubtype<parley::lsend<Server, bool>,
                            parley::lrecv<Server, bool>>();
    return 0;
}
