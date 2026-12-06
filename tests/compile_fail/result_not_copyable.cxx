// Must not compile: copying a result of a move-only value.
#include <parley/parley.hxx>
#include <memory>
int main() {
    parley::result<std::unique_ptr<int>> r{std::make_unique<int>(1)};
    auto copy = r;
    (void)copy;
    return 0;
}
