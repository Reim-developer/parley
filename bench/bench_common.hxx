#pragma once

// Shared benchmark support: payload helpers, the
// hand-rolled baseline (in-memory pipe and
// length-prefixed framing), the POSIX TCP transport,
// session drivers shared across benchmark cases, and
// the protocol/message types. Timing, warmup,
// repetitions, and statistics are Google Benchmark's;
// this header carries only what Google Benchmark does
// not provide: payload verification and the sessions
// being measured.

#include <parley/parley.hxx>

#include <benchmark/benchmark.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace bench {

// Verification failure: a measured round produced a
// wrong payload, a wrong sequence number, or a failed
// operation. Benchmarks abort rather than report
// numbers for incorrect work.
[[noreturn]] inline void bench_fail(const char* what) {
    std::fprintf(stderr, "BENCH VERIFICATION FAILURE: %s\n", what);
    std::fflush(stderr);
    std::abort();
}

inline void require(bool ok, const char* what) {
    if (!ok) bench_fail(what);
}

// ------------------------------------------------------------------
// Payloads and checksums
// ------------------------------------------------------------------
// Payload layout: first 8 bytes hold a little-endian
// sequence number, the remaining bytes a fixed pattern.
// Receivers verify the sequence number and fold every
// byte into a sum, so no measured work can be optimized
// away and parley/baseline checksums are directly
// comparable.

inline std::string make_payload(std::size_t size) {
    std::string p(size, '\0');
    for (std::size_t j = 8; j < size; ++j) {
        p[j] = static_cast<char>((j * 31 + 7) & 0xff);
    }
    return p;
}

inline void set_seq(std::string& p, std::uint64_t seq) {
    std::memcpy(p.data(), &seq, 8);
}

inline void set_seq(std::uint8_t* p, std::uint64_t seq) {
    std::memcpy(p, &seq, 8);
}

inline std::uint64_t get_seq(const std::uint8_t* p) {
    std::uint64_t v = 0;
    std::memcpy(&v, p, 8);
    return v;
}

inline std::uint64_t get_seq(const std::string& p) {
    return get_seq(reinterpret_cast<const std::uint8_t*>(p.data()));
}

// Sum of all bytes with four accumulators (vectorizable).
inline std::uint64_t sum_bytes(const std::uint8_t* p, std::size_t n) {
    std::uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        a0 += p[i];
        a1 += p[i + 1];
        a2 += p[i + 2];
        a3 += p[i + 3];
    }
    for (; i < n; ++i) a0 += p[i];
    return a0 + a1 + a2 + a3;
}

inline std::uint64_t sum_bytes(const std::string& p) {
    return sum_bytes(reinterpret_cast<const std::uint8_t*>(p.data()),
                     p.size());
}

// ------------------------------------------------------------------
// Hand-rolled baseline: in-memory byte pipe + framing
// ------------------------------------------------------------------
// The pipe replicates the structure of parley's
// memory_transport (one mutex, one condition variable, a
// reusable byte queue per direction, notify_all on push)
// so transport cost is matched; the framing is the same
// 4-byte little-endian length prefix written in one call.
// No parley types are used on the baseline path.

struct ByteQueue {
    std::vector<std::uint8_t> buf;
    std::size_t head = 0;
    std::size_t tail = 0;

    bool empty() const { return head == tail; }
    std::size_t size() const { return tail - head; }

    void push(const std::uint8_t* data, std::size_t n) {
        if (tail + n > buf.size()) {
            const std::size_t live = size();
            if (live + n <= buf.size()) {
                if (live > 0) std::memmove(buf.data(), buf.data() + head, live);
            } else {
                std::size_t cap = buf.empty() ? 256 : buf.size() * 2;
                while (cap < live + n) cap *= 2;
                std::vector<std::uint8_t> next(cap);
                if (live > 0) std::memcpy(next.data(), buf.data() + head, live);
                buf.swap(next);
            }
            head = 0;
            tail = live;
        }
        if (n > 0) std::memcpy(buf.data() + tail, data, n);
        tail += n;
    }

