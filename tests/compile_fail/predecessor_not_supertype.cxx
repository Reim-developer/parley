// Must not compile: predecessor<P> must be a supertype
// of P; here the declared predecessor is missing an
// offer branch P requires.
#include <parley/parley.hxx>
struct Welcome {};
struct Denied {};
template <>
struct parley::label_id<Welcome> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Denied> : std::integral_constant<std::uint64_t, 2> {};
struct P {};
struct Q {};
using PProto = parley::offer<parley::branch<Welcome, parley::end>>;
using QProto = parley::offer<parley::branch<Welcome, parley::end>,
                             parley::branch<Denied, parley::end>>;
template <>
struct parley::predecessor<PProto> {
    using type = QProto;
};
int main() {
    auto t = parley::make_memory_pair();
    auto ep = parley::handshake<PProto>(std::move(t.first));
    return ep.has_value() ? 0 : 1;
}
