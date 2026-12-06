// kv server: two loopback listeners (request sessions and
// notification sessions), one thread per session. Request
// sessions negotiate the protocol generation with
// negotiated_handshake<server_v2> and dispatch to the v1
// or v2 serving loop; a v1-only mode serves server_v1
// through the plain handshake.

#pragma once

#include "kv/protocol.hxx"
#include "kv/store.hxx"
#include "kv/tcp_transport.hxx"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

namespace kv {

struct server_config {
    std::uint16_t req_port = 0;
    std::uint16_t notify_port = 0;
    bool v1_only = false;
    bool verbose = false;
};

struct server_stats {
    std::uint64_t sessions_served = 0;
    std::uint64_t auth_denied = 0;
    std::uint64_t ops_served = 0;
    std::uint64_t notifications_sent = 0;
    std::uint64_t acks_received = 0;
    std::uint64_t handshake_failures = 0;
    std::uint64_t negotiated_v1 = 0;
    std::uint64_t negotiated_v2 = 0;
    std::uint64_t notify_denied = 0;
    std::uint64_t sessions_failed = 0;
    parley::error last_error = parley::error::ok;
    std::uint32_t last_error_expected = 0;
    std::uint32_t last_error_observed = 0;
};

class kv_server {
public:
    kv_server() {
        users_["alice"] = "s3cret";
        users_["bob"] = "hunter2";
        users_["carol"] = "pw3";
        users_["dave"] = "pw4";
    }

    kv_server(const kv_server&) = delete;
    kv_server& operator=(const kv_server&) = delete;

    ~kv_server() { stop(); }

    bool start(const server_config& config) {
        config_ = config;
        req_listen_fd_ = listen_socket(config.req_port, req_port_);
        if (req_listen_fd_ < 0) return false;
        notify_listen_fd_ = listen_socket(config.notify_port, notify_port_);
        if (notify_listen_fd_ < 0) {
            ::close(req_listen_fd_);
            req_listen_fd_ = -1;
            return false;
        }
        req_accept_thread_ =
            std::thread([this] { accept_loop(req_listen_fd_, false); });
        notify_accept_thread_ =
            std::thread([this] { accept_loop(notify_listen_fd_, true); });
        return true;
    }

    std::uint16_t req_port() const { return req_port_; }
    std::uint16_t notify_port() const { return notify_port_; }

    server_stats stats() const {
        server_stats s;
        s.sessions_served = sessions_served_.load();
        s.auth_denied = auth_denied_.load();
        s.ops_served = ops_served_.load();
        s.notifications_sent = notifications_sent_.load();
        s.acks_received = acks_received_.load();
        s.handshake_failures = handshake_failures_.load();
        s.negotiated_v1 = negotiated_v1_.load();
        s.negotiated_v2 = negotiated_v2_.load();
        s.notify_denied = notify_denied_.load();
        s.sessions_failed = sessions_failed_.load();
        s.last_error = static_cast<parley::error>(last_error_code_.load());
        s.last_error_expected = last_error_expected_.load();
        s.last_error_observed = last_error_observed_.load();
        return s;
    }

    // Graceful stop: stop accepting, let notification
    // sessions send Bye, then shut request sockets down
    // and join every session thread.
    void stop() {
        if (stopped_.exchange(true)) return;
        stopping_.store(true);
        for (int fd : {req_listen_fd_, notify_listen_fd_}) {
            if (fd >= 0) {
                ::shutdown(fd, SHUT_RDWR);
                ::close(fd);
            }
        }
        req_listen_fd_ = -1;
        notify_listen_fd_ = -1;
        if (req_accept_thread_.joinable()) req_accept_thread_.join();
        if (notify_accept_thread_.joinable()) notify_accept_thread_.join();

        store_.close_all_queues();
        join_threads(notify_threads_);

        {
            std::lock_guard<std::mutex> lock(states_m_);
            for (auto& state : req_states_) state->shutdown_socket();
        }
        join_threads(req_threads_);

        std::lock_guard<std::mutex> lock(states_m_);
        for (auto& state : notify_states_) state->close_fd();
        for (auto& state : req_states_) state->close_fd();
    }

private:
    void log_line(const char* what) const {
        if (config_.verbose) std::printf("[server] %s\n", what);
    }

    void record_error(parley::error_info info) {
        last_error_code_.store(static_cast<int>(info.code));
        last_error_expected_.store(info.expected);
        last_error_observed_.store(info.observed);
    }

    static void join_threads(std::vector<std::thread>& threads) {
        for (auto& t : threads) {
            if (t.joinable()) t.join();
        }
        threads.clear();
    }

