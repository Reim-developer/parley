// Fuzz target: feeds arbitrary bytes through the
// handshake hello parser and the post-handshake first
// frame, via scripted transports. Hostile hellos must
// produce error values, never a crash or undefined
// behavior. The protocol has a predecessor so the
// compat-fingerprint acceptance path is exercised.
// The multiparty hello parser (32-byte hello, role
// index and local fingerprint checks) is fuzzed the
// same way, through a scripted multiparty channel.
//
// Build with -DPARLEY_FUZZING=ON under clang with
// -fsanitize=fuzzer,address,undefined (the CMake option
// adds the flags). Run: ./fuzz_handshake -max_total_time=60

#include <parley/parley.hxx>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct FuzzMsg {
    std::uint32_t n;
    std::string text;
};

struct FuzzMsgV2 {
    std::uint32_t n;
    std::string text;
    std::uint16_t extra;
};

struct Ack {
    std::uint32_t n;
};

using proto_v1 = parley::seq<parley::send<FuzzMsg>, parley::recv<Ack>>;
using proto_v2 = parley::seq<parley::send<FuzzMsgV2>, parley::recv<Ack>>;

// Multiparty fuzz protocols: three roles, generation 2
// refines the request payload (wire-compatible).
struct FClient {};
struct FServer {};
struct FLogger {};
struct FLoop {};
struct FQuery {};
struct FQuit {};

using f_roles = parley::roles<FClient, FServer, FLogger>;

using mp_v1 = parley::global<
    f_roles,
    parley::gseq<
        parley::gmsg<FClient, FServer, Ack>,
        parley::grec<
            FLoop,
            parley::gchoice<
                FClient,
                parley::gbranch<
                    FQuery,
                    parley::gseq<parley::gmsg<FClient, FServer, Ack>,
                                  parley::gmsg<FServer, FLogger, Ack>,
                                  parley::gvar<FLoop>>>,
                parley::gbranch<
                    FQuit,
                    parley::gseq<parley::gmsg<FClient, FServer, Ack>,
                                  parley::gmsg<FServer, FLogger, Ack>>>>>>>;

struct Ack2 {
    std::uint32_t m;
};

using mp_v2 = parley::global<
    f_roles,
    parley::gseq<
        parley::gmsg<FClient, FServer, Ack>,
        parley::grec<
            FLoop,
            parley::gchoice<
                FClient,
                parley::gbranch<
                    FQuery,
                    parley::gseq<parley::gmsg<FClient, FServer, Ack2>,
                                  parley::gmsg<FServer, FLogger, Ack>,
                                  parley::gvar<FLoop>>>,
                parley::gbranch<
                    FQuit,
                    parley::gseq<parley::gmsg<FClient, FServer, Ack2>,
                                  parley::gmsg<FServer, FLogger, Ack>>>>>>>;

struct scripted {
    const std::uint8_t* data;
    std::size_t size;
    std::size_t pos = 0;
    std::size_t chunk = 0;

    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }

    parley::recv_outcome recv_bytes(std::uint8_t* out, std::size_t n) {
        if (pos >= size) return {parley::recv_status::closed, 0};
        std::size_t take = std::min(n, size - pos);
        if (chunk > 0 && take > chunk) take = chunk;
        std::memcpy(out, data + pos, take);
        pos += take;
        return {parley::recv_status::bytes, take};
    }
};

// Multiparty transport over one scripted stream: peer
// exchanges consume the stream in roles order.
struct scripted_mp_channel {
    scripted stream;

    bool send_to(std::size_t, const std::uint8_t*, std::size_t) {
        return true;
    }

    parley::recv_outcome recv_from(std::size_t, std::uint8_t* out,
                                   std::size_t n) {
        return stream.recv_bytes(out, n);
    }
};

}  // namespace

template <>
struct parley::codec<FuzzMsg>
    : parley::struct_codec<FuzzMsg, &FuzzMsg::n, &FuzzMsg::text> {};

template <>
struct parley::codec<FuzzMsgV2>
    : parley::struct_codec<FuzzMsgV2, &FuzzMsgV2::n, &FuzzMsgV2::text,
                           &FuzzMsgV2::extra> {};

