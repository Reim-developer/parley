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

struct Ack2 {
    std::uint32_t m;
};

using proto_v1 = parley::seq<parley::send<FuzzMsg>, parley::recv<Ack>>;
using proto_v2 = parley::seq<parley::send<FuzzMsgV2>, parley::recv<Ack>>;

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

// Multiparty seed: hellos for the two peers of a
// three-role session (Client exchanging with Server
// then Logger), optionally truncated, followed by one
// session frame.
bool emit_mp(const std::string& path,
             const parley::detail::mp_hello& first,
             const parley::detail::mp_hello& second,
             std::size_t truncate_total) {
    auto a = parley::detail::encode_mp_hello(first);
    auto b = parley::detail::encode_mp_hello(second);
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fputc(0, f);  // chunking selector byte
    std::size_t written = 0;
    const std::size_t first_take =
        truncate_total < a.size() ? truncate_total : a.size();
    std::fwrite(a.data(), 1, first_take, f);
    written += first_take;
    if (written < truncate_total) {
        const std::size_t second_take = truncate_total - written < b.size()
                                            ? truncate_total - written
                                            : b.size();
        std::fwrite(b.data(), 1, second_take, f);
        written += second_take;
    }
    if (truncate_total >= a.size() + b.size()) {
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
struct parley::label_id<FQuery> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<FQuit> : std::integral_constant<std::uint64_t, 2> {};

template <>
struct parley::payload_subtype<FuzzMsgV2, FuzzMsg> : std::true_type {};

template <>
struct parley::predecessor<proto_v2> {
    using type = proto_v1;
};

template <>
struct parley::payload_tag<Ack2> : parley::field_tags<std::uint32_t> {};

template <>
struct parley::payload_subtype<Ack2, Ack> : std::true_type {};

template <>
struct parley::payload_subtype<Ack, Ack2> : std::true_type {};

template <>
struct parley::global_predecessor<mp_v2> {
    using type = mp_v1;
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

    parley::detail::mp_hello server_v2;
    server_v2.version = 1;
    server_v2.global_fp = parley::global_fingerprint_v<mp_v2>;
    server_v2.compat_fp = parley::global_fingerprint_v<mp_v1>;
    server_v2.role_index = 1;
    server_v2.local_fp =
        parley::local_fingerprint_v<parley::project_t<mp_v2, FServer>, f_roles>;

    parley::detail::mp_hello logger_v2;
    logger_v2.version = 1;
    logger_v2.global_fp = parley::global_fingerprint_v<mp_v2>;
    logger_v2.compat_fp = parley::global_fingerprint_v<mp_v1>;
    logger_v2.role_index = 2;
    logger_v2.local_fp =
        parley::local_fingerprint_v<parley::project_t<mp_v2, FLogger>, f_roles>;

    parley::detail::mp_hello server_v1;
    server_v1.version = 1;
    server_v1.global_fp = parley::global_fingerprint_v<mp_v1>;
    server_v1.role_index = 1;
    server_v1.local_fp =
        parley::local_fingerprint_v<parley::project_t<mp_v1, FServer>, f_roles>;

    parley::detail::mp_hello logger_v1;
    logger_v1.version = 1;
    logger_v1.global_fp = parley::global_fingerprint_v<mp_v1>;
    logger_v1.role_index = 2;
    logger_v1.local_fp =
        parley::local_fingerprint_v<parley::project_t<mp_v1, FLogger>, f_roles>;

    parley::detail::mp_hello wrong_role = server_v2;
    wrong_role.role_index = 2;

    ok &= emit_mp(dir + "/seed_mp_v2", server_v2, logger_v2, 64);
    ok &= emit_mp(dir + "/seed_mp_v1", server_v1, logger_v1, 64);
    ok &= emit_mp(dir + "/seed_mp_skew", server_v1, logger_v2, 64);
    ok &= emit_mp(dir + "/seed_mp_wrong_role", wrong_role, logger_v2, 64);
    ok &= emit_mp(dir + "/seed_mp_truncated", server_v2, logger_v2, 40);
    return ok ? 0 : 1;
}
