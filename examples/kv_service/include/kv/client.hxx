// kv client: owns one request-session endpoint (main
// thread) and, after connect_notify, one notification
// endpoint (watcher thread). Endpoint ownership is
// single-threaded by construction: each endpoint lives
// on exactly one thread for its whole life.

#pragma once

#include "kv/protocol.hxx"
#include "kv/tcp_transport.hxx"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace kv {

using main_ep_v1 = parley::endpoint<main_loop_v1, tcp_transport>;
using main_ep_v2 = parley::endpoint<main_loop_v2, tcp_transport>;

// Notifications delivered by the watcher thread.
class notify_inbox {
public:
    void push(Notification n) {
        {
            std::lock_guard<std::mutex> lock(m_);
            queue_.push_back(std::move(n));
        }
        cv_.notify_all();
    }
    void set_welcomed() {
        {
            std::lock_guard<std::mutex> lock(m_);
            welcomed_ = true;
        }
        cv_.notify_all();
    }
    void set_bye() {
        {
            std::lock_guard<std::mutex> lock(m_);
            bye_ = true;
        }
        cv_.notify_all();
    }
    void set_failed(std::string reason) {
        {
            std::lock_guard<std::mutex> lock(m_);
            failed_ = true;
            fail_reason_ = std::move(reason);
        }
        cv_.notify_all();
    }

    bool wait_welcome(int timeout_ms) {
        std::unique_lock<std::mutex> lock(m_);
        return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                            [&] { return welcomed_ || failed_; }) &&
               welcomed_;
    }

    std::optional<Notification> wait_notification(int timeout_ms) {
        std::unique_lock<std::mutex> lock(m_);
        const bool ready = cv_.wait_for(
            lock, std::chrono::milliseconds(timeout_ms),
            [&] { return !queue_.empty() || bye_ || failed_; });
        if (!ready || queue_.empty()) return std::nullopt;
        Notification n = std::move(queue_.front());
        queue_.pop_front();
        return n;
    }

    bool wait_bye(int timeout_ms) {
        std::unique_lock<std::mutex> lock(m_);
        return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                            [&] { return bye_ || failed_; }) &&
               bye_;
    }

    std::size_t pending() {
        std::lock_guard<std::mutex> lock(m_);
        return queue_.size();
    }
    bool failed() {
        std::lock_guard<std::mutex> lock(m_);
        return failed_;
    }
    std::string fail_reason() {
        std::lock_guard<std::mutex> lock(m_);
        return fail_reason_;
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Notification> queue_;
    bool welcomed_ = false;
    bool bye_ = false;
    bool failed_ = false;
    std::string fail_reason_;
};

namespace detail {

inline void run_watcher(std::shared_ptr<tcp_state> state,
                        std::uint32_t session,
                        std::shared_ptr<notify_inbox> inbox) {
    auto ep = parley::handshake<notify_client_proto>(tcp_transport(state));
    if (!ep) {
        inbox->set_failed(parley::to_string(ep.error()));
        return;
    }
    auto sent = parley::flow(std::move(ep).value())
                    .send(NotifyAuth{session})
                    .done();
    if (!sent) {
        inbox->set_failed(parley::to_string(sent.error()));
        return;
    }
    bool welcomed = false;
    auto m = std::move(sent).value().match(
        parley::handler<NotifyOk>([&](auto&& e) {
            auto r = parley::flow(std::move(e)).recv();
            if (!r) return false;
            auto got = std::move(r).value();
            welcomed = got.msg.session_id == session;
            inbox->set_welcomed();
            auto loop_ep = std::move(got.next);
            std::uint32_t seq = 0;
            bool done = false;
            while (!done) {
                auto mm = std::move(loop_ep).match(
                    parley::handler<Notify>([&](auto&& ne) {
                        auto nr = parley::flow(std::move(ne)).recv();
                        if (!nr) return false;
                        auto ngot = std::move(nr).value();
                        inbox->push(ngot.msg);
                        auto acked = parley::flow(std::move(ngot.next))
                                         .send(Ack{++seq})
                                         .done();
                        if (!acked) return false;
                        loop_ep = std::move(acked).value();
                        return true;
                    }),
                    parley::handler<Bye>([&](auto&&) {
                        inbox->set_bye();
                        done = true;
                        return true;
                    }));
                if (!mm || !mm.value()) return false;
            }
            return true;
        }),
        parley::handler<NotifyDenied>([&](auto&& e) {
            auto r = parley::flow(std::move(e)).recv();
            if (r) inbox->set_failed(std::move(r).value().msg.reason);
            return false;
        }));
    if (!m || !m.value()) {
        if (!inbox->failed()) {
            inbox->set_failed(m ? "watcher session failed"
                                : parley::to_string(m.error()));
        }
    }
    (void)welcomed;
}

// Application auth exchange shared by all connect paths.
// On success, out holds the main-loop endpoint.
template <class MainEP, class EP>
bool auth_exchange(EP ep, const std::string& user, const std::string& token,
                   std::uint32_t& session_out,
                   std::variant<DeniedMsg, MainEP>& out,
                   std::optional<parley::error_info>& transport_error) {
    auto sent = parley::flow(std::move(ep))
                    .send(AuthRequest{user, token})
                    .done();
    if (!sent) {
        transport_error = sent.error_info();
        return false;
    }
    auto m = std::move(sent).value().match(
        parley::handler<AuthOk>(
            [&](auto&& e) -> std::variant<DeniedMsg, MainEP> {
                auto r = parley::flow(std::move(e)).recv();
                if (!r) {
                    transport_error = r.error_info();
                    return DeniedMsg{""};
                }
                auto got = std::move(r).value();
                session_out = got.msg.session_id;
                return std::variant<DeniedMsg, MainEP>{std::in_place_type<MainEP>, std::move(got.next)};
            }),
        parley::handler<AuthDenied>(
            [&](auto&& e) -> std::variant<DeniedMsg, MainEP> {
                auto r = parley::flow(std::move(e)).recv();
                if (!r) {
                    transport_error = r.error_info();
                    return DeniedMsg{""};
                }
                return std::variant<DeniedMsg, MainEP>{
                    std::move(r).value().msg};
            }));
    if (!m) {
        transport_error = m.error_info();
        return false;
    }
    out = std::move(m).value();
    return true;
}

}  // namespace detail

