// Key-value service protocol definitions.
//
// Two binary sessions per client:
//   request session: version handshake, application auth,
//     then a main loop of get/put/delete/watch/unwatch, a
//     pipelined phase, and quit (v2 adds batch).
//   notification session: version handshake, session-id
//     auth, then a server-driven loop of notifications,
//     each acknowledged by the client.
//
// Protocol v2 appends the Batch branch at the end of the
// main select (append-only evolution, docs/stability.md).

#pragma once

#include <parley/parley.hxx>

#include <cstdint>
#include <string>
#include <vector>

namespace kv {

// Branch labels.
struct AuthOk {};
struct AuthDenied {};
struct Get {};
struct Put {};
struct Delete {};
struct Watch {};
struct Unwatch {};
struct Pipeline {};
struct Quit {};
struct Batch {};  // v2 only, appended last
struct PipeGet {};
struct PipePut {};
struct PipeDelete {};
struct Flush {};
struct MoreReply {};
struct EndReplies {};
struct NotifyOk {};
struct NotifyDenied {};
struct Notify {};
struct Bye {};

// Recursion labels.
struct MainLoop {};
struct PipeLoop {};
struct ReplyLoop {};
struct NotifyLoop {};

// Application-level status carried in Reply. Distinct from
// parley::error: an application error keeps the session
// alive, a parley error ends it.
enum class AppStatus : std::uint8_t {
    Ok = 0,
    NotFound = 1,
    TooLarge = 2,
    BadRequest = 3,
};

enum class NotifyKind : std::uint8_t {
    Put = 0,
    Deleted = 1,
};

struct AuthRequest {
    std::string user;
    std::string token;
};
struct WelcomeMsg {
    std::uint32_t session_id = 0;
};
struct DeniedMsg {
    std::string reason;
};
struct GetReq {
    std::uint32_t id = 0;
    std::string key;
};
struct PutReq {
    std::uint32_t id = 0;
    std::string key;
    std::string value;
};
struct DelReq {
    std::uint32_t id = 0;
    std::string key;
};
struct WatchReq {
    std::uint32_t id = 0;
    std::string key;
};
struct UnwatchReq {
    std::uint32_t id = 0;
    std::string key;
};
struct Reply {
    std::uint32_t id = 0;
    AppStatus status = AppStatus::Ok;
    std::string value;
};
struct ByeMsg {
    std::uint32_t served = 0;
};

// Batch operation descriptor, also reused by the client to
// describe pipelined operations. op: 0=get, 1=put, 2=delete.
struct BatchOp {
    std::uint8_t op = 0;
    std::string key;
    std::string value;
};
struct BatchReq {
    std::uint32_t id = 0;
    std::vector<BatchOp> ops;
};
struct BatchReply {
    std::uint32_t id = 0;
    std::vector<Reply> replies;
};

struct NotifyAuth {
    std::uint32_t session_id = 0;
};
struct NotifyWelcome {
    std::uint32_t session_id = 0;
};
struct Notification {
    std::string key;
    NotifyKind kind = NotifyKind::Put;
    std::string value;
    std::uint64_t version = 0;
};
struct Ack {
    std::uint32_t seq = 0;
};

// Application limits (enforced as Reply statuses, not as
// parley frame errors).
inline constexpr std::size_t max_key_bytes = 256;
inline constexpr std::size_t max_value_bytes = 1024;

}  // namespace kv

// Codecs.
template <>
struct parley::codec<kv::AuthRequest>
    : parley::struct_codec<kv::AuthRequest, &kv::AuthRequest::user,
                           &kv::AuthRequest::token> {};
template <>
struct parley::codec<kv::WelcomeMsg>
    : parley::struct_codec<kv::WelcomeMsg, &kv::WelcomeMsg::session_id> {};
template <>
struct parley::codec<kv::DeniedMsg>
    : parley::struct_codec<kv::DeniedMsg, &kv::DeniedMsg::reason> {};
template <>
struct parley::codec<kv::GetReq>
    : parley::struct_codec<kv::GetReq, &kv::GetReq::id, &kv::GetReq::key> {};
template <>
struct parley::codec<kv::PutReq>
    : parley::struct_codec<kv::PutReq, &kv::PutReq::id, &kv::PutReq::key,
                           &kv::PutReq::value> {};
template <>
struct parley::codec<kv::DelReq>
    : parley::struct_codec<kv::DelReq, &kv::DelReq::id, &kv::DelReq::key> {};
template <>
struct parley::codec<kv::WatchReq>
    : parley::struct_codec<kv::WatchReq, &kv::WatchReq::id,
                           &kv::WatchReq::key> {};
