// Must not compile: select with a label that is not a branch.
#include <parley/parley.hxx>
struct Yes {};
struct No {};
struct Maybe {};
int main() {
    auto [a, b] = parley::make_pair<parley::select<
        parley::branch<Yes, parley::end>, parley::branch<No, parley::end>>>();
    auto r = std::move(a).select<Maybe>();
    (void)r; (void)b;
    return 0;
}
