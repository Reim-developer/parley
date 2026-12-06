// Must not compile: subtype check over a chain deeper than
// the depth budget.
#include <parley/parley.hxx>
template <int N>
struct chain;
template <>
struct chain<0> { using type = parley::end; };
template <int N>
struct chain {
    using type = parley::send<int, typename chain<N - 1>::type>;
};
int main() {
    parley::assert_subtype<typename chain<200>::type,
                           typename chain<200>::type>();
    return 0;
}
