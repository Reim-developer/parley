#pragma once


// Async (coroutine) endpoints: the endpoint discipline of
// endpoint.hxx with operations as awaitables.
//
// This header requires C++20 coroutines. The rest of
// parley remains C++17; including this header under an
// older standard is a compile-time error naming the
// requirement.
//
// parley supplies no runtime and no executor. An async
// transport is any user type with:
//
//     void async_send(const std::uint8_t* data,
//                     std::size_t size, F&& done);
//     void async_recv(std::uint8_t* data, std::size_t size,
//                     F&& done);
//
// async_send writes all `size` bytes, then invokes
// done(true); on failure it invokes done(false) (an
// adapter over a partial-write API such as asio's
// async_write loops internally). async_recv reads up to
// `size` bytes, then invokes done(outcome) with a
// parley::recv_outcome: bytes (1..size bytes read),
// closed (the peer closed), or error (the transport
// failed). Partial reads are expected; parley loops
// until the frame is complete. would_block is not part
// of the async contract: a completion reporting it is a
// transport contract violation and fails the operation
// with error::transport_error.
//
// Every completion is invoked exactly once, on any
// thread, possibly synchronously inside async_send or
// async_recv. The buffers parley passes stay valid until
// the completion runs. A transport may also provide:
//
//     void abort();
//
// abort() abandons the pending operation: its completion
// still runs exactly once (with closed or an error).
// parley calls abort() when an operation is cancelled,
// when the transport provides it.
//
// A multiparty async transport addresses roles by index:
//
//     void async_send_to(std::size_t role,
//                        const std::uint8_t* data,
//                        std::size_t size, F&& done);
//     void async_recv_from(std::size_t role,
//                          std::uint8_t* data,
//                          std::size_t size, F&& done);
//
// with the same completion contract, and the same
// optional abort().
//
// Framing is identical to the synchronous endpoints:
// 4-byte little-endian length prefix, branch selections
// as branch-index frames. An async endpoint and a
// synchronous endpoint over compatible byte streams
// interoperate.
//
// Operations consume the endpoint and return the next
// state, as in the synchronous API:
//
//     auto sent = co_await std::move(ep).co_send(Ask{42});
//     if (!sent) { /* sent.error() */ }
//     auto got = co_await std::move(sent).value().co_recv();
//
// Every operation accepts an optional trailing
// cancellation_token. Cancelling fails the operation
// with error::cancelled and consumes the endpoint, as
// for other runtime failures. Using a consumed endpoint
// yields error::invalid_state.
//
// Lifetime: an operation's buffers and transport are
// held by shared operation state until the transport's
// completion runs, so a completion never touches freed
// memory and never resumes a destroyed coroutine frame.
// Destroying a task whose operation is still pending is
// permitted only when no completion can run concurrently
// with the destruction: cancel the operation first and
// destroy the task after the completion has run, or
// keep the task alive until the operation completes.
//
// parley::task<T> is a minimal lazy coroutine type
// provided for tests and examples. parley awaitables
// are plain standard awaitables and work inside
// coroutine types whose promise does not restrict
// co_await through await_transform, without
// parley::task. asio::awaitable restricts co_await to
// Asio async operations, so Asio integration is at the
// transport seam (see examples/async_asio_ping_pong.cxx).
//
// parley::co_flow and parley::co_mp_flow write
// sequential operations as one chain expression; see
// async_flow.hxx.

#include <parley/async_task.hxx>
#include <parley/async_cancellation.hxx>
#include <parley/async_core.hxx>
#include <parley/async_endpoint.hxx>
#include <parley/async_handshake.hxx>
#include <parley/async_flow.hxx>
#include <parley/async_loop.hxx>
#include <parley/async_mp_endpoint.hxx>
#include <parley/async_mp_handshake.hxx>
