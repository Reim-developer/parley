// Writes the fuzz_handshake seed corpus into the
// directory named by argv[1]. Seeds are generated
// rather than committed as binary files so the corpus
// always matches the current fingerprints.

#include <parley/parley.hxx>

#include <cstdint>
#include <cstdio>
#include <string>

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

bool emit(const std::string& path, parley::detail::hello h,
          std::size_t truncate, bool bad_magic, bool with_tail) {
    auto arr = parley::detail::encode_hello(h);
    if (bad_magic) arr[0] = 'X';
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fputc(0, f);  // chunking selector byte
    std::fwrite(arr.data(), 1, truncate, f);
    if (with_tail) {
        const std::uint8_t ack_frame[] = {8, 0, 0, 0, 4, 0, 0, 0,
                                          7, 0, 0, 0};
        std::fwrite(ack_frame, 1, sizeof ack_frame, f);
    }
    std::fclose(f);
    return true;
}

}  // namespace

template <>
struct parley::payload_tag<FuzzMsg>
    : parley::field_tags<std::uint32_t, std::string> {};

template <>
struct parley::payload_tag<FuzzMsgV2>
    : parley::field_tags<std::uint32_t, std::string, std::uint16_t> {};

template <>
struct parley::payload_tag<Ack> : parley::field_tags<std::uint32_t> {};

template <>
struct parley::payload_subtype<FuzzMsgV2, FuzzMsg> : std::true_type {};

template <>
struct parley::predecessor<proto_v2> {
    using type = proto_v1;
};

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    const std::string dir = argv[1];

    parley::detail::hello dual2;
    dual2.version = 1;
    dual2.fingerprint =
        parley::protocol_fingerprint_v<parley::dual_t<proto_v2>>;

    parley::detail::hello dual1;
    dual1.version = 1;
    dual1.fingerprint =
        parley::protocol_fingerprint_v<parley::dual_t<proto_v1>>;

    parley::detail::hello v2peer;
    v2peer.version = 1;
    v2peer.fingerprint = dual2.fingerprint;
    v2peer.compat = dual1.fingerprint;

    const parley::detail::hello zero{};

    bool ok = true;
    ok &= emit(dir + "/seed_dual_v2", dual2, 22, false, true);
    ok &= emit(dir + "/seed_dual_v1", dual1, 22, false, true);
    ok &= emit(dir + "/seed_v2_compat", v2peer, 22, false, true);
    ok &= emit(dir + "/seed_bad_magic", dual2, 22, true, false);
    ok &= emit(dir + "/seed_truncated", dual2, 10, false, false);
    ok &= emit(dir + "/seed_zero", zero, 22, false, false);
    return ok ? 0 : 1;
}
