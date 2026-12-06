// Hostile async peers and transports: lying byte
// counts, synchronous throws, out-of-range branch
// indices, truncated frames, handshake abuse, and
// cancellation after completion must all produce
// clean error values.

#include <parley/async.hxx>

#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct Msg {
    std::uint32_t n;
};
struct Yes {};
struct No {};

using recv_proto = parley::recv<Msg>;
using offer_proto =
    parley::offer<parley::branch<Yes, parley::recv<Msg>>,
                  parley::branch<No, parley::end>>;

}  // namespace

template <>
struct parley::codec<Msg> : parley::struct_codec<Msg, &Msg::n> {};

template <>
struct parley::payload_tag<Msg> : parley::field_tags<std::uint32_t> {};

namespace {

struct scripted_transport {
    std::vector<std::uint8_t> script;
    std::size_t pos = 0;
    std::size_t chunk = 0;
    std::vector<std::uint8_t> sent;

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size,
                    F&& done) {
        sent.insert(sent.end(), data, data + size);
        done(true);
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        if (pos >= script.size()) {
            done(parley::recv_outcome{parley::recv_status::closed, 0});
            return;
        }
        std::size_t take = std::min(size, script.size() - pos);
        if (chunk > 0 && take > chunk) take = chunk;
        std::memcpy(data, script.data() + pos, take);
        pos += take;
        done(parley::recv_outcome{parley::recv_status::bytes, take});
    }

    void abort() {}
};

// Reports more bytes than requested.
struct overcount_transport {
    template <class F>
    void async_send(const std::uint8_t*, std::size_t, F&& done) {
        done(true);
    }
    template <class F>
    void async_recv(std::uint8_t*, std::size_t size, F&& done) {
        done(parley::recv_outcome{parley::recv_status::bytes,
                                  size + 1});
    }
    void abort() {}
};

// Throws synchronously from both directions.
struct throwing_transport {
    template <class F>
    void async_send(const std::uint8_t*, std::size_t, F&&) {
        throw 7;
    }
    template <class F>
    void async_recv(std::uint8_t*, std::size_t, F&&) {
        throw 7;
    }
    void abort() {}
};

// Reports an out-of-range status value.
struct garbage_status_transport {
    template <class F>
    void async_send(const std::uint8_t*, std::size_t, F&& done) {
        done(true);
    }
    template <class F>
    void async_recv(std::uint8_t*, std::size_t, F&& done) {
        done(parley::recv_outcome{
            static_cast<parley::recv_status>(200), 0});
    }
    void abort() {}
};

std::vector<std::uint8_t> frame_of(
    const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out(4 + payload.size());
    parley::detail::store_le32(
        out.data(), static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(out.data() + 4, payload.data(), payload.size());
    }
    return out;
}

std::vector<std::uint8_t> index_frame(std::uint32_t index) {
    std::vector<std::uint8_t> payload(4);
    parley::detail::store_le32(payload.data(), index);
    return frame_of(payload);
}

parley::task<parley::error> recv_error(
    parley::async_endpoint<recv_proto, scripted_transport> ep) {
    auto r = co_await std::move(ep).co_recv();
    co_return r ? parley::error::ok : r.error();
}

}  // namespace


namespace {

TEST(AsyncHostile, OvercountOutcomeRejected) {
    auto run = [](parley::async_endpoint<recv_proto,
                                         overcount_transport> ep)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<recv_proto, overcount_transport>{
        overcount_transport{}});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::transport_error);
}

TEST(AsyncHostile, GarbageStatusRejected) {
    auto run = [](parley::async_endpoint<recv_proto,
                                         garbage_status_transport> ep)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<recv_proto, garbage_status_transport>{
        garbage_status_transport{}});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::transport_error);
}

TEST(AsyncHostile, ThrowingTransportBecomesTransportError) {
    auto run = [](parley::async_endpoint<recv_proto,
                                         throwing_transport> ep)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<recv_proto, throwing_transport>{
        throwing_transport{}});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::transport_error);

    auto send_run = [](parley::async_endpoint<parley::send<Msg>,
                                              throwing_transport> ep)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_send(Msg{1});
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<parley::send<Msg>, throwing_transport>{
        throwing_transport{}});
    EXPECT_EQ(parley::sync_wait(std::move(send_run)),
              parley::error::transport_error);
}