template <>
struct parley::codec<kv::UnwatchReq>
    : parley::struct_codec<kv::UnwatchReq, &kv::UnwatchReq::id,
                           &kv::UnwatchReq::key> {};
template <>
struct parley::codec<kv::Reply>
    : parley::struct_codec<kv::Reply, &kv::Reply::id, &kv::Reply::status,
                           &kv::Reply::value> {};
template <>
struct parley::codec<kv::ByeMsg>
    : parley::struct_codec<kv::ByeMsg, &kv::ByeMsg::served> {};
template <>
struct parley::codec<kv::BatchOp>
    : parley::struct_codec<kv::BatchOp, &kv::BatchOp::op, &kv::BatchOp::key,
                           &kv::BatchOp::value> {};
template <>
struct parley::codec<kv::BatchReq>
    : parley::struct_codec<kv::BatchReq, &kv::BatchReq::id,
                           &kv::BatchReq::ops> {};
template <>
struct parley::codec<kv::BatchReply>
    : parley::struct_codec<kv::BatchReply, &kv::BatchReply::id,
                           &kv::BatchReply::replies> {};
template <>
struct parley::codec<kv::NotifyAuth>
    : parley::struct_codec<kv::NotifyAuth, &kv::NotifyAuth::session_id> {};
template <>
struct parley::codec<kv::NotifyWelcome>
    : parley::struct_codec<kv::NotifyWelcome,
                           &kv::NotifyWelcome::session_id> {};
template <>
struct parley::codec<kv::Notification>
    : parley::struct_codec<kv::Notification, &kv::Notification::key,
                           &kv::Notification::kind,
                           &kv::Notification::value,
                           &kv::Notification::version> {};
template <>
struct parley::codec<kv::Ack>
    : parley::struct_codec<kv::Ack, &kv::Ack::seq> {};

// Payload tags derive from the struct_codec field
// lists above; no payload_tag specializations are
// required.

// Label ids (default is 0 for every label; distinct ids
// keep label identity in the fingerprint).
template <>
struct parley::label_id<kv::AuthOk>
    : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<kv::AuthDenied>
    : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<kv::Get>
    : std::integral_constant<std::uint64_t, 3> {};
template <>
struct parley::label_id<kv::Put>
    : std::integral_constant<std::uint64_t, 4> {};
template <>
struct parley::label_id<kv::Delete>
    : std::integral_constant<std::uint64_t, 5> {};
template <>
struct parley::label_id<kv::Watch>
    : std::integral_constant<std::uint64_t, 6> {};
template <>
struct parley::label_id<kv::Unwatch>
    : std::integral_constant<std::uint64_t, 7> {};
template <>
struct parley::label_id<kv::Pipeline>
    : std::integral_constant<std::uint64_t, 8> {};
template <>
struct parley::label_id<kv::Quit>
    : std::integral_constant<std::uint64_t, 9> {};
template <>
struct parley::label_id<kv::Batch>
    : std::integral_constant<std::uint64_t, 10> {};
template <>
struct parley::label_id<kv::PipeGet>
    : std::integral_constant<std::uint64_t, 11> {};
template <>
struct parley::label_id<kv::PipePut>
    : std::integral_constant<std::uint64_t, 12> {};
template <>
struct parley::label_id<kv::PipeDelete>
    : std::integral_constant<std::uint64_t, 13> {};
template <>
struct parley::label_id<kv::Flush>
    : std::integral_constant<std::uint64_t, 14> {};
template <>
struct parley::label_id<kv::MoreReply>
    : std::integral_constant<std::uint64_t, 15> {};
template <>
struct parley::label_id<kv::EndReplies>
    : std::integral_constant<std::uint64_t, 16> {};
template <>
struct parley::label_id<kv::NotifyOk>
    : std::integral_constant<std::uint64_t, 17> {};
template <>
struct parley::label_id<kv::NotifyDenied>
    : std::integral_constant<std::uint64_t, 18> {};
template <>
struct parley::label_id<kv::Notify>
    : std::integral_constant<std::uint64_t, 19> {};
template <>
struct parley::label_id<kv::Bye>
    : std::integral_constant<std::uint64_t, 20> {};