template <class MainEP>
class kv_client {
public:
    kv_client(MainEP ep, std::uint32_t session,
              std::shared_ptr<tcp_state> req_state)
        : ep_(std::move(ep)),
          session_(session),
          req_state_(std::move(req_state)) {}

    kv_client(const kv_client&) = delete;
    kv_client& operator=(const kv_client&) = delete;
    kv_client(kv_client&&) = delete;
    kv_client& operator=(kv_client&&) = delete;

    ~kv_client() { abort(); }

    std::uint32_t session() const { return session_; }
    bool alive() const { return alive_; }
    parley::error last_error() const { return last_error_; }
    parley::error_info last_error_info() const { return last_error_info_; }

    std::optional<Reply> get(const std::string& key) {
        if (!alive_) return std::nullopt;
        const std::uint32_t id = next_id_++;
        auto step = parley::flow(std::move(ep_))
                        .select(Get{})
                        .send(GetReq{id, key})
                        .recv();
        return finish_reply(std::move(step));
    }

    std::optional<Reply> put(const std::string& key,
                             const std::string& value) {
        if (!alive_) return std::nullopt;
        const std::uint32_t id = next_id_++;
        auto step = parley::flow(std::move(ep_))
                        .select(Put{})
                        .send(PutReq{id, key, value})
                        .recv();
        return finish_reply(std::move(step));
    }

    std::optional<Reply> del(const std::string& key) {
        if (!alive_) return std::nullopt;
        const std::uint32_t id = next_id_++;
        auto step = parley::flow(std::move(ep_))
                        .select(Delete{})
                        .send(DelReq{id, key})
                        .recv();
        return finish_reply(std::move(step));
    }

    std::optional<Reply> watch(const std::string& key) {
        if (!alive_) return std::nullopt;
        const std::uint32_t id = next_id_++;
        auto step = parley::flow(std::move(ep_))
                        .select(Watch{})
                        .send(WatchReq{id, key})
                        .recv();
        return finish_reply(std::move(step));
    }

    std::optional<Reply> unwatch(const std::string& key) {
        if (!alive_) return std::nullopt;
        const std::uint32_t id = next_id_++;
        auto step = parley::flow(std::move(ep_))
                        .select(Unwatch{})
                        .send(UnwatchReq{id, key})
                        .recv();
        return finish_reply(std::move(step));
    }

