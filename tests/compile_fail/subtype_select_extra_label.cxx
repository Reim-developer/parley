// Must not compile: the subtype's select carries a label
// the supertype does not offer (select may only narrow).
#include <parley/parley.hxx>
struct Query {};
struct Extra {};
int main() {
    using wide = parley::select<parley::branch<Query, parley::end>,
                                parley::branch<Extra, parley::end>>;
    using narrow = parley::select<parley::branch<Query, parley::end>>;
    parley::assert_subtype<wide, narrow>();
    return 0;
}
