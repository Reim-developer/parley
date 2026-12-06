// Must not compile: memcpy_codec on a non-trivially-copyable type.
#include <parley/parley.hxx>
#include <string>
struct string_codec : parley::memcpy_codec<std::string> {};
int main() {
    auto bytes = string_codec::encode(std::string{"x"});
    (void)bytes;
    return 0;
}
