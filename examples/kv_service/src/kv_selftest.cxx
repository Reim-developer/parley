// Self-test: starts the kv server on loopback (real TCP,
// ephemeral ports), runs scripted client scenarios, and
// asserts outcomes. Exits nonzero on any failure. A
// watchdog thread exits nonzero if the run hangs.

#include "kv/client.hxx"
#include "kv/server.hxx"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

struct checker {
    int failures = 0;
    int checks = 0;

    void expect(bool cond, const std::string& what) {
        ++checks;
        if (cond) {
            std::printf("  PASS %s\n", what.c_str());
        } else {
            ++failures;
            std::printf("  FAIL %s\n", what.c_str());
        }
    }
};

bool status_is(const std::optional<kv::Reply>& r, kv::AppStatus s) {
    return r.has_value() && r->status == s;
}

void scenario_bad_auth(checker& c, kv::kv_server& server) {
    std::printf("[S1] bad auth is an application denial\n");
    auto r = kv::connect_v1(server.req_port(), "mallory", "wrong");
    c.expect(!r.ok, "bad auth does not connect");
    c.expect(r.denied, "bad auth takes the Denied branch");
    c.expect(!r.reason.empty(), "denial carries a reason");
    c.expect(server.stats().auth_denied >= 1, "server counted the denial");
}

void scenario_v1_basics(checker& c, kv::kv_server& server) {
    std::printf("[S2] v1 client against v2 server: ops, app errors, "
                "pipeline\n");
    auto r = kv::connect_v1(server.req_port(), "alice", "s3cret");
    c.expect(r.ok && r.client != nullptr, "v1 auth ok");
    if (!r.client) return;
    auto& client = *r.client;
    c.expect(client.session() > 0, "session id issued");

    auto put = client.put("k1", "v1");
    c.expect(status_is(put, kv::AppStatus::Ok), "put k1 Ok");
    c.expect(put && put->id == 1, "reply id echoes request id");
    auto got = client.get("k1");
    c.expect(status_is(got, kv::AppStatus::Ok) && got->value == "v1",
             "get k1 returns v1");
    c.expect(status_is(client.get("missing"), kv::AppStatus::NotFound),
             "get missing key -> NotFound (app error)");
    c.expect(status_is(client.del("k1"), kv::AppStatus::Ok), "del k1 Ok");
    c.expect(status_is(client.get("k1"), kv::AppStatus::NotFound),
             "get deleted key -> NotFound");
    c.expect(status_is(client.del("k1"), kv::AppStatus::NotFound),
             "del missing key -> NotFound");
    c.expect(status_is(client.put("big", std::string(2048, 'x')),
                       kv::AppStatus::TooLarge),
             "oversized value -> TooLarge (app error, session alive)");
    c.expect(status_is(client.get(""), kv::AppStatus::BadRequest),
             "empty key -> BadRequest");
    c.expect(status_is(client.put("", "v"), kv::AppStatus::BadRequest),
             "put empty key -> BadRequest");
    c.expect(client.alive(), "session alive after app errors");

    std::vector<kv::BatchOp> ops = {
        {1, "a", "1"}, {1, "b", "2"}, {0, "a", ""}, {2, "b", ""},
        {0, "b", ""},
    };
    auto replies = client.pipeline(ops);
    c.expect(replies.has_value() && replies->size() == 5,
             "pipeline returns 5 replies");
    if (replies && replies->size() == 5) {
        const auto& rs = *replies;
        c.expect(rs[0].status == kv::AppStatus::Ok, "pipe put a Ok");
        c.expect(rs[1].status == kv::AppStatus::Ok, "pipe put b Ok");
        c.expect(rs[2].status == kv::AppStatus::Ok && rs[2].value == "1",
                 "pipe get a -> 1");
        c.expect(rs[3].status == kv::AppStatus::Ok, "pipe del b Ok");
        c.expect(rs[4].status == kv::AppStatus::NotFound,
                 "pipe get b after del -> NotFound");
        bool ids_ok = true;
        for (std::size_t i = 0; i < rs.size(); ++i) {
            ids_ok = ids_ok && rs[i].id == 10 + i;
        }
        c.expect(ids_ok, "pipeline replies in request order with ids");
    }

    auto bye = client.quit();
    c.expect(bye.has_value(), "quit returns ByeMsg");
    c.expect(bye && bye->served == 14,
             "ByeMsg served count == 14 (9 single + 5 pipelined)");
}

