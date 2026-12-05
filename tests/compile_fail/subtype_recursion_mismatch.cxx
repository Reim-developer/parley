// Must not compile: the subtype loops where the
// supertype ends (recursion mismatch at the unfolded
// subterms).
#include <parley/parley.hxx>
#include <cstdint>
struct Loop {};
struct Ping {};
int main() {
    using looping = parley::rec<
        Loop, parley::select<parley::branch<
                  Ping, parley::send<std::uint32_t, parley::var<Loop>>>>>;
    using ending = parley::select<parley::branch<Ping, parley::end>>;
    parley::assert_subtype<looping, ending>();
    return 0;
}
