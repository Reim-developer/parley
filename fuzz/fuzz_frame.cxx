// Fuzz target: feeds arbitrary bytes through the binary
// recv and offer paths and the multiparty offer path via
// scripted transports. Hostile input must produce error
// values, never a crash or undefined behavior.
//
// Build with -DPARLEY_FUZZING=ON under clang with
// -fsanitize=fuzzer,address,undefined (the CMake option
// adds the flags). Run: ./fuzz_frame -max_total_time=60

#include <parley/parley.hxx>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

namespace {

// Message exercising composite codecs: struct fields,
// string, vector, optional, tuple, enum.
enum class Kind : std::uint8_t { a = 1, b = 2 };

struct FuzzMsg {
    std::uint32_t n;
    std::string text;
    std::vector<std::uint16_t> items;
    std::optional<std::uint32_t> maybe;
    std::tuple<std::uint8_t, bool> pair_bits;
    Kind kind;
};

struct X {};
struct Y {};
struct Loop {};

using recv_proto = parley::seq<parley::recv<FuzzMsg>, parley::recv<FuzzMsg>>;

using offer_proto = parley::rec<
    Loop, parley::offer<parley::branch<X, parley::seq<parley::recv<FuzzMsg>,
                                                      parley::var<Loop>>>,
                        parley::branch<Y, parley::end>>>;

struct scripted {
    const std::uint8_t* data;
    std::size_t size;
    std::size_t pos = 0;

    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }

    parley::recv_outcome recv_bytes(std::uint8_t* out, std::size_t n) {
        if (pos >= size) return {parley::recv_status::closed, 0};
        std::size_t take = std::min(n, size - pos);
        std::memcpy(out, data + pos, take);
        pos += take;
        return {parley::recv_status::bytes, take};
    }
};

struct scripted_mp {
    const std::uint8_t* data;
    std::size_t size;
    std::size_t pos = 0;

    bool send_to(std::size_t, const std::uint8_t*, std::size_t) {
        return true;
    }

    parley::recv_outcome recv_from(std::size_t, std::uint8_t* out,
                                   std::size_t n) {
        if (pos >= size) return {parley::recv_status::closed, 0};
        std::size_t take = std::min(n, size - pos);
        std::memcpy(out, data + pos, take);
        pos += take;
        return {parley::recv_status::bytes, take};
    }
};

struct A {};
struct B {};
struct C {};

using mp_proto = parley::global<
    parley::roles<A, B, C>,
    parley::gseq<parley::gmsg<A, B, FuzzMsg>,
                 parley::gchoice<
                     A, parley::gbranch<X, parley::gmsg<A, B, FuzzMsg>>,
                     parley::gbranch<Y, parley::gmsg<B, A, FuzzMsg>>>>>;

}  // namespace

template <>
struct parley::codec<FuzzMsg>
    : parley::struct_codec<FuzzMsg, &FuzzMsg::n, &FuzzMsg::text,
                           &FuzzMsg::items, &FuzzMsg::maybe,
                           &FuzzMsg::pair_bits, &FuzzMsg::kind> {};

namespace {

void run_recv(const std::uint8_t* data, std::size_t size) {
    parley::endpoint<recv_proto, scripted> ep(scripted{data, size});
    auto r1 = std::move(ep).recv();
    if (!r1) return;
    auto r2 = std::move(r1).value().next.recv();
    (void)r2;
}

void run_offer(const std::uint8_t* data, std::size_t size) {
    parley::endpoint<offer_proto, scripted> ep(scripted{data, size});
    auto looped = parley::loop(
        std::move(ep), [](auto&& at_offer) -> parley::result<
                            parley::loop_outcome<
                                std::decay_t<decltype(at_offer)>, int>> {
            using ep_t = std::decay_t<decltype(at_offer)>;
            return std::move(at_offer).match(
                parley::handler<X>([](auto&& ep)
                                       -> parley::result<
                                           parley::loop_outcome<ep_t,
                                                                int>> {
                    auto msg = std::move(ep).recv();
                    if (!msg) return msg.error_info();
                    return parley::again<ep_t>(
                        std::move(msg).value().next);
                }),
                parley::handler<Y>([](auto&&)
                                       -> parley::result<
                                           parley::loop_outcome<ep_t,
                                                                int>> {
                    return parley::done(0);
                }));
        });
    (void)looped;
}

void run_mp(const std::uint8_t* data, std::size_t size) {
    parley::mp_endpoint<mp_proto, B, scripted_mp> ep(
        scripted_mp{data, size});
    auto first = std::move(ep).recv_from<A>();
    if (!first) return;
    auto offered = std::move(first).value().next.offer();
    if (!offered) return;
    std::visit(
        [](auto&& alt) {
            using alt_t = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename alt_t::label, X>) {
                auto msg = std::move(alt.endpoint).template recv_from<A>();
                (void)msg;
            } else {
                auto sent = std::move(alt.endpoint)
                                .template send_to<A>(FuzzMsg{});
                (void)sent;
            }
        },
        std::move(offered).value());
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
    run_recv(data, size);
    run_offer(data, size);
    run_mp(data, size);
    return 0;
}