    void accept_loop(int listen_fd, bool is_notify) {
        while (!stopping_.load()) {
            const int conn = ::accept(listen_fd, nullptr, nullptr);
            if (conn < 0) {
                if (stopping_.load()) break;
                continue;
            }
            auto state = std::make_shared<tcp_state>(conn);
            {
                std::lock_guard<std::mutex> lock(states_m_);
                (is_notify ? notify_states_ : req_states_).push_back(state);
            }
            std::lock_guard<std::mutex> lock(threads_m_);
            if (is_notify) {
                notify_threads_.emplace_back([this, state] {
                    serve_notify(state);
                    state->close_fd();
                });
            } else {
                req_threads_.emplace_back([this, state] {
                    serve_request_conn(state);
                    state->close_fd();
                });
            }
        }
    }

    bool serve_request_conn(std::shared_ptr<tcp_state> state) {
        if (config_.v1_only) {
            auto ep = parley::handshake<server_v1>(tcp_transport(state));
            if (!ep) {
                ++handshake_failures_;
                log_line("v1 handshake failed");
                return false;
            }
            ++negotiated_v1_;
            const bool ok = serve_session(std::move(ep).value());
            if (!ok) ++sessions_failed_;
            return ok;
        }
        auto negotiated =
            parley::negotiated_handshake<server_v2>(tcp_transport(state));
        if (!negotiated) {
            ++handshake_failures_;
            log_line("negotiated handshake failed");
            return false;
        }
        if (negotiated.value().generation() ==
            parley::negotiated_generation::current) {
            ++negotiated_v2_;
        } else {
            ++negotiated_v1_;
        }
        const bool ok = std::move(negotiated).value().dispatch(
            [this](auto&& ep) { return serve_session(std::move(ep)); });
        if (!ok) ++sessions_failed_;
        return ok;
    }

    // Application auth, then the main loop. EP is
    // endpoint<server_v1> or endpoint<server_v2>.
    template <class EP>
    bool serve_session(EP ep) {
        auto auth = parley::flow(std::move(ep)).recv();
        if (!auth) {
            record_error(auth.error_info());
            return false;
        }
        auto got = std::move(auth).value();
        const AuthRequest req = got.msg;
        auto uit = users_.find(req.user);
        const bool ok = uit != users_.end() && uit->second == req.token;
        if (!ok) {
            ++auth_denied_;
            auto denied = parley::flow(std::move(got.next))
                              .select(AuthDenied{})
                              .send(DeniedMsg{"auth denied"})
                              .done();
            return denied.has_value();
        }
        const std::uint32_t session = next_session_.fetch_add(1);
        store_.register_session(session,
                                std::make_shared<notify_queue>());
        auto welcomed = parley::flow(std::move(got.next))
                            .select(AuthOk{})
                            .send(WelcomeMsg{session})
                            .done();
        if (!welcomed) {
            record_error(welcomed.error_info());
            store_.unregister_session(session);
            return false;
        }
        const bool served = serve_main(std::move(welcomed).value(), session);
        store_.unregister_session(session);
        ++sessions_served_;
        return served;
    }

