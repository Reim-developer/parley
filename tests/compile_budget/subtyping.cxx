// Representative TU: protocol subtyping checks,
// fingerprints, coercion, and handshake endpoints.
#include <parley/parley.hxx>

#include <cstdint>
#include <string>

struct ReqV1 {
    std::uint32_t id;
    std::string text;
};
struct ReqV2 {
    std::uint32_t id;
    std::string text;
    std::uint16_t flags;
};
struct Resp {
    std::uint32_t id;
};
struct Loop {};
struct Query {};
struct Quit {};

template <>
struct parley::codec<ReqV1>
    : parley::struct_codec<ReqV1, &ReqV1::id, &ReqV1::text> {};
template <>
struct parley::codec<ReqV2>
    : parley::struct_codec<ReqV2, &ReqV2::id, &ReqV2::text, &ReqV2::flags> {};
template <>
struct parley::codec<Resp> : parley::struct_codec<Resp, &Resp::id> {};

template <>
struct parley::payload_tag<ReqV1>
    : parley::field_tags<std::uint32_t, std::string> {};
template <>
struct parley::payload_tag<ReqV2>
    : parley::field_tags<std::uint32_t, std::string, std::uint16_t> {};
template <>
struct parley::payload_tag<Resp> : parley::field_tags<std::uint32_t> {};

template <>
struct parley::payload_subtype<ReqV2, ReqV1> : std::true_type {};

template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};

using proto_v1 = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::seq<parley::send<ReqV1>,
                                                parley::recv<Resp>,
                                                parley::var<Loop>>>,
              parley::branch<Quit, parley::end>>>;

using proto_v2 = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::seq<parley::send<ReqV2>,
                                                parley::recv<Resp>,
                                                parley::var<Loop>>>,
              parley::branch<Quit, parley::end>>>;

template <>
struct parley::predecessor<proto_v2> {
    using type = proto_v1;
};

static_assert(parley::is_subtype_v<proto_v2, proto_v1>);
static_assert(parley::wire_compatible_v<proto_v2, proto_v1>);
static_assert(parley::protocol_fingerprint_v<proto_v1> !=
              parley::protocol_fingerprint_v<proto_v2>);

int main() {
    auto transports = parley::make_memory_pair();
    auto ep = parley::endpoint<proto_v2, parley::memory_transport>(
        std::move(transports.first));
    auto coerced = std::move(ep).template coerce<proto_v1>();
    auto sel = std::move(coerced).select(Query{});
    if (!sel) return 1;
    auto sent = std::move(sel).value().send(ReqV1{1, "x"});
    return sent ? 0 : 2;
}
