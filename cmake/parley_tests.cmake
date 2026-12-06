# Test targets: the unit suite, regression tests,
# deterministic chaos tests over simulnetx, and the
# compile-fail harness. Included when PARLEY_BUILD_TESTS
# is on.

include(FetchContent)
# DOWNLOAD_EXTRACT_TIMESTAMP requires CMake 3.24.
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    set(PARLEY_FETCHCONTENT_TIMESTAMP_ARG
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
else()
    set(PARLEY_FETCHCONTENT_TIMESTAMP_ARG "")
endif()
FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
    ${PARLEY_FETCHCONTENT_TIMESTAMP_ARG}
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

enable_testing()
find_package(Threads REQUIRED)

add_executable(parley_tests
    tests/test_protocol.cxx
    tests/test_endpoint.cxx
    tests/test_flow.cxx
    tests/test_codec.cxx
    tests/test_errors.cxx
    tests/test_alloc.cxx
    tests/test_loop.cxx
    tests/test_global.cxx
    tests/test_local.cxx
    tests/test_projection.cxx
    tests/test_mp.cxx
    tests/test_property.cxx
    tests/test_subtyping.cxx
    tests/test_handshake.cxx
    tests/test_hostile.cxx
)
# Async tests require C++20 coroutines.
if(CMAKE_CXX_STANDARD AND CMAKE_CXX_STANDARD GREATER_EQUAL 20)
    target_sources(parley_tests PRIVATE tests/test_async.cxx
        tests/test_async_handshake.cxx tests/test_async_hostile.cxx
        tests/test_async_mp.cxx tests/test_async_flow.cxx
        tests/test_async_mp_flow.cxx)
    if(MSVC)
        # MSVC 14.52 intermittently crashes (C1001)
        # in parallel backend codegen on the
        # multiparty flow test TU, whose
        # instantiations are the deepest in the
        # suite. Serialize codegen for that TU only.
        set_source_files_properties(
            tests/test_async_mp_flow.cxx
            PROPERTIES COMPILE_OPTIONS "/cgthreads1")
    endif()
endif()
target_link_libraries(parley_tests PRIVATE parley GTest::gtest_main
    Threads::Threads)
parley_apply_warnings(parley_tests BIGOBJ)
if(MSVC)
    # The subtyping test TU instantiates the subtype
    # check over many protocol pairs; serialize MSVC
    # codegen for it, as for the multiparty flow TU.
    set_source_files_properties(
        tests/test_subtyping.cxx tests/test_handshake.cxx
        tests/test_async_handshake.cxx tests/test_hostile.cxx
        PROPERTIES COMPILE_OPTIONS "/cgthreads1")
endif()
include(GoogleTest)
gtest_discover_tests(parley_tests)

# Regression tests: one file per bug, named
# NNN_Description.cxx (see tests/regressions/README.md).
file(GLOB PARLEY_REGRESSION_FILES LIST_DIRECTORIES false
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/regressions/*.cxx")
if(PARLEY_REGRESSION_FILES)
    add_executable(parley_regressions ${PARLEY_REGRESSION_FILES})
    target_link_libraries(parley_regressions PRIVATE parley
        GTest::gtest_main Threads::Threads)
    parley_apply_warnings(parley_regressions)
    gtest_discover_tests(parley_regressions)
endif()

# Deterministic chaos tests over simulnetx: seeded
# loss, reorder, and jitter against the async
# transport seam. Off by default; the library and
# the default test build do not depend on simulnetx.
if(PARLEY_BUILD_SIM_TESTS)
    if(NOT CMAKE_CXX_STANDARD OR CMAKE_CXX_STANDARD LESS 20)
        message(FATAL_ERROR
            "PARLEY_BUILD_SIM_TESTS requires C++20 "
            "(the sim tests exercise the async API); "
            "configure with -DCMAKE_CXX_STANDARD=20")
    endif()
    find_package(simulnetx 1.1.1 QUIET)
    if(NOT simulnetx_FOUND)
        FetchContent_Declare(simulnetx
            GIT_REPOSITORY
                https://github.com/Reim-developer/simulnetx.git
            GIT_TAG v1.1.1)
        FetchContent_MakeAvailable(simulnetx)
    endif()
    add_executable(parley_sim_tests tests/test_async_sim.cxx)
    target_link_libraries(parley_sim_tests PRIVATE parley
        simulnetx::simulnetx GTest::gtest_main Threads::Threads)
    parley_apply_warnings(parley_sim_tests BIGOBJ)
    if(MSVC)
        # Same MSVC parallel-codegen sensitivity as
        # the multiparty flow test TU; serialize
        # codegen for the sim test TU only.
        set_source_files_properties(
            tests/test_async_sim.cxx
            PROPERTIES COMPILE_OPTIONS "/cgthreads1")
    endif()
    gtest_discover_tests(parley_sim_tests)
endif()

# Compile-fail tests: each source must fail to compile,
# and the diagnostic must contain the expected substring.
# The harness compiles the source with the project
# compiler at the project's C++ standard.
function(parley_compile_fail_test name source expect)
    add_test(NAME compile_fail_${name}
        COMMAND ${CMAKE_COMMAND}
            -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_fail/${source}
            -DEXPECT=${expect}
            -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DCXX_STANDARD=${CMAKE_CXX_STANDARD}
            "-DGENERATOR=${CMAKE_GENERATOR}"
            "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
            -DINCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/include
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_fail/run_compile_fail.cmake)
endfunction()

parley_compile_fail_test(send_before_recv
    send_before_recv.cxx "parley: protocol expects recv here, not send")
parley_compile_fail_test(recv_before_send
    recv_before_send.cxx "parley: protocol expects send here, not recv")
parley_compile_fail_test(wrong_message_type
    wrong_message_type.cxx "parley: wrong message type for send")
parley_compile_fail_test(select_unknown_label
    select_unknown_label.cxx "parley: select label is not a branch")
parley_compile_fail_test(offer_missing_branch
    offer_missing_branch.cxx "parley: offer handler missing")
parley_compile_fail_test(use_after_end
    use_after_end.cxx "parley: protocol has ended")
parley_compile_fail_test(dual_mismatch
    dual_mismatch.cxx "parley: endpoints are not duals")
parley_compile_fail_test(unguarded_recursion
    unguarded_recursion.cxx "parley: unguarded recursion")
parley_compile_fail_test(long_double_send
    long_double_send.cxx
    "parley: no portable encoding for long double")
parley_compile_fail_test(no_codec_send
    no_codec_send.cxx
    "parley: no codec for message type")
parley_compile_fail_test(no_codec_recv
    no_codec_recv.cxx
    "parley: no codec for message type")
parley_compile_fail_test(handler_missing_branch
    handler_missing_branch.cxx
    "parley: offer handler missing")
parley_compile_fail_test(gmsg_self
    gmsg_self.cxx
    "parley: global message from a role to itself")
parley_compile_fail_test(role_not_in_list
    role_not_in_list.cxx
    "parley: role is not in the global protocol's roles list")
parley_compile_fail_test(gvar_unbound
    gvar_unbound.cxx
    "parley: gvar<...> used outside its grec<...>")
parley_compile_fail_test(duplicate_gbranch_label
    duplicate_gbranch_label.cxx
    "parley: duplicate branch label in global choice")
parley_compile_fail_test(selector_not_role
    selector_not_role.cxx
    "parley: choice selector is not a role in the roles list")
parley_compile_fail_test(unguarded_grec
    unguarded_grec.cxx
    "parley: unguarded recursion in global protocol")
parley_compile_fail_test(nonprojectable_choice
    nonprojectable_choice.cxx
    "parley: global choice is not projectable")
parley_compile_fail_test(mp_send_wrong_role
    mp_send_wrong_role.cxx
    "parley: protocol expects send to a different role here")
parley_compile_fail_test(mp_recv_wrong_role
    mp_recv_wrong_role.cxx
    "parley: protocol expects recv from a different role here")
parley_compile_fail_test(mp_select_unknown_label
    mp_select_unknown_label.cxx
    "parley: select label is not a branch of this protocol choice")
parley_compile_fail_test(mp_offer_missing_branch
    mp_offer_missing_branch.cxx
    "parley: offer handler missing")
parley_compile_fail_test(mp_send_after_end
    mp_send_after_end.cxx
    "parley: protocol has ended")
parley_compile_fail_test(mp_send_wrong_role_value
    mp_send_wrong_role_value.cxx
    "parley: protocol expects send to a different role here")
parley_compile_fail_test(loop_outcome_conflict
    loop_outcome_conflict.cxx
    "parley: loop outcome handlers disagree on the loop result type")
parley_compile_fail_test(flow_wrong_op
    flow_wrong_op.cxx "parley: protocol expects recv here, not send")
parley_compile_fail_test(flow_wrong_message_type
    flow_wrong_message_type.cxx
    "parley: wrong message type for send")
parley_compile_fail_test(flow_select_unknown_label
    flow_select_unknown_label.cxx
    "parley: select label is not a branch of this protocol choice")
parley_compile_fail_test(subtype_offer_missing_label
    subtype_offer_missing_label.cxx
    "parley: protocol is not a subtype: an offer branch")
parley_compile_fail_test(subtype_select_extra_label
    subtype_select_extra_label.cxx
    "parley: protocol is not a subtype: a select branch label")
parley_compile_fail_test(subtype_payload_mismatch
    subtype_payload_mismatch.cxx
    "parley: protocol is not a subtype: message payload types")
parley_compile_fail_test(subtype_recursion_mismatch
    subtype_recursion_mismatch.cxx
    "parley: protocol is not a subtype: operation mismatch")
parley_compile_fail_test(subtype_index_mismatch
    subtype_index_mismatch.cxx
    "parley: protocols are subtypes but not wire-compatible")
parley_compile_fail_test(predecessor_not_supertype
    predecessor_not_supertype.cxx
    "parley: protocol is not a subtype: an offer branch")
parley_compile_fail_test(handshake_as_not_subtype
    handshake_as_not_subtype.cxx
    "parley: protocol is not a subtype: a select branch label")

# The async header must reject C++17 with its
# requirement diagnostic, at any project standard.
add_test(NAME async_cxx17_guard
    COMMAND ${CMAKE_COMMAND}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_fail/async_requires_cxx20.cxx
        "-DEXPECT=parley: the async API requires C++20 coroutines"
        -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DCXX_STANDARD=17
        "-DGENERATOR=${CMAKE_GENERATOR}"
        "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        -DINCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/include
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_fail/run_compile_fail.cmake)

# Async compile-fail cases compile at the project
# standard; under C++17 the header guard would fire
# instead of the protocol diagnostic.
if(CMAKE_CXX_STANDARD AND CMAKE_CXX_STANDARD GREATER_EQUAL 20)
    parley_compile_fail_test(async_send_at_recv_head
        async_send_at_recv_head.cxx
        "parley: protocol expects recv here, not send")
    parley_compile_fail_test(async_send_wrong_message_type
        async_send_wrong_message_type.cxx
        "parley: wrong message type for send")
    parley_compile_fail_test(async_select_unknown_label
        async_select_unknown_label.cxx
        "parley: select label is not a branch")
    parley_compile_fail_test(async_mp_send_wrong_role
        async_mp_send_wrong_role.cxx
        "parley: protocol expects send to a different role here")
    parley_compile_fail_test(async_flow_send_at_recv_head
        async_flow_send_at_recv_head.cxx
        "parley: protocol expects recv here, not send")
    parley_compile_fail_test(async_flow_select_unknown_label
        async_flow_select_unknown_label.cxx
        "parley: select label is not a branch")
endif()
