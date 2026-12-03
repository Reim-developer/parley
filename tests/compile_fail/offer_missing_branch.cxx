// Must not compile: the match visitor handles only one of
// the two offer branches.
#include <parley/parley.hxx>
struct Yes {};
struct No {};
int main() {
    auto [a, b] = parley::make_pair<parley::offer<
        parley::branch<Yes, parley::end>, parley::branch<No, parley::end>>>();
    auto r = std::move(a).match(
        [](parley::offered<Yes, parley::endpoint<parley::end,
                                                 parley::memory_transport>>&&) {
            return 1;
        });
    (void)r; (void)b;
    return 0;
}
