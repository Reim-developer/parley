// Ping-pong: the smallest recursive protocol. One side
// sends Ping and receives Pong forever; the dual side does
// the opposite. Shows rec/var recursion, make_pair deriving
// the peer endpoint automatically, and flow chains carrying
// each round without per-step error checks.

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

}  // namespace

int main() {
    auto [a, b] = parley::make_pair<ping_pong>();
    auto a_ep = std::move(a);
    auto b_ep = std::move(b);

    for (std::uint32_t i = 0; i < 3; ++i) {
        auto sent = parley::flow(std::move(a_ep)).send(Ping{i}).done();
        if (!sent) return 1;
        auto got = parley::flow(std::move(b_ep)).recv();
        if (!got) return 1;
        auto received = std::move(got).value();
        std::printf("b received Ping(%u)\n", received.msg.n);
        auto replied =
            parley::flow(std::move(received.next)).send(Pong{i * 10}).done();
        if (!replied) return 1;
        auto back = parley::flow(std::move(sent).value()).recv();
        if (!back) return 1;
        auto pong = std::move(back).value();
        std::printf("a received Pong(%u)\n", pong.msg.n);
        a_ep = std::move(pong.next);
        b_ep = std::move(replied).value();
    }
    std::printf("ping_pong ok\n");
    return 0;
}
