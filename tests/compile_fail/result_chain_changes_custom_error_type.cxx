// Must not compile: combinator chain changes the custom error type.
#include <parley/parley.hxx>
enum class my_error { bad };
int main() {
    parley::result<int, my_error> r{1};
    auto chained = std::move(r).and_then([](int) {
        return parley::result<int>{2};
    });
    (void)chained;
    return 0;
}