    std::size_t pop(std::uint8_t* out, std::size_t n) {
        const std::size_t avail = size();
        const std::size_t take = n < avail ? n : avail;
        if (take > 0) std::memcpy(out, buf.data() + head, take);
        head += take;
        if (head == tail) {
            head = 0;
            tail = 0;
        }
        return take;
    }
};

struct PipeState {
    std::mutex mutex;
    std::condition_variable cv;
    ByteQueue inbox[2];
    bool closed[2] = {false, false};
};

class PipeEnd {
public:
    PipeEnd() = default;
    PipeEnd(const PipeEnd&) = delete;
    PipeEnd& operator=(const PipeEnd&) = delete;
    PipeEnd(PipeEnd&& o) noexcept : state_(std::move(o.state_)), side_(o.side_) {}
    PipeEnd& operator=(PipeEnd&& o) noexcept {
        if (this != &o) {
            close();
            state_ = std::move(o.state_);
            side_ = o.side_;
        }
        return *this;
    }
    ~PipeEnd() { close(); }

    bool write_all(const std::uint8_t* data, std::size_t size) {
        if (!state_) return false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->closed[side_]) return false;
            state_->inbox[1 - side_].push(data, size);
        }
        state_->cv.notify_all();
        return true;
    }

    // Blocking read of up to `size` bytes; 0 means closed.
    std::size_t read_some(std::uint8_t* data, std::size_t size) {
        if (!state_ || size == 0) return 0;
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->cv.wait(lock, [&] {
            return !state_->inbox[side_].empty() || state_->closed[1 - side_];
        });
        return state_->inbox[side_].pop(data, size);
    }

    bool read_exact(std::uint8_t* data, std::size_t size) {
        std::size_t got = 0;
        while (got < size) {
            const std::size_t n = read_some(data + got, size - got);
            if (n == 0) return false;
            got += n;
        }
        return true;
    }

    void close() {
        if (!state_) return;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->closed[side_] = true;
        }
        state_->cv.notify_all();
    }

private:
    PipeEnd(std::shared_ptr<PipeState> s, int side)
        : state_(std::move(s)), side_(side) {}
    std::shared_ptr<PipeState> state_;
    int side_ = 0;
    friend std::pair<PipeEnd, PipeEnd> make_pipe_pair();
};

inline std::pair<PipeEnd, PipeEnd> make_pipe_pair() {
    auto s = std::make_shared<PipeState>();
    return {PipeEnd(s, 0), PipeEnd(s, 1)};
}

// Baseline framing over any stream with write_all/read_exact.
inline void store_le32(std::uint8_t out[4], std::uint32_t v) {
    out[0] = static_cast<std::uint8_t>(v & 0xff);
    out[1] = static_cast<std::uint8_t>((v >> 8) & 0xff);
    out[2] = static_cast<std::uint8_t>((v >> 16) & 0xff);
    out[3] = static_cast<std::uint8_t>((v >> 24) & 0xff);
}

inline std::uint32_t load_le32(const std::uint8_t in[4]) {
    return static_cast<std::uint32_t>(in[0]) |
           (static_cast<std::uint32_t>(in[1]) << 8) |
           (static_cast<std::uint32_t>(in[2]) << 16) |
           (static_cast<std::uint32_t>(in[3]) << 24);
}

template <class Stream>
bool write_frame(Stream& s, std::vector<std::uint8_t>& scratch,
                 const std::uint8_t* payload, std::size_t size) {
    scratch.resize(4 + size);
    store_le32(scratch.data(), static_cast<std::uint32_t>(size));
    if (size > 0) std::memcpy(scratch.data() + 4, payload, size);
    return s.write_all(scratch.data(), scratch.size());
}

template <class Stream>
bool read_frame(Stream& s, std::vector<std::uint8_t>& out) {
    std::uint8_t header[4];
    if (!s.read_exact(header, 4)) return false;
    const std::uint32_t len = load_le32(header);
    if (len > 16u * 1024u * 1024u) return false;
    out.resize(len);
    if (len > 0 && !s.read_exact(out.data(), len)) return false;
    return true;
}

#ifndef _WIN32