namespace kv {

// Reply phase of a pipeline (client view): the server
// selects MoreReply per buffered reply, then EndReplies
// returns the session to the main loop.
using reply_loop = parley::rec<
    ReplyLoop,
    parley::offer<
        parley::branch<MoreReply, parley::seq<parley::recv<Reply>,
                                              parley::var<ReplyLoop>>>,
        parley::branch<EndReplies, parley::var<MainLoop>>>>;

// Send phase of a pipeline (client view): requests are
// sent back-to-back; Flush ends the phase. The protocol
// makes reading a reply during the send phase
// inexpressible, which is what makes the pipeline a
// pipeline.
using pipe_loop = parley::rec<
    PipeLoop,
    parley::select<
        parley::branch<PipeGet, parley::seq<parley::send<GetReq>,
                                            parley::var<PipeLoop>>>,
        parley::branch<PipePut, parley::seq<parley::send<PutReq>,
                                            parley::var<PipeLoop>>>,
        parley::branch<PipeDelete, parley::seq<parley::send<DelReq>,
                                               parley::var<PipeLoop>>>,
        parley::branch<Flush, reply_loop>>>;

// Main request loop (client view). Extra branches are
// appended after Quit; v2 appends Batch there.
template <class... Extra>
using main_loop = parley::rec<
    MainLoop,
    parley::select<
        parley::branch<Get, parley::seq<parley::send<GetReq>,
                                        parley::recv<Reply>,
                                        parley::var<MainLoop>>>,
        parley::branch<Put, parley::seq<parley::send<PutReq>,
                                        parley::recv<Reply>,
                                        parley::var<MainLoop>>>,
        parley::branch<Delete, parley::seq<parley::send<DelReq>,
                                           parley::recv<Reply>,
                                           parley::var<MainLoop>>>,
        parley::branch<Watch, parley::seq<parley::send<WatchReq>,
                                          parley::recv<Reply>,
                                          parley::var<MainLoop>>>,
        parley::branch<Unwatch, parley::seq<parley::send<UnwatchReq>,
                                            parley::recv<Reply>,
                                            parley::var<MainLoop>>>,
        parley::branch<Pipeline, pipe_loop>,
        parley::branch<Quit, parley::seq<parley::recv<ByeMsg>,
                                         parley::end>>,
        Extra...>>;

using main_loop_v1 = main_loop<>;
using main_loop_v2 = main_loop<parley::branch<
    Batch, parley::seq<parley::send<BatchReq>,
                       parley::recv<BatchReply>,
                       parley::var<MainLoop>>>>;

// Request session (client view): application auth, then
// the main loop. Denied ends the session.
template <class MainLoopT>
using client_proto = parley::seq<
    parley::send<AuthRequest>,
    parley::offer<
        parley::branch<AuthOk, parley::seq<parley::recv<WelcomeMsg>,
                                           MainLoopT>>,
        parley::branch<AuthDenied, parley::seq<parley::recv<DeniedMsg>,
                                               parley::end>>>>;

using client_v1 = client_proto<main_loop_v1>;
using client_v2 = client_proto<main_loop_v2>;
using server_v1 = parley::dual_t<client_v1>;
using server_v2 = parley::dual_t<client_v2>;

// Server views of the main loop (dual of the client
// views above), for generation checks on server
// endpoints.
using server_main_loop_v1 = parley::dual_t<main_loop_v1>;
using server_main_loop_v2 = parley::dual_t<main_loop_v2>;

// Notification session (client view): session-id auth,
// then a server-driven loop. Each notification is
// acknowledged before the next may arrive; Bye ends the
// session (graceful shutdown).
using notify_loop_proto = parley::rec<
    NotifyLoop,
    parley::offer<
        parley::branch<Notify, parley::seq<parley::recv<Notification>,
                                           parley::send<Ack>,
                                           parley::var<NotifyLoop>>>,
        parley::branch<Bye, parley::end>>>;

using notify_client_proto = parley::seq<
    parley::send<NotifyAuth>,
    parley::offer<
        parley::branch<NotifyOk, parley::seq<parley::recv<NotifyWelcome>,
                                             notify_loop_proto>>,
        parley::branch<NotifyDenied, parley::seq<parley::recv<DeniedMsg>,
                                                 parley::end>>>>;

using notify_server_proto = parley::dual_t<notify_client_proto>;

}  // namespace kv

// Generation declarations for the version handshake.
template <>
struct parley::predecessor<kv::client_v2> {
    using type = kv::client_v1;
};
template <>
struct parley::predecessor<kv::server_v2> {
    using type = kv::server_v1;
};
template <>
struct parley::protocol_version<kv::client_v2>
    : std::integral_constant<std::uint16_t, 2> {};
template <>
struct parley::protocol_version<kv::server_v2>
    : std::integral_constant<std::uint16_t, 2> {};