    // Main loop. MainEP is the main-loop endpoint of the
    // negotiated generation; the v2 loop adds the Batch
    // handler.
    template <class MainEP>
    bool serve_main(MainEP ep, std::uint32_t session) {
        int ops = 0;
        auto r = parley::loop(
            std::move(ep),
            parley::body<int>([this, session, &ops](auto&& ep) {
                using loop_ep = std::decay_t<decltype(ep)>;
                using outcome = parley::loop_outcome<loop_ep, int>;

                auto on_get = [this, &ops](auto&& e) {
                    return parley::flow(std::move(e))
                        .recv_then([this, &ops](auto&& got) {
                            ++ops;
                            ++ops_served_;
                            return parley::flow(std::move(got.next))
                                .send(store_.get(got.msg.id, got.msg.key))
                                .done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                };
                auto on_put = [this, &ops](auto&& e) {
                    return parley::flow(std::move(e))
                        .recv_then([this, &ops](auto&& got) {
                            ++ops;
                            ++ops_served_;
                            return parley::flow(std::move(got.next))
                                .send(store_.put(got.msg.id, got.msg.key,
                                                 got.msg.value))
                                .done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                };
                auto on_delete = [this, &ops](auto&& e) {
                    return parley::flow(std::move(e))
                        .recv_then([this, &ops](auto&& got) {
                            ++ops;
                            ++ops_served_;
                            return parley::flow(std::move(got.next))
                                .send(store_.del(got.msg.id, got.msg.key))
                                .done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                };
                auto on_watch = [this, session, &ops](auto&& e) {
                    return parley::flow(std::move(e))
                        .recv_then([this, session, &ops](auto&& got) {
                            ++ops;
                            ++ops_served_;
                            return parley::flow(std::move(got.next))
                                .send(store_.watch(session, got.msg.id,
                                                   got.msg.key))
                                .done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                };
                auto on_unwatch = [this, session, &ops](auto&& e) {
                    return parley::flow(std::move(e))
                        .recv_then([this, session, &ops](auto&& got) {
                            ++ops;
                            ++ops_served_;
                            return parley::flow(std::move(got.next))
                                .send(store_.unwatch(session, got.msg.id,
                                                     got.msg.key))
                                .done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                };
                auto on_pipeline = [this, &ops](auto&& pep)
                    -> parley::result<outcome> {
                    auto pipe_ep = std::move(pep);
                    std::vector<Reply> replies;
                    std::optional<loop_ep> main_ep;
                    std::optional<parley::error_info> inner_error;
                    bool flushed = false;
                    while (!flushed) {
                        auto m = std::move(pipe_ep).match(
                            parley::handler<PipeGet>([&](auto&& e) {
                                auto r = parley::flow(std::move(e)).recv();
                                if (!r) {
                                    inner_error = r.error_info();
                                    return false;
                                }
                                auto got = std::move(r).value();
                                ++ops;
                                ++ops_served_;
                                replies.push_back(
                                    store_.get(got.msg.id, got.msg.key));
                                pipe_ep = std::move(got.next);
                                return true;
                            }),
                            parley::handler<PipePut>([&](auto&& e) {
                                auto r = parley::flow(std::move(e)).recv();
                                if (!r) {
                                    inner_error = r.error_info();
                                    return false;
                                }
                                auto got = std::move(r).value();
                                ++ops;
                                ++ops_served_;
                                replies.push_back(store_.put(
                                    got.msg.id, got.msg.key, got.msg.value));
                                pipe_ep = std::move(got.next);
                                return true;
                            }),
                            parley::handler<PipeDelete>([&](auto&& e) {
                                auto r = parley::flow(std::move(e)).recv();
                                if (!r) {
                                    inner_error = r.error_info();
                                    return false;
                                }
                                auto got = std::move(r).value();
                                ++ops;
                                ++ops_served_;
                                replies.push_back(
                                    store_.del(got.msg.id, got.msg.key));
                                pipe_ep = std::move(got.next);
                                return true;
                            }),
                            parley::handler<Flush>([&](auto&& e) {
                                auto rep_ep = std::move(e);
                                for (auto& rep : replies) {
                                    auto s = parley::flow(std::move(rep_ep))
                                                 .select(MoreReply{})
                                                 .send(rep)
                                                 .done();
                                    if (!s) {
                                        inner_error = s.error_info();
                                        return false;
                                    }
                                    rep_ep = std::move(s).value();
                                }
                                auto fin = parley::flow(std::move(rep_ep))
                                               .select(EndReplies{})
                                               .done();
                                if (!fin) {
                                    inner_error = fin.error_info();
                                    return false;
                                }
                                main_ep = std::move(fin).value();
                                flushed = true;
                                return true;
                            }));
                        if (!m) return parley::result<outcome>{m.error_info()};
                        if (!m.value()) {
                            return parley::result<outcome>{
                                inner_error.value_or(parley::error_info{
                                    parley::error::transport_error, 0, 0})};
                        }
                    }
                    return parley::result<outcome>{
                        outcome{parley::again(std::move(*main_ep))}};
                };
                auto on_quit = [this, &ops](auto&& e)
                    -> parley::result<outcome> {
                    auto sent = parley::flow(std::move(e))
                                    .send(ByeMsg{
                                        static_cast<std::uint32_t>(ops)})
                                    .done();
                    if (!sent) {
                        return parley::result<outcome>{sent.error_info()};
                    }
                    return parley::result<outcome>{
                        outcome{parley::done(ops)}};
                };

                if constexpr (std::is_same_v<typename loop_ep::protocol,
                                             server_main_loop_v2>) {
                    auto on_batch = [this, &ops](auto&& e) {
                        return parley::flow(std::move(e))
                            .recv_then([this, &ops](auto&& got) {
                                BatchReply reply;
                                reply.id = got.msg.id;
                                std::uint32_t index = 0;
                                for (const auto& op : got.msg.ops) {
                                    reply.replies.push_back(
                                        store_.apply_batch_op(index, op));
                                    ++index;
                                }
                                ops += static_cast<int>(got.msg.ops.size());
                                ops_served_ += got.msg.ops.size();
                                return parley::flow(std::move(got.next))
                                    .send(reply)
                                    .done();
                            })
                            .transform([](auto&& next) {
                                return parley::again(std::move(next));
                            });
                    };
                    return std::move(ep).match(
                        parley::handler<Get>(on_get),
                        parley::handler<Put>(on_put),
                        parley::handler<Delete>(on_delete),
                        parley::handler<Watch>(on_watch),
                        parley::handler<Unwatch>(on_unwatch),
                        parley::handler<Pipeline>(on_pipeline),
                        parley::handler<Quit>(on_quit),
                        parley::handler<Batch>(on_batch));
                } else {
                    return std::move(ep).match(
                        parley::handler<Get>(on_get),
                        parley::handler<Put>(on_put),
                        parley::handler<Delete>(on_delete),
                        parley::handler<Watch>(on_watch),
                        parley::handler<Unwatch>(on_unwatch),
                        parley::handler<Pipeline>(on_pipeline),
                        parley::handler<Quit>(on_quit));
                }
            }));
        if (!r) record_error(r.error_info());
        return r.has_value();
    }

    bool serve_notify(std::shared_ptr<tcp_state> state) {
        auto ep =
            parley::handshake<notify_server_proto>(tcp_transport(state));
        if (!ep) {
            ++handshake_failures_;
            return false;
        }
        auto auth = parley::flow(std::move(ep).value()).recv();
        if (!auth) return false;
        auto got = std::move(auth).value();
        const std::uint32_t session = got.msg.session_id;
        auto queue = store_.queue_for(session);
        if (!queue) {
            ++notify_denied_;
            auto denied = parley::flow(std::move(got.next))
                              .select(NotifyDenied{})
                              .send(DeniedMsg{"unknown session"})
                              .done();
            return denied.has_value();
        }
        auto welcomed = parley::flow(std::move(got.next))
                            .select(NotifyOk{})
                            .send(NotifyWelcome{session})
                            .done();
        if (!welcomed) return false;
        auto loop_ep = std::move(welcomed).value();
        std::uint32_t expected_seq = 1;
        for (;;) {
            std::optional<Notification> next = queue->wait_pop();
            if (!next) {
                auto bye =
                    parley::flow(std::move(loop_ep)).select(Bye{}).done();
                return bye.has_value();
            }
            auto sent = parley::flow(std::move(loop_ep))
                            .select(Notify{})
                            .send(*next)
                            .done();
            if (!sent) return false;
            ++notifications_sent_;
            auto ack = parley::flow(std::move(sent).value()).recv();
            if (!ack) return false;
            auto got_ack = std::move(ack).value();
            ++acks_received_;
            if (got_ack.msg.seq != expected_seq) {
                log_line("ack sequence mismatch");
            }
            expected_seq = got_ack.msg.seq + 1;
            loop_ep = std::move(got_ack.next);
        }
    }

    server_config config_;
    kv_store store_;
    std::map<std::string, std::string> users_;

    int req_listen_fd_ = -1;
    int notify_listen_fd_ = -1;
    std::uint16_t req_port_ = 0;
    std::uint16_t notify_port_ = 0;

    std::atomic<bool> stopping_{false};
    std::atomic<bool> stopped_{false};
    std::atomic<std::uint32_t> next_session_{1};

    std::atomic<std::uint64_t> sessions_served_{0};
    std::atomic<std::uint64_t> auth_denied_{0};
    std::atomic<std::uint64_t> ops_served_{0};
    std::atomic<std::uint64_t> notifications_sent_{0};
    std::atomic<std::uint64_t> acks_received_{0};
    std::atomic<std::uint64_t> handshake_failures_{0};
    std::atomic<std::uint64_t> negotiated_v1_{0};
    std::atomic<std::uint64_t> negotiated_v2_{0};
    std::atomic<std::uint64_t> notify_denied_{0};
    std::atomic<std::uint64_t> sessions_failed_{0};
    std::atomic<int> last_error_code_{0};
    std::atomic<std::uint32_t> last_error_expected_{0};
    std::atomic<std::uint32_t> last_error_observed_{0};

    std::thread req_accept_thread_;
    std::thread notify_accept_thread_;

    std::mutex threads_m_;
    std::vector<std::thread> req_threads_;
    std::vector<std::thread> notify_threads_;

    std::mutex states_m_;
    std::vector<std::shared_ptr<tcp_state>> req_states_;
    std::vector<std::shared_ptr<tcp_state>> notify_states_;
};

}  // namespace kv
