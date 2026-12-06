// Windows IOCP transport: an overlapped-I/O async
// transport over a Windows I/O completion port, running
// an async handshake and a query/response session.
//
// The example is a loopback self-test: a listener
// accepts one connection in a thread while the client
// connects in the same process, so CI can run it
// unattended.
//
// The transport implements the async transport
// contract: async_send / async_recv start an overlapped
// WSASend / WSARecv and invoke the completion exactly
// once, from the completion-port worker thread. Buffer
// pointers stay valid until the completion runs, as the
// contract requires. abort() cancels outstanding I/O
// and shuts the socket down. Completions may run on
// the worker thread concurrently with the coroutine;
// parley's operation state machine is built for that.

#ifndef _WIN32
#error "windows_iocp.cxx requires Windows"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <parley/async.hxx>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace {

struct Query {};
struct Quit {};
struct Loop {};

struct Request {
    std::uint32_t n = 0;
};
struct Response {
    std::uint32_t n = 0;
};

}  // namespace

template <>
struct parley::codec<Request> : parley::struct_codec<Request, &Request::n> {};
template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::n> {};
template <>
struct parley::payload_tag<Request>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<Response>
    : parley::field_tags<std::uint32_t> {};

namespace {

using client_proto = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::seq<parley::send<Request>,
                                                parley::recv<Response>,
                                                parley::var<Loop>>>,
              parley::branch<Quit, parley::end>>>;

// One overlapped operation. The completion runs on the
// worker thread; the context is erased afterwards.
struct iocp_op {
    OVERLAPPED overlapped{};
    WSABUF buffer{};
    bool is_send = false;
    std::function<void(bool)> send_done;
    std::function<void(parley::recv_outcome)> recv_done;
};

struct iocp_state {
    SOCKET socket = INVALID_SOCKET;
    HANDLE port = nullptr;
    std::mutex mutex;
    std::map<OVERLAPPED*, std::unique_ptr<iocp_op>> pending;
    std::atomic<bool> stopping{false};

    // Handles close when the last reference dies: the
    // worker thread holds one, so the port outlives
    // every queued completion.
    ~iocp_state() {
        if (socket != INVALID_SOCKET) ::closesocket(socket);
        if (port != nullptr) ::CloseHandle(port);
    }
};

// Completion-port worker: dispatches each completion
// to its operation context exactly once.
void iocp_worker(std::shared_ptr<iocp_state> state) {
    for (;;) {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        OVERLAPPED* overlapped = nullptr;
        const BOOL ok = ::GetQueuedCompletionStatus(
            state->port, &bytes, &key, &overlapped, INFINITE);
        if (overlapped == nullptr) {
            // Stop sentinel: exit once every pending
            // operation has completed, so no OVERLAPPED
            // is freed while the kernel still owns it.
            if (state->stopping.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lock(state->mutex);
                if (state->pending.empty()) return;
            }
            continue;
        }
        std::unique_ptr<iocp_op> op;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            auto it = state->pending.find(overlapped);
            if (it == state->pending.end()) continue;
            op = std::move(it->second);
            state->pending.erase(it);
        }
        if (op->is_send) {
            op->send_done(ok != FALSE && bytes == op->buffer.len);
        } else if (ok == FALSE) {
            op->recv_done({parley::recv_status::error, 0});
        } else if (bytes == 0) {
            op->recv_done({parley::recv_status::closed, 0});
        } else {
            op->recv_done(
                {parley::recv_status::bytes, static_cast<std::size_t>(bytes)});
        }
        // Shutdown drain: the sentinel may precede the
        // cancellation completions, so exit here once
        // the last pending operation has completed.
        if (state->stopping.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->pending.empty()) return;
        }
    }
}

// Overlapped TCP transport on an I/O completion port.
// Move-only; the worker thread and pending operations
// move with the shared state.
class iocp_transport {
public:
    explicit iocp_transport(SOCKET socket) {
        state_ = std::make_shared<iocp_state>();
        state_->socket = socket;
        state_->port = ::CreateIoCompletionPort(
            reinterpret_cast<HANDLE>(socket), nullptr, 0, 1);
        worker_ = std::thread(iocp_worker, state_);
    }

    iocp_transport(const iocp_transport&) = delete;
    iocp_transport& operator=(const iocp_transport&) = delete;