// ------------------------------------------------------------------
// POSIX TCP: parley transport + baseline socket stream
// ------------------------------------------------------------------

inline void set_tcp_nodelay(int fd) {
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

class tcp_transport {
public:
    explicit tcp_transport(int fd) : fd_(fd) { set_tcp_nodelay(fd_); }
    tcp_transport(const tcp_transport&) = delete;
    tcp_transport& operator=(const tcp_transport&) = delete;
    tcp_transport(tcp_transport&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
    tcp_transport& operator=(tcp_transport&& o) noexcept {
        if (this != &o) {
            close_fd();
            fd_ = o.fd_;
            o.fd_ = -1;
        }
        return *this;
    }
    ~tcp_transport() { close_fd(); }

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        std::size_t sent = 0;
        while (sent < size) {
            const ssize_t n = ::send(fd_, data + sent, size - sent, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    parley::recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        for (;;) {
            const ssize_t n = ::recv(fd_, data, size, 0);
            if (n > 0) return {parley::recv_status::bytes, static_cast<std::size_t>(n)};
            if (n == 0) return {parley::recv_status::closed, 0};
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return {parley::recv_status::would_block, 0};
            return {parley::recv_status::error, 0};
        }
    }

private:
    void close_fd() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }
    int fd_;
};

struct SocketStream {
    int fd = -1;
    bool write_all(const std::uint8_t* data, std::size_t size) {
        std::size_t sent = 0;
        while (sent < size) {
            const ssize_t n = ::send(fd, data + sent, size - sent, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }
    bool read_exact(std::uint8_t* data, std::size_t size) {
        std::size_t got = 0;
        while (got < size) {
            const ssize_t n = ::recv(fd, data + got, size - got, 0);
            if (n > 0) {
                got += static_cast<std::size_t>(n);
                continue;
            }
            if (n == 0) return false;
            if (errno == EINTR) continue;
            return false;
        }
        return true;
    }
};

inline int listen_socket(std::uint16_t& bound_port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(0);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        ::listen(fd, 4) < 0) {
        ::close(fd);
        return -1;
    }
    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) < 0) {
        ::close(fd);
        return -1;
    }
    bound_port = ntohs(bound.sin_port);
    return fd;
}

inline int connect_socket(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return -1;
    }
    set_tcp_nodelay(fd);
    return fd;
}

#endif  // _WIN32

// ------------------------------------------------------------------
// Shared protocols and messages
// ------------------------------------------------------------------

struct Loop {};
struct M {
    std::uint32_t n = 0;
};

// String ping-pong: payload size equals the string length,
// so wire payloads are exactly 8 / 256 / 4096 bytes.
using str_proto = parley::rec<
    Loop, parley::seq<parley::send<std::string>,
                      parley::recv<std::string>, parley::var<Loop>>>;

// Fixed-size ping-pong (4-byte field, 8-byte wire payload
// after struct_codec field framing).
using fixed_proto = parley::rec<
    Loop, parley::seq<parley::send<M>, parley::recv<M>, parley::var<Loop>>>;

// Multiparty auth/query/log cycle (3 roles).
struct Client {};
struct Server {};
struct Logger {};
struct Query {};
struct Quit {};
struct Auth {
    std::uint32_t token = 0;
};
struct Welcome {
    std::uint32_t session = 0;
};
struct Request {
    std::uint32_t seq = 0;
};
struct Response {
    std::uint32_t seq = 0;
};
struct LogEntry {
    std::uint32_t seq = 0;
};
struct Bye {
    std::uint32_t queries = 0;
};

using auth_log = parley::global<
    parley::roles<Client, Server, Logger>,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          Request>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>,
                                             parley::gmsg<Server, Client,
                                                          Response>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          Bye>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>>>>>>>;

// Allocation counter (defined in bench_alloc.cxx).
std::atomic<std::size_t>& alloc_count();
std::atomic<std::size_t>& alloc_bytes();
inline void alloc_reset() {
    alloc_count().store(0, std::memory_order_relaxed);
    alloc_bytes().store(0, std::memory_order_relaxed);
}