void scenario_watch_push(checker& c, kv::kv_server& server) {
    std::printf("[S3] server-push notifications on watched keys\n");
    auto watcher_r = kv::connect_v1(server.req_port(), "alice", "s3cret");
    auto writer_r = kv::connect_v1(server.req_port(), "bob", "hunter2");
    c.expect(watcher_r.ok && writer_r.ok, "watcher and writer auth ok");
    if (!watcher_r.client || !writer_r.client) return;
    auto& watcher = *watcher_r.client;
    auto& writer = *writer_r.client;

    c.expect(watcher.connect_notify(server.notify_port()),
             "notification session welcomed");
    c.expect(status_is(watcher.watch("watched"), kv::AppStatus::Ok),
             "watch watched Ok");

    c.expect(status_is(writer.put("watched", "hello"), kv::AppStatus::Ok),
             "writer put watched=hello Ok");
    auto n1 = watcher.wait_notification(3000);
    c.expect(n1.has_value(), "push notification received without polling");
    c.expect(n1 && n1->key == "watched" &&
                 n1->kind == kv::NotifyKind::Put && n1->value == "hello" &&
                 n1->version > 0,
             "notification carries key/value/version");

    c.expect(status_is(writer.del("watched"), kv::AppStatus::Ok),
             "writer del watched Ok");
    auto n2 = watcher.wait_notification(3000);
    c.expect(n2 && n2->kind == kv::NotifyKind::Deleted &&
                 n1 && n2->version > n1->version,
             "delete notification with newer version");

    bool acks_ok = false;
    for (int i = 0; i < 40 && !acks_ok; ++i) {
        acks_ok = server.stats().acks_received >= 2;
        if (!acks_ok) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    c.expect(acks_ok, "server received notification acks");

    c.expect(status_is(watcher.unwatch("watched"), kv::AppStatus::Ok),
             "unwatch Ok");
    c.expect(status_is(writer.put("watched", "again"), kv::AppStatus::Ok),
             "writer put after unwatch Ok");
    c.expect(watcher.expect_no_notification(500),
             "no notification after unwatch");

    auto wbye = watcher.quit();
    c.expect(wbye && wbye->served == 2, "watcher ByeMsg served == 2");
    auto bbye = writer.quit();
    c.expect(bbye && bbye->served == 3, "writer ByeMsg served == 3");
}

void scenario_v2_batch(checker& c, kv::kv_server& server) {
    std::printf("[S4] v2 client batch against v2 server\n");
    auto r = kv::connect_v2(server.req_port(), "carol", "pw3");
    c.expect(r.ok, "v2 auth ok");
    c.expect(r.generation == parley::negotiated_generation::current,
             "negotiated generation is current (v2)");
    c.expect(r.as_v2 != nullptr && r.as_v1 == nullptr,
             "dispatch produced the v2 client");
    if (!r.as_v2) return;
    auto& client = *r.as_v2;

    std::vector<kv::BatchOp> ops = {
        {1, "x", "1"},
        {1, "y", "2"},
        {0, "x", ""},
        {2, "y", ""},
        {0, "y", ""},
        {99, "z", ""},
        {1, "big", std::string(2048, 'x')},
    };
    auto reply = client.batch(ops);
    c.expect(reply.has_value() && reply->replies.size() == 7,
             "batch returns 7 replies");
    if (reply && reply->replies.size() == 7) {
        const auto& rs = reply->replies;
        c.expect(rs[0].status == kv::AppStatus::Ok, "batch put x Ok");
        c.expect(rs[1].status == kv::AppStatus::Ok, "batch put y Ok");
        c.expect(rs[2].status == kv::AppStatus::Ok && rs[2].value == "1",
                 "batch get x -> 1");
        c.expect(rs[3].status == kv::AppStatus::Ok, "batch del y Ok");
        c.expect(rs[4].status == kv::AppStatus::NotFound,
                 "batch get y -> NotFound");
        c.expect(rs[5].status == kv::AppStatus::BadRequest,
                 "batch unknown op 99 -> BadRequest (per-op)");
        c.expect(rs[6].status == kv::AppStatus::TooLarge,
                 "batch oversized put -> TooLarge (per-op)");
    }
    c.expect(status_is(client.get("x"), kv::AppStatus::Ok),
             "single get still works after batch");
    auto bye = client.quit();
    c.expect(bye && bye->served == 8,
             "ByeMsg served == 8 (7 batch ops + 1 get)");
    c.expect(server.stats().negotiated_v2 >= 1,
             "server counted a v2 negotiation");
    c.expect(server.stats().negotiated_v1 >= 1,
             "server counted v1 negotiations");
}

// Unrelated protocol for the mismatch scenario.
struct PingMsg {
    std::uint32_t n = 0;
};
using other_proto = parley::send<PingMsg, parley::recv<PingMsg>>;

void scenario_mismatch(checker& c, kv::kv_server& server) {
    std::printf("[S6] mismatched protocol rejected at handshake\n");
    const int fd = kv::connect_socket(server.req_port());
    c.expect(fd >= 0, "raw connect ok");
    if (fd < 0) return;
    auto state = std::make_shared<kv::tcp_state>(fd);
    auto ep = parley::handshake<other_proto>(kv::tcp_transport(state, 5000));
    c.expect(!ep.has_value(), "mismatched handshake fails");
    c.expect(!ep && ep.error() == parley::error::protocol_mismatch,
             "failure is protocol_mismatch, before any session byte");
    state->close_fd();

    auto r = kv::connect_v1(server.req_port(), "alice", "s3cret");
    c.expect(r.ok, "server still serves after mismatch");
    if (r.client) {
        auto got = r.client->get("x");
        c.expect(status_is(got, kv::AppStatus::Ok) && got->value == "1",
                 "store intact after mismatch");
        r.client->quit();
    }
}

void scenario_v2_fallback(checker& c) {
    std::printf("[S5] v2 client falls back against v1-only server\n");
    kv::kv_server server;
    kv::server_config config;
    config.v1_only = true;
    c.expect(server.start(config), "v1-only server starts");
    auto r = kv::connect_v2(server.req_port(), "dave", "pw4");
    c.expect(r.ok, "v2 client auth ok against v1 server");
    c.expect(r.generation == parley::negotiated_generation::predecessor,
             "negotiated generation is predecessor (v1)");
    c.expect(r.as_v1 != nullptr && r.as_v2 == nullptr,
             "dispatch produced the v1 client");
    if (r.as_v1) {
        c.expect(status_is(r.as_v1->put("k", "v"), kv::AppStatus::Ok),
                 "fallback put Ok");
        auto got = r.as_v1->get("k");
        c.expect(status_is(got, kv::AppStatus::Ok) && got->value == "v",
                 "fallback get Ok");
        auto bye = r.as_v1->quit();
        c.expect(bye && bye->served == 2, "fallback ByeMsg served == 2");
    }
    server.stop();
}

void scenario_sender_frame_limit(checker& c, kv::kv_server& server) {
    std::printf("[S8] sender-side frame limit vs application limit\n");
    auto r = kv::connect_v1(server.req_port(), "bob", "hunter2");
    c.expect(r.ok, "auth ok");
    if (!r.client) return;
    auto& client = *r.client;
    auto put = client.put("huge", std::string(20 * 1024 * 1024, 'y'));
    c.expect(!put.has_value(), "20 MiB put yields no app Reply");
    c.expect(client.last_error() == parley::error::frame_too_large,
             "failure is frame_too_large (parley error, not TooLarge)");
    const auto info = client.last_error_info();
    std::printf("  info error_info: %s\n",
                parley::to_string(info).c_str());
    c.expect(info.expected == 16 * 1024 * 1024 &&
                 info.observed > info.expected,
             "error_info carries limit and declared length");
    c.expect(!client.alive(), "session consumed by the failed send");
    client.abort();

    // Oversized auth payload: the send writes nothing, yet
    // the endpoint is consumed and the connect fails.
    auto r2 = kv::connect_v1(server.req_port(), "alice",
                             std::string(20 * 1024 * 1024, 't'));
    c.expect(!r2.ok && !r2.denied &&
                 r2.err == parley::error::frame_too_large,
             "oversized auth send -> frame_too_large, not a denial");

    bool failed_counted = false;
    for (int i = 0; i < 40 && !failed_counted; ++i) {
        failed_counted = server.stats().sessions_failed >= 1;
        if (!failed_counted) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    c.expect(failed_counted, "server counted failed sessions");
    auto r3 = kv::connect_v1(server.req_port(), "alice", "s3cret");
    c.expect(r3.ok, "server survives frame-limit abuse");
    if (r3.client) r3.client->quit();
}

// Raw wire helpers for the hostile-peer scenarios. The
// hello layout, frame format, and field framing are the
// documented wire surface (docs/api.md).
bool send_all(int fd, const std::vector<std::uint8_t>& bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t n =
            ::send(fd, bytes.data() + sent, bytes.size() - sent,
                   MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool recv_exact(int fd, std::uint8_t* buf, std::size_t n) {
    std::size_t got = 0;
    while (got < n) {
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, 3000) <= 0) return false;
        const ssize_t r = ::recv(fd, buf + got, n - got, 0);
        if (r <= 0) return false;
        got += static_cast<std::size_t>(r);
    }
    return true;
}

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xff));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
}
void append_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    const std::size_t old = out.size();
    out.resize(old + 4);
    for (int i = 0; i < 4; ++i) {
        out[old + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xff);
    }
}
void append_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    const std::size_t old = out.size();
    out.resize(old + 8);
    for (int i = 0; i < 8; ++i) {
        out[old + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xff);
    }
}
std::uint32_t read_u32(const std::uint8_t* p) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(p[i]) << (8 * i);
    return v;
}