template <>
struct parley::codec<Ack> : parley::struct_codec<Ack, &Ack::n> {};

template <>
struct parley::payload_tag<FuzzMsg>
    : parley::field_tags<std::uint32_t, std::string> {};

template <>
struct parley::payload_tag<FuzzMsgV2>
    : parley::field_tags<std::uint32_t, std::string, std::uint16_t> {};

template <>
struct parley::payload_tag<Ack> : parley::field_tags<std::uint32_t> {};

template <>
struct parley::label_id<FQuery> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<FQuit> : std::integral_constant<std::uint64_t, 2> {};

// proto_v2 payloads are subtypes of proto_v1 payloads
// (extra field appended), so v2 may declare v1 as its
// predecessor.
template <>
struct parley::payload_subtype<FuzzMsgV2, FuzzMsg> : std::true_type {};

template <>
struct parley::predecessor<proto_v2> {
    using type = proto_v1;
};

template <>
struct parley::codec<Ack2> : parley::struct_codec<Ack2, &Ack2::m> {};

template <>
struct parley::payload_tag<Ack2> : parley::field_tags<std::uint32_t> {};

// Ack2 has the same field framing as Ack, so the two
// are wire-equivalent in both directions.
template <>
struct parley::payload_subtype<Ack2, Ack> : std::true_type {};

template <>
struct parley::payload_subtype<Ack, Ack2> : std::true_type {};

template <>
struct parley::global_predecessor<mp_v2> {
    using type = mp_v1;
};

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
    // First byte selects the read chunking so split
    // hellos are covered; the rest is the peer stream.
    std::size_t chunk = 0;
    const std::uint8_t* stream = data;
    std::size_t stream_size = size;
    if (size > 0) {
        chunk = data[0] % 23;
        stream = data + 1;
        stream_size = size - 1;
    }

    // Current generation: accepts dual of v2, or dual
    // of v1 through the predecessor declaration.
    {
        scripted t{stream, stream_size, 0, chunk};
        auto r = parley::handshake<proto_v2>(t);
        if (r) {
            auto sent = std::move(r).value().send(FuzzMsgV2{1, "x", 2});
            if (sent) {
                auto got = std::move(sent).value().recv();
                (void)got;
            }
        }
    }

    // Older generation serving both: accepts v1 peers
    // exactly and v2 peers through their compat
    // fingerprint.
    {
        scripted t{stream, stream_size, 0, chunk};
        auto r = parley::handshake<proto_v1>(t);
        if (r) {
            auto sent = std::move(r).value().send(FuzzMsg{1, "x"});
            if (sent) {
                auto got = std::move(sent).value().recv();
                (void)got;
            }
        }
    }

    // handshake_as: declare v1 on the wire from the
    // v2 implementation, speaking v1.
    {
        scripted t{stream, stream_size, 0, chunk};
        auto r = parley::handshake_as<proto_v2, proto_v1>(t);
        if (r) {
            auto sent = std::move(r).value().send(FuzzMsg{1, "x"});
            (void)sent;
        }
    }
    // Multiparty handshake: 32-byte hellos from both
    // peers, then the first session frame.
    {
        scripted_mp_channel ch{scripted{stream, stream_size, 0, chunk}};
        auto r = parley::mp_handshake<mp_v2, FClient>(std::move(ch));
        if (r) {
            auto sent =
                std::move(r).value().send_to(FServer{}, Ack{1});
            (void)sent;
        }
    }

    // Multiparty negotiated handshake: generation
    // selection from hostile hellos, then one step of
    // the negotiated session.
    {
        scripted_mp_channel ch{scripted{stream, stream_size, 0, chunk}};
        auto r =
            parley::mp_negotiated_handshake<mp_v2, FServer>(std::move(ch));
        if (r) {
            auto got = std::move(r).value().dispatch([](auto&& ep) {
                auto first = std::move(ep).recv_from(FClient{});
                if (!first) return parley::result<int>(first.error_info());
                return parley::result<int>(
                    static_cast<int>(first.value().msg.n));
            });
            (void)got;
        }
    }
    return 0;
}
