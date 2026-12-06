// Must not compile: recursion variables do not
// correspond.
#include <parley/parley.hxx>

namespace {
struct LoopA {};
struct LoopB {};
}  // namespace

int main() {
    parley::assert_lsubtype<parley::lvar<LoopA>, parley::lvar<LoopB>>();
    return 0;
}
