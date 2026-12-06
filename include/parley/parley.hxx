#pragma once

// parley: session types for C++17.
//
// A communication protocol written once as a type; endpoints
// whose type is their protocol state; wrong message order,
// wrong message type, or an unhandled choice branch fails to
// compile. Transport is user-provided byte buffers; parley
// frames messages itself. Multiparty protocols project a
// global protocol to one local protocol per role. See
// docs/api.md for the full API.

#include <parley/codec.hxx>
#include <parley/endpoint.hxx>
#include <parley/loop.hxx>
#include <parley/outcome.hxx>
#include <parley/protocol.hxx>
#include <parley/subtyping.hxx>
#include <parley/fingerprint.hxx>
#include <parley/handshake.hxx>
#include <parley/result.hxx>
#include <parley/flow.hxx>
#include <parley/framing.hxx>
#include <parley/global.hxx>
#include <parley/local.hxx>
#include <parley/memory_transport.hxx>
#include <parley/mp_endpoint.hxx>
#include <parley/mp_subtyping.hxx>
#include <parley/mp_fingerprint.hxx>
#include <parley/mp_handshake.hxx>
#include <parley/mp_transport.hxx>
#include <parley/projection.hxx>
#include <parley/version.hxx>
#if (defined(__cpp_coroutines) && __cpp_coroutines >= 201902L) || \
    __cplusplus >= 202002L || \
    (defined(_MSVC_LANG) && _MSVC_LANG >= 202002L)
#include <parley/async.hxx>
#endif
