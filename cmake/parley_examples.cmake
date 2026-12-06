# Example programs. Included when PARLEY_BUILD_EXAMPLES
# is on. Examples register as tests when
# PARLEY_BUILD_TESTS is also on.

find_package(Threads REQUIRED)
set(PARLEY_EXAMPLE_LIST auth_query ping_pong file_transfer order_protocol mp_auth_log mp_trade mp_two_phase flow_tour protocol_evolution)
# The POSIX sockets example needs a POSIX platform;
# the IOCP example needs Windows and C++20 coroutines.
if(NOT WIN32)
    list(APPEND PARLEY_EXAMPLE_LIST posix_sockets)
endif()
if(WIN32 AND CMAKE_CXX_STANDARD AND CMAKE_CXX_STANDARD GREATER_EQUAL 20)
    list(APPEND PARLEY_EXAMPLE_LIST windows_iocp)
endif()
# Async examples require C++20 coroutines.
if(CMAKE_CXX_STANDARD AND CMAKE_CXX_STANDARD GREATER_EQUAL 20)
    list(APPEND PARLEY_EXAMPLE_LIST async_ping_pong async_file_transfer)
endif()
foreach(PARLEY_EXAMPLE ${PARLEY_EXAMPLE_LIST})
    add_executable(parley_example_${PARLEY_EXAMPLE}
        examples/${PARLEY_EXAMPLE}.cxx)
    target_link_libraries(parley_example_${PARLEY_EXAMPLE}
        PRIVATE parley Threads::Threads)
    if(PARLEY_EXAMPLE STREQUAL "windows_iocp")
        target_link_libraries(parley_example_${PARLEY_EXAMPLE}
            PRIVATE ws2_32)
        target_compile_definitions(parley_example_${PARLEY_EXAMPLE}
            PRIVATE _WIN32_WINNT=0x0601)
    endif()
    parley_apply_warnings(parley_example_${PARLEY_EXAMPLE})
    if(PARLEY_BUILD_TESTS)
        add_test(NAME example_${PARLEY_EXAMPLE}
            COMMAND parley_example_${PARLEY_EXAMPLE})
    endif()
endforeach()

# The key-value service example: a multi-file
# application (server, client, self-test) over POSIX
# TCP. The self-test runs scripted scenarios on
# loopback, including a v1 client against the v2
# server through negotiated-generation dispatch.
if(NOT WIN32)
    foreach(KV_PROGRAM kv_server kv_client kv_selftest)
        add_executable(parley_example_${KV_PROGRAM}
            examples/kv_service/src/${KV_PROGRAM}.cxx)
        target_include_directories(parley_example_${KV_PROGRAM}
            PRIVATE examples/kv_service/include)
        target_link_libraries(parley_example_${KV_PROGRAM}
            PRIVATE parley Threads::Threads)
        parley_apply_warnings(parley_example_${KV_PROGRAM})
    endforeach()
    if(PARLEY_BUILD_TESTS)
        add_test(NAME example_kv_selftest
            COMMAND parley_example_kv_selftest)
        set_tests_properties(example_kv_selftest
            PROPERTIES TIMEOUT 120)
    endif()
endif()

# The Asio adapter example fetches standalone Asio
# and is off by default, so the library and the other
# examples build without it.
option(PARLEY_BUILD_ASIO_EXAMPLE
    "Build the Asio adapter example (fetches standalone Asio)" OFF)
if(PARLEY_BUILD_ASIO_EXAMPLE AND CMAKE_CXX_STANDARD AND
   CMAKE_CXX_STANDARD GREATER_EQUAL 20)
    include(FetchContent)
    FetchContent_Declare(asio
        URL https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-32-0.tar.gz)
    FetchContent_MakeAvailable(asio)
    add_executable(parley_example_async_asio_ping_pong
        examples/async_asio_ping_pong.cxx)
    target_link_libraries(parley_example_async_asio_ping_pong
        PRIVATE parley Threads::Threads)
    target_include_directories(parley_example_async_asio_ping_pong
        PRIVATE ${asio_SOURCE_DIR}/asio/include)
    target_compile_definitions(parley_example_async_asio_ping_pong
        PRIVATE ASIO_STANDALONE)
    if(WIN32)
        target_compile_definitions(
            parley_example_async_asio_ping_pong
            PRIVATE _WIN32_WINNT=0x0601)
        target_link_libraries(parley_example_async_asio_ping_pong
            PRIVATE ws2_32 mswsock)
    endif()
    parley_apply_warnings(parley_example_async_asio_ping_pong)
    if(PARLEY_BUILD_TESTS)
        add_test(NAME example_async_asio_ping_pong
            COMMAND parley_example_async_asio_ping_pong)
    endif()
endif()