    // Pipelined phase: every request is sent before any
    // reply is read. The protocol's send phase has no
    // receive, so the ordering is enforced by the types.
    std::optional<std::vector<Reply>> pipeline(
        const std::vector<BatchOp>& ops) {
        if (!alive_) return std::nullopt;
        auto entered =
            parley::flow(std::move(ep_)).select(Pipeline{}).done();
        if (!entered) {
            fail(entered.error_info());
            return std::nullopt;
        }
        auto pipe_ep = std::move(entered).value();
        for (const auto& op : ops) {
            const std::uint32_t id = next_id_++;
            bool ok = false;
            std::optional<parley::error_info> err;
            switch (op.op) {
                case 0: {
                    auto s = parley::flow(std::move(pipe_ep))
                                 .select(PipeGet{})
                                 .send(GetReq{id, op.key})
                                 .done();
                    ok = s.has_value();
                    if (ok) pipe_ep = std::move(s).value();
                    else err = s.error_info();
                    break;
                }
                case 1: {
                    auto s = parley::flow(std::move(pipe_ep))
                                 .select(PipePut{})
                                 .send(PutReq{id, op.key, op.value})
                                 .done();
                    ok = s.has_value();
                    if (ok) pipe_ep = std::move(s).value();
                    else err = s.error_info();
                    break;
                }
                case 2: {
                    auto s = parley::flow(std::move(pipe_ep))
                                 .select(PipeDelete{})
                                 .send(DelReq{id, op.key})
                                 .done();
                    ok = s.has_value();
                    if (ok) pipe_ep = std::move(s).value();
                    else err = s.error_info();
                    break;
                }
                default:
                    fail(parley::error_info{parley::error::invalid_state, 0,
                                            0});
                    return std::nullopt;
            }
            if (!ok) {
                fail(err.value_or(parley::error_info{
                    parley::error::transport_error, 0, 0}));
                return std::nullopt;
            }
        }
        auto flushed =
            parley::flow(std::move(pipe_ep)).select(Flush{}).done();
        if (!flushed) {
            fail(flushed.error_info());
            return std::nullopt;
        }
        auto rep_ep = std::move(flushed).value();
        std::vector<Reply> replies;
        std::optional<parley::error_info> inner_error;
        bool done = false;
        while (!done) {
            auto m = std::move(rep_ep).match(
                parley::handler<MoreReply>([&](auto&& e) {
                    auto r = parley::flow(std::move(e)).recv();
                    if (!r) {
                        inner_error = r.error_info();
                        return false;
                    }
                    auto got = std::move(r).value();
                    replies.push_back(got.msg);
                    rep_ep = std::move(got.next);
                    return true;
                }),
                parley::handler<EndReplies>([&](auto&& e) {
                    ep_ = std::move(e);
                    done = true;
                    return true;
                }));
            if (!m) {
                fail(m.error_info());
                return std::nullopt;
            }
            if (!m.value()) {
                fail(inner_error.value_or(parley::error_info{
                    parley::error::transport_error, 0, 0}));
                return std::nullopt;
            }
        }
        return replies;
    }

    // v2 batch operation (single request, vector reply).
    std::optional<BatchReply> batch(const std::vector<BatchOp>& ops) {
        static_assert(std::is_same_v<typename MainEP::protocol, main_loop_v2>,
                      "batch requires a v2 session");
        if (!alive_) return std::nullopt;
        const std::uint32_t id = next_id_++;
        auto step = parley::flow(std::move(ep_))
                        .select(Batch{})
                        .send(BatchReq{id, ops})
                        .recv();
        if (!step) {
            fail(step.error_info());
            return std::nullopt;
        }
        auto got = std::move(step).value();
        ep_ = std::move(got.next);
        return got.msg;
    }

    bool connect_notify(std::uint16_t notify_port) {
        const int fd = connect_socket(notify_port);
        if (fd < 0) return false;
        notify_state_ = std::make_shared<tcp_state>(fd);
        inbox_ = std::make_shared<notify_inbox>();
        watcher_ = std::thread(detail::run_watcher, notify_state_, session_,
                               inbox_);
        return inbox_->wait_welcome(5000);
    }

    std::optional<Notification> wait_notification(int timeout_ms) {
        if (!inbox_) return std::nullopt;
        return inbox_->wait_notification(timeout_ms);
    }

    bool expect_no_notification(int timeout_ms) {
        if (!inbox_) return false;
        auto n = inbox_->wait_notification(timeout_ms);
        return !n.has_value() && !inbox_->failed();
    }

    bool wait_bye(int timeout_ms) {
        if (!inbox_) return false;
        return inbox_->wait_bye(timeout_ms);
    }

    // Graceful shutdown: Quit, read the server's ByeMsg,
    // then the notification session receives Bye when the
    // server unregisters the session.
    std::optional<ByeMsg> quit() {
        std::optional<ByeMsg> bye;
        if (alive_) {
            auto step = parley::flow(std::move(ep_)).select(Quit{}).recv();
            if (step) {
                auto got = std::move(step).value();
                bye = got.msg;
                // got.next is the terminal (end) endpoint;
                // it is dropped here, closing the session.
            } else {
                fail(step.error_info());
            }
            alive_ = false;
        }
        if (watcher_.joinable()) {
            if (inbox_) inbox_->wait_bye(3000);
            watcher_.join();
        }
        close_states();
        return bye;
    }

    void abort() {
        alive_ = false;
        if (req_state_) req_state_->shutdown_socket();
        if (notify_state_) notify_state_->shutdown_socket();
        if (watcher_.joinable()) watcher_.join();
        close_states();
    }

private:
    template <class Step>
    std::optional<Reply> finish_reply(Step&& step) {
        if (!step) {
            fail(step.error_info());
            return std::nullopt;
        }
        auto got = std::move(step).value();
        ep_ = std::move(got.next);
        return got.msg;
    }

