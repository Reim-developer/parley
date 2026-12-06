cmake_minimum_required(VERSION 3.16)

project(parley
    VERSION 1.0.0
    DESCRIPTION "Session types for C++: protocols as types, checked at compile time"
    LANGUAGES CXX)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_options.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_warnings.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_sanitizers.cmake)

add_library(parley INTERFACE)
add_library(parley::parley ALIAS parley)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.23)
    # Header file set: carries the include directory
    # and the install rule for the headers. New public
    # headers must be added to this list; the pre-3.23
    # fallback below installs the whole include tree.
    target_sources(parley INTERFACE
        FILE_SET HEADERS
        BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
        FILES
            include/parley/async.hxx
            include/parley/async_cancellation.hxx
            include/parley/async_core.hxx
            include/parley/async_endpoint.hxx
            include/parley/async_flow.hxx
            include/parley/async_handshake.hxx
            include/parley/async_loop.hxx
            include/parley/async_mp_endpoint.hxx
            include/parley/async_mp_handshake.hxx
            include/parley/async_task.hxx
            include/parley/codec.hxx
            include/parley/endpoint.hxx
            include/parley/fingerprint.hxx
            include/parley/flow.hxx
            include/parley/framing.hxx
            include/parley/global.hxx
            include/parley/handshake.hxx
            include/parley/local.hxx
            include/parley/loop.hxx
            include/parley/match_machinery.hxx
            include/parley/memory_transport.hxx
            include/parley/mp_endpoint.hxx
            include/parley/mp_subtyping.hxx
            include/parley/mp_fingerprint.hxx
            include/parley/mp_handshake.hxx
            include/parley/mp_transport.hxx
            include/parley/outcome.hxx
            include/parley/parley.hxx
            include/parley/projection.hxx
            include/parley/protocol.hxx
            include/parley/result.hxx
            include/parley/subtyping.hxx
            include/parley/transport.hxx
            include/parley/version.hxx)
else()
    target_include_directories(parley INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
endif()
target_compile_features(parley INTERFACE cxx_std_17)

if(PARLEY_BUILD_TESTS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_tests.cmake)
endif()

if(PARLEY_FUZZING)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_fuzz.cmake)
endif()

if(PARLEY_BUILD_EXAMPLES)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_examples.cmake)
endif()

if(PARLEY_BUILD_BENCH)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_bench.cmake)
endif()

if(PARLEY_INSTALL)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_install.cmake)
endif()
