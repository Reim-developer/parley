// Ping-pong: the smallest recursive protocol. One side
// sends Ping and receives Pong forever; the dual side does
// the opposite. Shows rec/var recursion and make_pair
// deriving the peer endpoint automatically.

#include <parley/parley.hxx>

#include <cstdio>
#include <cstdint>

namespace {

struct Loop {};
struct Ping { std::uint32_t n; };
struct Pong { std::uint32_t n; };

}  // namespace

template <>
struct parley::codec<Ping> : parley::struct_codec<Ping, &Ping::n> {};

template <>
struct parley::codec<Pong> : parley::struct_codec<Pong, &Pong::n> {};

namespace {

using ping_pong = parley::rec<
    Loop, parley::send<Ping, parley::recv<Pong, parley::var<Loop>>>>;

bool check(bool ok, const char* what) {
    if (!ok) std::printf("ping_pong: %s failed\n", what);
    return ok;
}

}  // namespace

int main() {
    auto [a, b] = parley::make_pair<ping_pong>();
    auto a_ep = std::move(a);
    auto b_ep = std::move(b);

    for (std::uint32_t i = 0; i < 3; ++i) {
        auto sent = std::move(a_ep).send(Ping{i});
        if (!check(sent.has_value(), "send Ping")) return 1;
        auto got = std::move(b_ep).recv();
        if (!check(got.has_value(), "recv Ping")) return 1;
        std::printf("b received Ping(%u)\n", got.value().first.n);
        auto replied = std::move(got).value().second.send(Pong{i * 10});
        if (!check(replied.has_value(), "send Pong")) return 1;
        auto back = std::move(sent).value().recv();
        if (!check(back.has_value(), "recv Pong")) return 1;
        std::printf("a received Pong(%u)\n", back.value().first.n);
        a_ep = std::move(back).value().second;
        b_ep = std::move(replied).value();
    }
    std::printf("ping_pong ok\n");
    return 0;
}
