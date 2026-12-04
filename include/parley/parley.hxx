#pragma once

// parley: session types for C++17.
//
// A communication protocol written once as a type; endpoints
// whose type is their protocol state; wrong message order,
// wrong message type, or an unhandled choice branch fails to
// compile. Transport is user-provided byte buffers; parley
// frames messages itself. See docs/api.md for the full API
// and docs/design.md for the protocol algebra.

#include <parley/codec.hxx>
#include <parley/endpoint.hxx>
#include <parley/loop.hxx>
#include <parley/protocol.hxx>
#include <parley/result.hxx>
#include <parley/framing.hxx>
#include <parley/memory_transport.hxx>
#include <parley/version.hxx>