// ------------------------------------------------------------------
// Lockstep ping-pong sessions (single thread)
// ------------------------------------------------------------------
// One round is one round trip (2 payload messages). Both
// endpoints live on the calling thread; the in-memory
// queues always hold the bytes before the matching
// receive, so nothing blocks. round() verifies payload
// size and sequence on both receives and folds every
// byte into `sink` when `accumulate` is set.

using str_a = parley::endpoint<str_proto, parley::memory_transport>;
using str_b =
    parley::endpoint<parley::dual_t<str_proto>, parley::memory_transport>;

struct ParleyLockstepSession {
    std::optional<str_a> a;
    std::optional<str_b> b;
    std::string payload;
    std::uint64_t seq = 0;

    explicit ParleyLockstepSession(std::size_t size)
        : payload(make_payload(size)) {
        auto pair = parley::make_pair<str_proto>();
        a.emplace(std::move(pair.first));
        b.emplace(std::move(pair.second));
    }

    bool round(std::uint64_t& sink, bool accumulate) {
        const std::uint64_t s = seq++;
        set_seq(payload, s);
        auto a1 = std::move(*a).send(payload);
        if (!a1) return false;
        auto b1 = std::move(*b).recv();
        if (!b1) return false;
        auto got_b = std::move(b1).value();
        if (got_b.msg.size() != payload.size() || get_seq(got_b.msg) != s)
            return false;
        if (accumulate) sink += sum_bytes(got_b.msg);
        auto b_next = std::move(got_b.next);
        auto b2 = std::move(b_next).send(got_b.msg);
        if (!b2) return false;
        auto a2 = std::move(a1).value().recv();
        if (!a2) return false;
        auto got_a = std::move(a2).value();
        if (got_a.msg.size() != payload.size() || get_seq(got_a.msg) != s)
            return false;
        if (accumulate) sink += sum_bytes(got_a.msg);
        a.emplace(std::move(got_a.next));
        b.emplace(std::move(b2).value());
        return true;
    }

    bool warmup(std::size_t rounds) {
        std::uint64_t sink = 0;
        for (std::size_t i = 0; i < rounds; ++i)
            if (!round(sink, false)) return false;
        return true;
    }
};

using fixed_a = parley::endpoint<fixed_proto, parley::memory_transport>;
using fixed_b =
    parley::endpoint<parley::dual_t<fixed_proto>, parley::memory_transport>;

struct FixedLockstepSession {
    std::optional<fixed_a> a;
    std::optional<fixed_b> b;
    std::uint32_t seq = 0;

    FixedLockstepSession() {
        auto pair = parley::make_pair<fixed_proto>();
        a.emplace(std::move(pair.first));
        b.emplace(std::move(pair.second));
    }

    bool round(std::uint64_t& sink, bool accumulate) {
        const std::uint32_t s = seq++;
        auto a1 = std::move(*a).send(M{s});
        if (!a1) return false;
        auto b1 = std::move(*b).recv();
        if (!b1) return false;
        auto got_b = std::move(b1).value();
        if (got_b.msg.n != s) return false;
        if (accumulate) sink += got_b.msg.n;
        auto b_next = std::move(got_b.next);
        auto b2 = std::move(b_next).send(M{s});
        if (!b2) return false;
        auto a2 = std::move(a1).value().recv();
        if (!a2) return false;
        auto got_a = std::move(a2).value();
        if (got_a.msg.n != s) return false;
        if (accumulate) sink += got_a.msg.n;
        a.emplace(std::move(got_a.next));
        b.emplace(std::move(b2).value());
        return true;
    }

    bool warmup(std::size_t rounds) {
        std::uint64_t sink = 0;
        for (std::size_t i = 0; i < rounds; ++i)
            if (!round(sink, false)) return false;
        return true;
    }
};

struct BaselineLockstepSession {
    PipeEnd client;
    PipeEnd server;
    std::vector<std::uint8_t> payload;
    std::vector<std::uint8_t> frame, recv_s, recv_c;
    std::uint64_t seq = 0;