std::vector<std::uint8_t> make_frame(const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out;
    append_u32(out, static_cast<std::uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::vector<std::uint8_t> make_field(const std::string& s) {
    std::vector<std::uint8_t> out;
    append_u32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
    return out;
}

bool read_frame(int fd, std::vector<std::uint8_t>& payload) {
    std::uint8_t len_buf[4];
    if (!recv_exact(fd, len_buf, 4)) return false;
    const std::uint32_t len = read_u32(len_buf);
    if (len > 1024 * 1024) return false;
    payload.assign(len, 0);
    return len == 0 || recv_exact(fd, payload.data(), len);
}

bool raw_handshake(int fd) {
    std::vector<std::uint8_t> hello = {'P', 'R', 'L', 'Y'};
    append_u16(hello, parley::protocol_version_v<kv::client_v1>);
    append_u64(hello, parley::protocol_fingerprint_v<kv::client_v1>);
    append_u64(hello, 0);
    if (!send_all(fd, hello)) return false;
    std::uint8_t peer_hello[22];
    if (!recv_exact(fd, peer_hello, 22)) return false;
    return std::memcmp(peer_hello, "PRLY", 4) == 0;
}

bool peer_closed(int fd) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    if (::poll(&pfd, 1, 3000) <= 0) return false;
    std::uint8_t b = 0;
    const ssize_t r = ::recv(fd, &b, 1, 0);
    return r <= 0;
}

bool wait_last_error(kv::kv_server& server, parley::error code) {
    for (int i = 0; i < 40; ++i) {
        if (server.stats().last_error == code) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return server.stats().last_error == code;
}

void scenario_hostile_peers(checker& c, kv::kv_server& server) {
    std::printf("[S9] hostile raw peers: oversized frame, bad branch\n");
    {
        const int fd = kv::connect_socket(server.req_port());
        c.expect(fd >= 0 && raw_handshake(fd), "raw v1 handshake accepted");
        std::vector<std::uint8_t> bogus_len;
        append_u32(bogus_len, 0x7fffffffu);
        c.expect(send_all(fd, bogus_len), "oversized length prefix sent");
        c.expect(peer_closed(fd), "server closes on oversized frame");
        ::close(fd);
        c.expect(wait_last_error(server, parley::error::frame_too_large),
                 "server recorded frame_too_large");
        const auto s = server.stats();
        c.expect(s.last_error_expected == 16 * 1024 * 1024 &&
                     s.last_error_observed == 0x7fffffffu,
                 "error_info: expected limit, observed declared length");
    }
    {
        const int fd = kv::connect_socket(server.req_port());
        c.expect(fd >= 0 && raw_handshake(fd), "raw v1 handshake accepted");
        std::vector<std::uint8_t> auth_payload = make_field("alice");
        const auto token_field = make_field("s3cret");
        auth_payload.insert(auth_payload.end(), token_field.begin(),
                            token_field.end());
        c.expect(send_all(fd, make_frame(auth_payload)), "raw auth sent");
        std::vector<std::uint8_t> branch_frame;
        c.expect(read_frame(fd, branch_frame) && branch_frame.size() == 4 &&
                     read_u32(branch_frame.data()) == 0,
                 "server selected AuthOk (index 0)");
        std::vector<std::uint8_t> welcome_frame;
        c.expect(read_frame(fd, welcome_frame), "welcome frame received");
        std::vector<std::uint8_t> bad_branch;
        append_u32(bad_branch, 99);
        c.expect(send_all(fd, make_frame(bad_branch)),
                 "branch index 99 sent");
        c.expect(peer_closed(fd), "server closes on bad branch index");
        ::close(fd);
        c.expect(wait_last_error(server,
                                 parley::error::protocol_violation),
                 "server recorded protocol_violation");
        const auto s = server.stats();
        std::printf("  info violation error_info: expected=%u observed=%u\n",
                    s.last_error_expected, s.last_error_observed);
        c.expect(s.last_error_expected == 7 && s.last_error_observed == 99,
                 "error_info: expected branch count 7, observed 99");
    }
    auto r = kv::connect_v1(server.req_port(), "alice", "s3cret");
    c.expect(r.ok, "server survives hostile peers");
    if (r.client) r.client->quit();
}

void scenario_graceful_shutdown(checker& c, kv::kv_server& server) {
    std::printf("[S7] graceful server shutdown with idle watcher\n");
    auto r = kv::connect_v1(server.req_port(), "dave", "pw4");
    c.expect(r.ok, "watcher auth ok");
    if (!r.client) return;
    auto& client = *r.client;
    c.expect(client.connect_notify(server.notify_port()),
             "notification session welcomed");
    c.expect(status_is(client.watch("shutdown-key"), kv::AppStatus::Ok),
             "watch Ok");

    auto stopped = std::async(std::launch::async, [&] { server.stop(); });
    c.expect(client.wait_bye(5000),
             "notification session receives Bye on shutdown");
    auto got = client.get("shutdown-key");
    c.expect(!got.has_value(),
             "request after shutdown fails (no app Reply)");
    const parley::error err = client.last_error();
    std::printf("  info request-after-shutdown error = %s\n",
                parley::to_string(err));
    c.expect(err == parley::error::peer_closed ||
                 err == parley::error::truncated_frame ||
                 err == parley::error::transport_error,
             "failure is a parley transport error, distinct from app "
             "statuses");
    const bool stop_done =
        stopped.wait_for(std::chrono::seconds(10)) ==
        std::future_status::ready;
    c.expect(stop_done, "server stop completes and joins threads");
    if (stop_done) stopped.get();
    client.abort();
}

}  // namespace

template <>
struct parley::codec<PingMsg> : parley::struct_codec<PingMsg, &PingMsg::n> {};
template <>
struct parley::payload_tag<PingMsg> : parley::field_tags<std::uint32_t> {};

int main() {
    std::atomic<bool> done{false};
    std::thread watchdog([&] {
        for (int i = 0; i < 90 && !done.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        if (!done.load()) {
            std::printf("FAIL watchdog: self-test hung\n");
            std::fflush(stdout);
            ::_exit(1);
        }
    });
    watchdog.detach();

    checker c;
    kv::kv_server server;
    kv::server_config config;
    if (!server.start(config)) {
        std::printf("FAIL server failed to start\n");
        return 1;
    }
    std::printf("kv_selftest: req_port=%u notify_port=%u\n",
                server.req_port(), server.notify_port());

    scenario_bad_auth(c, server);
    scenario_v1_basics(c, server);
    scenario_watch_push(c, server);
    scenario_v2_batch(c, server);
    scenario_mismatch(c, server);
    scenario_v2_fallback(c);
    scenario_sender_frame_limit(c, server);
    scenario_hostile_peers(c, server);
    scenario_graceful_shutdown(c, server);

    const auto stats = server.stats();
    std::printf(
        "server stats: sessions=%llu denied=%llu ops=%llu "
        "notifications=%llu acks=%llu handshake_failures=%llu "
        "negotiated_v1=%llu negotiated_v2=%llu\n",
        (unsigned long long)stats.sessions_served,
        (unsigned long long)stats.auth_denied,
        (unsigned long long)stats.ops_served,
        (unsigned long long)stats.notifications_sent,
        (unsigned long long)stats.acks_received,
        (unsigned long long)stats.handshake_failures,
        (unsigned long long)stats.negotiated_v1,
        (unsigned long long)stats.negotiated_v2);

    done.store(true);
    std::printf("kv_selftest: %d checks, %d failures\n", c.checks,
                c.failures);
    if (c.failures != 0) {
        std::printf("kv_selftest FAILED\n");
        return 1;
    }
    std::printf("kv_selftest ok\n");
    return 0;
}