    void fail(parley::error_info info) {
        alive_ = false;
        last_error_ = info.code;
        last_error_info_ = info;
    }

    void close_states() {
        if (req_state_) req_state_->close_fd();
        if (notify_state_) notify_state_->close_fd();
    }

    MainEP ep_;
    std::uint32_t session_ = 0;
    std::uint32_t next_id_ = 1;
    bool alive_ = true;
    parley::error last_error_ = parley::error::ok;
    parley::error_info last_error_info_{parley::error::ok, 0, 0};
    std::shared_ptr<tcp_state> req_state_;
    std::shared_ptr<tcp_state> notify_state_;
    std::shared_ptr<notify_inbox> inbox_;
    std::thread watcher_;
};

struct v1_connect_result {
    bool ok = false;
    bool denied = false;
    std::string reason;
    parley::error err = parley::error::ok;
    std::unique_ptr<kv_client<main_ep_v1>> client;
};

inline v1_connect_result connect_v1(std::uint16_t req_port,
                                    const std::string& user,
                                    const std::string& token) {
    v1_connect_result result;
    const int fd = connect_socket(req_port);
    if (fd < 0) {
        result.err = parley::error::transport_error;
        return result;
    }
    auto state = std::make_shared<tcp_state>(fd);
    auto ep = parley::handshake<client_v1>(tcp_transport(state, 15000));
    if (!ep) {
        result.err = ep.error();
        state->close_fd();
        return result;
    }
    std::uint32_t session = 0;
    std::variant<DeniedMsg, main_ep_v1> out;
    std::optional<parley::error_info> terr;
    if (!detail::auth_exchange(std::move(ep).value(), user, token, session,
                               out, terr)) {
        result.err = terr ? terr->code : parley::error::transport_error;
        state->close_fd();
        return result;
    }
    if (auto* denied = std::get_if<DeniedMsg>(&out)) {
        result.denied = true;
        result.reason = denied->reason;
        state->close_fd();
        return result;
    }
    result.ok = true;
    result.client = std::make_unique<kv_client<main_ep_v1>>(
        std::move(std::get<main_ep_v1>(out)), session, state);
    return result;
}

struct v2_connect_result {
    bool ok = false;
    bool denied = false;
    std::string reason;
    parley::error err = parley::error::ok;
    parley::negotiated_generation generation =
        parley::negotiated_generation::predecessor;
    std::unique_ptr<kv_client<main_ep_v1>> as_v1;
    std::unique_ptr<kv_client<main_ep_v2>> as_v2;
};

inline v2_connect_result connect_v2(std::uint16_t req_port,
                                    const std::string& user,
                                    const std::string& token) {
    v2_connect_result result;
    const int fd = connect_socket(req_port);
    if (fd < 0) {
        result.err = parley::error::transport_error;
        return result;
    }
    auto state = std::make_shared<tcp_state>(fd);
    auto negotiated =
        parley::negotiated_handshake<client_v2>(tcp_transport(state, 15000));
    if (!negotiated) {
        result.err = negotiated.error();
        state->close_fd();
        return result;
    }
    result.generation = negotiated.value().generation();
    std::move(negotiated).value().dispatch([&](auto&& ep) {
        using EP = std::decay_t<decltype(ep)>;
        std::uint32_t session = 0;
        std::optional<parley::error_info> terr;
        if constexpr (std::is_same_v<typename EP::protocol, client_v2>) {
            std::variant<DeniedMsg, main_ep_v2> out;
            if (!detail::auth_exchange(std::move(ep), user, token, session,
                                       out, terr)) {
                result.err =
                    terr ? terr->code : parley::error::transport_error;
                return 0;
            }
            if (auto* denied = std::get_if<DeniedMsg>(&out)) {
                result.denied = true;
                result.reason = denied->reason;
                return 0;
            }
            result.ok = true;
            result.as_v2 = std::make_unique<kv_client<main_ep_v2>>(
                std::move(std::get<main_ep_v2>(out)), session, state);
        } else {
            std::variant<DeniedMsg, main_ep_v1> out;
            if (!detail::auth_exchange(std::move(ep), user, token, session,
                                       out, terr)) {
                result.err =
                    terr ? terr->code : parley::error::transport_error;
                return 0;
            }
            if (auto* denied = std::get_if<DeniedMsg>(&out)) {
                result.denied = true;
                result.reason = denied->reason;
                return 0;
            }
            result.ok = true;
            result.as_v1 = std::make_unique<kv_client<main_ep_v1>>(
                std::move(std::get<main_ep_v1>(out)), session, state);
        }
        return 0;
    });
    if (!result.ok) state->close_fd();
    return result;
}

}  // namespace kv