TEST(AsyncHostile, BranchIndexOutOfRange) {
    scripted_transport t;
    t.script = index_frame(99);
    auto run = [](parley::async_endpoint<offer_proto,
                                         scripted_transport> ep)
        -> parley::task<parley::result<void>> {
        auto r = co_await std::move(ep).co_offer();
        if (!r) co_return r.error_info();
        co_return parley::result<void>{};
    }(parley::async_endpoint<offer_proto, scripted_transport>{
        std::move(t)});
    auto r = parley::sync_wait(std::move(run));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_violation);
    EXPECT_EQ(r.error_info().expected, 2u);
    EXPECT_EQ(r.error_info().observed, 99u);
}

TEST(AsyncHostile, TruncatedFrame) {
    scripted_transport t;
    t.script = {0x08, 0x00, 0x00, 0x00, 0x01, 0x02};
    auto run = recv_error(
        parley::async_endpoint<recv_proto, scripted_transport>{
            std::move(t)});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::truncated_frame);
}

TEST(AsyncHostile, OversizedLengthPrefix) {
    scripted_transport t;
    t.script = {0xff, 0xff, 0xff, 0xff};
    auto run = recv_error(
        parley::async_endpoint<recv_proto, scripted_transport>{
            std::move(t)});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::frame_too_large);
}

TEST(AsyncHostile, CancelAfterCompletionIsHarmless) {
    parley::cancellation_source source;
    scripted_transport t;
    t.script = frame_of({4, 0, 0, 0, 5, 0, 0, 0});
    auto run = [](parley::async_endpoint<recv_proto,
                                         scripted_transport> ep,
                  parley::cancellation_token token)
        -> parley::task<parley::result<std::uint32_t>> {
        auto r = co_await std::move(ep).co_recv(token);
        if (!r) co_return r.error_info();
        co_return r.value().msg.n;
    }(parley::async_endpoint<recv_proto, scripted_transport>{
          std::move(t)},
      source.token());
    auto r = parley::sync_wait(std::move(run));
    ASSERT_TRUE(r);
    EXPECT_EQ(r.value(), 5u);
    // Cancelling after the operation completed must
    // not disturb the delivered result or the source.
    source.cancel();
    EXPECT_TRUE(source.token().cancelled());
}

TEST(AsyncHostile, ReuseAfterErrorIsInvalidState) {
    scripted_transport t;  // immediate close
    auto run = [](parley::async_endpoint<recv_proto,
                                         scripted_transport> ep)
        -> parley::task<parley::error> {
        auto r1 = co_await std::move(ep).co_recv();
        if (r1) co_return parley::error::ok;
        auto r2 = co_await std::move(ep).co_recv();
        co_return r2 ? parley::error::ok : r2.error();
    }(parley::async_endpoint<recv_proto, scripted_transport>{
        std::move(t)});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::invalid_state);
}

// ---- async handshake abuse ----

using hs_proto = parley::send<Msg>;

std::vector<std::uint8_t> hello_bytes(std::uint64_t fp) {
    parley::detail::hello h;
    h.version = 1;
    h.fingerprint = fp;
    const auto arr = parley::detail::encode_hello(h);
    return {arr.begin(), arr.end()};
}

std::uint64_t dual_fp() {
    return parley::protocol_fingerprint_v<parley::dual_t<hs_proto>>;
}

parley::task<parley::error> handshake_error(scripted_transport t) {
    auto r = co_await parley::co_handshake<hs_proto>(std::move(t));
    co_return r ? parley::error::ok : r.error();
}

TEST(AsyncHostileHandshake, BadMagic) {
    scripted_transport t;
    t.script = hello_bytes(dual_fp());
    t.script[1] = 'X';
    EXPECT_EQ(parley::sync_wait(handshake_error(std::move(t))),
              parley::error::protocol_mismatch);
}

TEST(AsyncHostileHandshake, HelloSplitAcrossPartialReads) {
    scripted_transport t;
    t.script = hello_bytes(dual_fp());
    t.chunk = 3;
    EXPECT_EQ(parley::sync_wait(handshake_error(std::move(t))),
              parley::error::ok);
}

TEST(AsyncHostileHandshake, HelloThenImmediateClose) {
    scripted_transport t;
    t.script = hello_bytes(dual_fp());
    t.script.resize(9);
    EXPECT_EQ(parley::sync_wait(handshake_error(std::move(t))),
              parley::error::truncated_frame);
}

TEST(AsyncHostileHandshake, SelfFingerprintIsNotDual) {
    scripted_transport t;
    t.script = hello_bytes(parley::protocol_fingerprint_v<hs_proto>);
    EXPECT_EQ(parley::sync_wait(handshake_error(std::move(t))),
              parley::error::protocol_mismatch);
}

}  // namespace