    explicit BaselineLockstepSession(std::size_t size) : payload(size) {
        auto pair = make_pipe_pair();
        client = std::move(pair.first);
        server = std::move(pair.second);
        for (std::size_t j = 8; j < size; ++j)
            payload[j] = static_cast<std::uint8_t>((j * 31 + 7) & 0xff);
    }

    bool round(std::uint64_t& sink, bool accumulate) {
        const std::uint64_t s = seq++;
        set_seq(payload.data(), s);
        if (!write_frame(client, frame, payload.data(), payload.size()))
            return false;
        if (!read_frame(server, recv_s)) return false;
        if (recv_s.size() != payload.size() || get_seq(recv_s.data()) != s)
            return false;
        if (accumulate) sink += sum_bytes(recv_s.data(), recv_s.size());
        if (!write_frame(server, frame, recv_s.data(), recv_s.size()))
            return false;
        if (!read_frame(client, recv_c)) return false;
        if (recv_c.size() != payload.size() || get_seq(recv_c.data()) != s)
            return false;
        if (accumulate) sink += sum_bytes(recv_c.data(), recv_c.size());
        return true;
    }

    bool warmup(std::size_t rounds) {
        std::uint64_t sink = 0;
        for (std::size_t i = 0; i < rounds; ++i)
            if (!round(sink, false)) return false;
        return true;
    }
};

// ------------------------------------------------------------------
// Multiparty sessions (defined in bench_mp.cxx)
// ------------------------------------------------------------------
// One cycle is select(Query) + Request + LogEntry +
// Response (3 payload messages, 5 frames). cycle()
// verifies the response sequence and folds it into
// `sink` when `accumulate` is set; the peer roles
// verify every sequence they receive. finish() runs
// the Quit sequence, joins any peer threads, and
// verifies the served/entry counts.

class MpThreadedSession {
public:
    MpThreadedSession();
    ~MpThreadedSession();
    MpThreadedSession(const MpThreadedSession&) = delete;
    MpThreadedSession& operator=(const MpThreadedSession&) = delete;

    bool warmup(std::size_t cycles);
    bool cycle(std::uint64_t& sink, bool accumulate);
    bool finish();
    std::uint64_t peer_sink() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class MpLockstepSession {
public:
    MpLockstepSession();
    ~MpLockstepSession();
    MpLockstepSession(const MpLockstepSession&) = delete;
    MpLockstepSession& operator=(const MpLockstepSession&) = delete;

    bool warmup(std::size_t cycles);
    bool cycle(std::uint64_t& sink, bool accumulate);
    bool finish();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Verification pass entry points (one per section file).
// Each runs fixed round counts with full payload
// verification and aborts on any mismatch; parley and
// baseline checksums must agree where both exist.
void verify_pingpong();
void verify_mp();
void verify_handshake();
void verify_alloc();

}  // namespace bench

template <>
struct parley::codec<bench::M> : parley::struct_codec<bench::M, &bench::M::n> {};
template <>
struct parley::payload_tag<bench::M> : parley::field_tags<std::uint32_t> {};

template <>
struct parley::codec<bench::Auth>
    : parley::struct_codec<bench::Auth, &bench::Auth::token> {};
template <>
struct parley::codec<bench::Welcome>
    : parley::struct_codec<bench::Welcome, &bench::Welcome::session> {};
template <>
struct parley::codec<bench::Request>
    : parley::struct_codec<bench::Request, &bench::Request::seq> {};
template <>
struct parley::codec<bench::Response>
    : parley::struct_codec<bench::Response, &bench::Response::seq> {};
template <>
struct parley::codec<bench::LogEntry>
    : parley::struct_codec<bench::LogEntry, &bench::LogEntry::seq> {};
template <>
struct parley::codec<bench::Bye>
    : parley::struct_codec<bench::Bye, &bench::Bye::queries> {};

template <>
struct parley::payload_tag<bench::Auth> : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<bench::Welcome>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<bench::Request>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<bench::Response>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<bench::LogEntry>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<bench::Bye> : parley::field_tags<std::uint32_t> {};

template <>
struct parley::label_id<bench::Query>
    : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<bench::Quit>
    : std::integral_constant<std::uint64_t, 2> {};