    iocp_transport(iocp_transport&& other) noexcept
        : state_(std::move(other.state_)),
          worker_(std::move(other.worker_)) {}
    iocp_transport& operator=(iocp_transport&& other) noexcept {
        if (this != &other) {
            stop();
            state_ = std::move(other.state_);
            worker_ = std::move(other.worker_);
        }
        return *this;
    }
    ~iocp_transport() { stop(); }

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size,
                    F&& done) {
        auto op = std::make_unique<iocp_op>();
        op->is_send = true;
        op->buffer.buf = reinterpret_cast<char*>(
            const_cast<std::uint8_t*>(data));
        op->buffer.len = static_cast<ULONG>(size);
        op->send_done = std::forward<F>(done);
        iocp_op* raw = op.get();
        OVERLAPPED* overlapped = &raw->overlapped;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->pending[overlapped] = std::move(op);
        }
        DWORD sent = 0;
        const int rc = ::WSASend(state_->socket, &raw->buffer, 1,
                                 &sent, 0, overlapped, nullptr);
        if (rc == SOCKET_ERROR &&
            ::WSAGetLastError() != WSA_IO_PENDING) {
            std::unique_ptr<iocp_op> failed;
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                auto it = state_->pending.find(overlapped);
                if (it != state_->pending.end()) {
                    failed = std::move(it->second);
                    state_->pending.erase(it);
                }
            }
            if (failed) failed->send_done(false);
        }
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        auto op = std::make_unique<iocp_op>();
        op->is_send = false;
        op->buffer.buf = reinterpret_cast<char*>(data);
        op->buffer.len = static_cast<ULONG>(size);
        op->recv_done = std::forward<F>(done);
        iocp_op* raw = op.get();
        OVERLAPPED* overlapped = &raw->overlapped;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->pending[overlapped] = std::move(op);
        }
        DWORD received = 0;
        DWORD flags = 0;
        const int rc = ::WSARecv(state_->socket, &raw->buffer, 1,
                                 &received, &flags, overlapped, nullptr);
        if (rc == SOCKET_ERROR &&
            ::WSAGetLastError() != WSA_IO_PENDING) {
            std::unique_ptr<iocp_op> failed;
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                auto it = state_->pending.find(overlapped);
                if (it != state_->pending.end()) {
                    failed = std::move(it->second);
                    state_->pending.erase(it);
                }
            }
            if (failed) {
                failed->recv_done({parley::recv_status::error, 0});
            }
        }
    }

    void abort() {
        if (state_ && state_->socket != INVALID_SOCKET) {
            ::CancelIoEx(reinterpret_cast<HANDLE>(state_->socket),
                         nullptr);
            ::shutdown(state_->socket, SD_BOTH);
        }
    }

private:
    void stop() {
        if (!state_) return;
        abort();
        state_->stopping.store(true, std::memory_order_release);
        ::PostQueuedCompletionStatus(state_->port, 0, 0, nullptr);
        if (worker_.joinable()) {
            // The final completion resumes on the worker
            // thread and may destroy the transport there;
            // joining self would terminate the process.
            // Detaching is safe: the worker holds a state
            // reference and exits after draining.
            if (std::this_thread::get_id() == worker_.get_id()) {
                worker_.detach();
            } else {
                worker_.join();
            }
        }
        state_.reset();
    }

    std::shared_ptr<iocp_state> state_;
    std::thread worker_;
};

parley::task<parley::result<void>> run_server(iocp_transport transport) {
    auto ep = co_await parley::co_handshake<parley::dual_t<client_proto>>(
        std::move(transport));
    if (!ep) co_return ep.error_info();
    auto loop_ep = std::move(ep).value();
    bool quit = false;
    while (!quit) {
        auto m = co_await std::move(loop_ep).co_match(
            parley::handler<Query>(
                [&](auto&& qep) -> parley::task<parley::result<void>> {
                    auto req = co_await std::move(qep).co_recv();
                    if (!req) co_return req.error_info();
                    auto got = std::move(req).value();
                    std::printf("server: query %u\n", got.msg.n);
                    auto sent = co_await std::move(got.next).co_send(
                        Response{got.msg.n + 1});
                    if (!sent) co_return sent.error_info();
                    loop_ep = std::move(sent).value();
                    co_return parley::result<void>{};
                }),
            parley::handler<Quit>(
                [&](auto&&) -> parley::task<parley::result<void>> {
                    quit = true;
                    co_return parley::result<void>{};
                }));
        if (!m) co_return m.error_info();
    }
    co_return parley::result<void>{};
}

parley::task<parley::result<std::uint32_t>> run_client(
    iocp_transport transport) {
    auto ep = co_await parley::co_handshake<client_proto>(
        std::move(transport));
    if (!ep) co_return ep.error_info();
    auto step = co_await parley::co_flow(std::move(ep).value())
                    .select(Query{})
                    .send(Request{7})
                    .recv();
    if (!step) co_return step.error_info();
    auto got = std::move(step).value();
    std::printf("client: response %u\n", got.msg.n);
    auto done = co_await parley::co_flow(std::move(got.next))
                    .select(Quit{});
    if (!done) co_return done.error_info();
    co_return got.msg.n;
}

}  // namespace

template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};

int main() {
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;

    const SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) return 1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listener, reinterpret_cast<sockaddr*>(&addr),
               sizeof(addr)) == SOCKET_ERROR ||
        ::listen(listener, 1) == SOCKET_ERROR) {
        return 1;
    }
    int addr_len = sizeof(addr);
    if (::getsockname(listener, reinterpret_cast<sockaddr*>(&addr),
                      &addr_len) == SOCKET_ERROR) {
        return 1;
    }

    SOCKET accepted = INVALID_SOCKET;
    std::thread acceptor([&] {
        accepted = ::accept(listener, nullptr, nullptr);
    });

    const SOCKET client_socket =
        ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client_socket == INVALID_SOCKET) return 1;
    if (::connect(client_socket, reinterpret_cast<sockaddr*>(&addr),
                  sizeof(addr)) == SOCKET_ERROR) {
        return 1;
    }
    acceptor.join();
    ::closesocket(listener);
    if (accepted == INVALID_SOCKET) return 1;

    auto server_task = run_server(iocp_transport{accepted});
    server_task.start();
    auto client_result =
        parley::sync_wait(run_client(iocp_transport{client_socket}));
    if (!client_result || client_result.value() != 8) {
        std::printf("windows_iocp: client failed\n");
        return 1;
    }
    if (!server_task.done()) {
        std::printf("windows_iocp: server did not finish\n");
        return 1;
    }
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<void>> t)
            -> parley::task<parley::result<void>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    if (!server_result) {
        std::printf("windows_iocp: server failed: %s\n",
                    parley::to_string(server_result.error()));
        return 1;
    }
    std::printf("windows_iocp ok\n");
    ::WSACleanup();
    return 0;
}
