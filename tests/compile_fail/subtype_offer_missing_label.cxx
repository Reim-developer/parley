// Must not compile: the subtype's offer misses a branch
// the supertype requires (offer may only widen).
#include <parley/parley.hxx>
struct Welcome {};
struct Denied {};
int main() {
    using narrow = parley::offer<parley::branch<Welcome, parley::end>>;
    using wide = parley::offer<parley::branch<Welcome, parley::end>,
                               parley::branch<Denied, parley::end>>;
    parley::assert_subtype<narrow, wide>();
    return 0;
}
