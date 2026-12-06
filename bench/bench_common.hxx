#pragma once

// Shared benchmark harness: timing statistics, payload
// helpers, the hand-rolled baseline (in-memory pipe and
// length-prefixed framing), the POSIX TCP transport, and
// the protocol/message types shared across sections.

#include <parley/parley.hxx>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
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

extern bool g_failed;

// Smoke mode (ctest): iteration counts and run counts
// are scaled down; verification still runs in full.
extern bool g_smoke;

inline std::size_t scaled_iters(std::size_t iters) {
    if (!g_smoke) return iters;
    const std::size_t scaled = iters / 1000;
    return scaled < 10 ? 10 : scaled;
}

inline int scaled_runs(int runs) { return g_smoke ? 1 : runs; }

// ------------------------------------------------------------------
// Timing harness
// ------------------------------------------------------------------

struct RunOutcome {
    double ns = 0.0;          // elapsed wall time of the timed region
    std::uint64_t checksum = 0;
    bool ok = false;
};

struct BenchResult {
    std::string name;
    std::size_t iters = 0;    // operations per run
    int runs = 0;
    double median_ns = 0.0;   // per operation
    double min_ns = 0.0;
    double max_ns = 0.0;
    double mean_ns = 0.0;
    double spread_pct = 0.0;  // (max - min) / median * 100
    std::uint64_t checksum = 0;
    bool ok = false;
};

inline void fill_stats(BenchResult& r, std::vector<double> per_op) {
    std::sort(per_op.begin(), per_op.end());
    const std::size_t n = per_op.size();
    r.median_ns = (n % 2 == 1) ? per_op[n / 2]
                               : 0.5 * (per_op[n / 2 - 1] + per_op[n / 2]);
    r.min_ns = per_op.front();
    r.max_ns = per_op.back();
    double sum = 0.0;
    for (double v : per_op) sum += v;
    r.mean_ns = sum / static_cast<double>(n);
    r.spread_pct = r.median_ns > 0.0
                       ? (r.max_ns - r.min_ns) / r.median_ns * 100.0
                       : 0.0;
}

// Runs `fn(iters)` `runs` times. Each call sets up its own
// session, warms up untimed, then times `iters` operations
// with std::chrono::steady_clock and returns the elapsed
// nanoseconds. The result carries the median per-operation
// time across runs plus the run spread.
inline BenchResult run_bench(const char* name, std::size_t iters, int runs,
                             const std::function<RunOutcome(std::size_t)>& fn) {
    iters = scaled_iters(iters);
    runs = scaled_runs(runs);
    BenchResult r;
    r.name = name;
    r.iters = iters;
    r.runs = runs;
    std::vector<double> per_op;
    per_op.reserve(static_cast<std::size_t>(runs));
    r.ok = true;
    for (int i = 0; i < runs; ++i) {
        RunOutcome o = fn(iters);
        if (!o.ok) {
            std::fprintf(stderr, "BENCH FAILURE: %s run %d\n", name, i);
            r.ok = false;
            return r;
        }
        per_op.push_back(o.ns / static_cast<double>(iters));
        r.checksum = o.checksum;
    }
    fill_stats(r, per_op);
    return r;
}

// Paired variant for parley-vs-baseline comparisons: the
// two implementations alternate run by run (order flipped
// each round) so slow VM load drift affects both sides
// equally instead of biasing whichever ran second.
inline std::pair<BenchResult, BenchResult> run_bench_pair(
    const char* name_a, const char* name_b, std::size_t iters, int runs,
    const std::function<RunOutcome(std::size_t)>& fn_a,
    const std::function<RunOutcome(std::size_t)>& fn_b) {
    iters = scaled_iters(iters);
    runs = scaled_runs(runs);
    BenchResult ra, rb;
    ra.name = name_a;
    rb.name = name_b;
    ra.iters = rb.iters = iters;
    ra.runs = rb.runs = runs;
    ra.ok = rb.ok = true;
    std::vector<double> pa, pb;
    pa.reserve(static_cast<std::size_t>(runs));
    pb.reserve(static_cast<std::size_t>(runs));
    auto run_one = [&](BenchResult& r, std::vector<double>& per_op,
                       const std::function<RunOutcome(std::size_t)>& fn,
                       int i) {
        RunOutcome o = fn(iters);
        if (!o.ok) {
            std::fprintf(stderr, "BENCH FAILURE: %s run %d\n",
                         r.name.c_str(), i);
            r.ok = false;
            return;
        }
        per_op.push_back(o.ns / static_cast<double>(iters));
        r.checksum = o.checksum;
    };
    for (int i = 0; i < runs; ++i) {
        if (i % 2 == 0) {
            run_one(ra, pa, fn_a, i);
            run_one(rb, pb, fn_b, i);
        } else {
            run_one(rb, pb, fn_b, i);
            run_one(ra, pa, fn_a, i);
        }
        if (!ra.ok || !rb.ok) return {ra, rb};
    }
    fill_stats(ra, pa);
    fill_stats(rb, pb);
    return {ra, rb};
}

// msgs_per_op converts operations to payload messages
// (a ping-pong round trip carries 2 messages).
inline void print_result(const BenchResult& r, double msgs_per_op,
                         const char* op_name) {
    if (!r.ok) g_failed = true;
    const double ops_s = r.median_ns > 0.0 ? 1e9 / r.median_ns : 0.0;
    const double msgs_s = ops_s * msgs_per_op;
    std::printf(
        "%-46s iters=%-8zu runs=%d median=%10.1f ns/%s  min=%10.1f  "
        "max=%10.1f  spread=%5.1f%%  %12.0f %s/s  %12.0f msg/s  "
        "checksum=%llu\n",
        r.name.c_str(), r.iters, r.runs, r.median_ns, op_name, r.min_ns,
        r.max_ns, r.spread_pct, ops_s, op_name, msgs_s,
        static_cast<unsigned long long>(r.checksum));
    std::printf(
        "CSV,%s,%zu,%d,%.2f,%.2f,%.2f,%.2f,%.1f,%.1f,%llu\n",
        r.name.c_str(), r.iters, r.runs, r.median_ns, r.min_ns, r.max_ns,
        r.spread_pct, ops_s, msgs_s,
        static_cast<unsigned long long>(r.checksum));
    std::fflush(stdout);
}

inline double now_ns() {
    return static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// ------------------------------------------------------------------
// Payloads and checksums
// ------------------------------------------------------------------
// Payload layout: first 8 bytes hold a little-endian
// sequence number, the remaining bytes a fixed pattern.
// Receivers verify the sequence number and fold every byte
// into a sum, so no measured work can be optimized away
// and parley/baseline checksums are directly comparable.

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

// Section entry points.
void bench_memory();
void bench_tcp();
void bench_mp();
void bench_handshake();
void bench_alloc();

extern std::uint64_t g_sink;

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
