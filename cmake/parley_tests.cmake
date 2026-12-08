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
    tests/alloc_hook.cxx
    tests/test_loop.cxx
    tests/test_global.cxx
    tests/test_local.cxx
    tests/test_projection.cxx
    tests/test_mp.cxx
    tests/test_property.cxx
    tests/test_subtyping.cxx
    tests/test_mp_subtyping.cxx
    tests/test_mp_handshake.cxx
    tests/test_handshake.cxx
    tests/test_hostile.cxx
)
if(NOT WIN32)
    target_sources(parley_tests PRIVATE
        tests/test_socket_hostile_sync.cxx)
endif()
# Async tests require C++20 coroutines.
if(CMAKE_CXX_STANDARD AND CMAKE_CXX_STANDARD GREATER_EQUAL 20)
    target_sources(parley_tests PRIVATE tests/test_async.cxx
        tests/test_async_handshake.cxx tests/test_async_hostile.cxx
        tests/test_async_mp.cxx tests/test_async_flow.cxx
        tests/test_async_mp_flow.cxx)
    if(NOT WIN32)
        target_sources(parley_tests PRIVATE
            tests/test_socket_hostile_async.cxx)
    endif()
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
        tests/test_subtyping.cxx tests/test_mp_subtyping.cxx
        tests/test_mp_handshake.cxx
        tests/test_handshake.cxx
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
    add_executable(parley_regressions ${PARLEY_REGRESSION_FILES}
        tests/alloc_hook.cxx)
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
    add_executable(parley_sim_tests tests/test_async_sim.cxx
        tests/test_async_sim_mp.cxx)
    target_link_libraries(parley_sim_tests PRIVATE parley
        simulnetx::simulnetx GTest::gtest_main Threads::Threads)
    parley_apply_warnings(parley_sim_tests BIGOBJ)
    if(MSVC)
        # Same MSVC parallel-codegen sensitivity as
        # the multiparty flow test TU; serialize
        # codegen for the sim test TU only.
        set_source_files_properties(
            tests/test_async_sim.cxx tests/test_async_sim_mp.cxx
            PROPERTIES COMPILE_OPTIONS "/cgthreads1")
    endif()
    gtest_discover_tests(parley_sim_tests)
endif()

# Compile-time budget tests: representative TUs must
# compile within pinned wall-time budgets (see
# tests/compile_budget/run_budget.cmake for the
# methodology and measured values).
if(PARLEY_COMPILE_BUDGET)
    function(parley_compile_budget_test name source budget)
        add_test(NAME compile_budget_${name}
            COMMAND ${CMAKE_COMMAND}
                -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_budget/${source}
                -DCOMPILER=${CMAKE_CXX_COMPILER}
                -DCOMPILER_ID=${CMAKE_CXX_COMPILER_ID}
                -DINCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/include
                -DBUDGET_SECONDS=${budget}
                -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/compile_budget_${name}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_budget/run_budget.cmake)
        file(MAKE_DIRECTORY
            ${CMAKE_CURRENT_BINARY_DIR}/compile_budget_${name})
    endfunction()
    parley_compile_budget_test(binary_protocol binary_protocol.cxx 6)
    parley_compile_budget_test(mp_projection mp_projection.cxx 6)
    parley_compile_budget_test(async_chain async_chain.cxx 8)
    parley_compile_budget_test(subtyping subtyping.cxx 5)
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
parley_compile_fail_test(projection_reordered_merge
    projection_reordered_merge.cxx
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
parley_compile_fail_test(predecessor_reordered
    predecessor_reordered.cxx
    "parley: protocols are subtypes but not wire-compatible")
parley_compile_fail_test(handshake_as_not_subtype
    handshake_as_not_subtype.cxx
    "parley: protocol is not a subtype: a select branch label")
parley_compile_fail_test(mp_subtype_select_width
    mp_subtype_select_width.cxx
    "parley: local protocol is not a subtype: a select branch label")
parley_compile_fail_test(mp_subtype_offer_width
    mp_subtype_offer_width.cxx
    "parley: local protocol is not a subtype: an offer branch")
parley_compile_fail_test(mp_subtype_recipients
    mp_subtype_recipients.cxx
    "parley: local protocol is not a subtype: the selection recipients differ")
parley_compile_fail_test(mp_subtype_payload
    mp_subtype_payload.cxx
    "parley: local protocol is not a subtype: message payload types")
parley_compile_fail_test(mp_subtype_role_mismatch
    mp_subtype_role_mismatch.cxx
    "parley: local protocol is not a subtype: the peer role differs")
parley_compile_fail_test(mp_subtype_head_mismatch
    mp_subtype_head_mismatch.cxx
    "parley: local protocol is not a subtype: operation mismatch")
parley_compile_fail_test(mp_subtype_var_mismatch
    mp_subtype_var_mismatch.cxx
    "parley: local protocol is not a subtype: recursion variables")
parley_compile_fail_test(mp_subtype_width
    mp_subtype_width.cxx
    "parley: multiparty protocols are not subtypes: the interaction mapping differs")
parley_compile_fail_test(mp_subtype_mapping
    mp_subtype_mapping.cxx
    "parley: multiparty protocols are not subtypes: the interaction mapping differs")
parley_compile_fail_test(mp_subtype_reorder_wire
    mp_subtype_reorder_wire.cxx
    "parley: local protocols are subtypes but not wire-compatible")
parley_compile_fail_test(mp_subtype_roles
    mp_subtype_roles.cxx
    "parley: multiparty protocols declare different roles lists")
parley_compile_fail_test(mp_subtype_choice_knowledge
    mp_subtype_choice_knowledge.cxx
    "parley: global choice is not projectable")
parley_compile_fail_test(mp_subtype_order_swap
    mp_subtype_order_swap.cxx
    "parley: local protocol is not a subtype: the peer role differs")
parley_compile_fail_test(mp_subtype_invalid_global
    mp_subtype_invalid_global.cxx
    "parley: multiparty subtyping requires global protocol types")
parley_compile_fail_test(mp_coerce_not_subtype
    mp_coerce_not_subtype.cxx
    "parley: multiparty protocols are not subtypes: the interaction mapping differs")
parley_compile_fail_test(mp_coerce_mid_session
    mp_coerce_mid_session.cxx
    "parley: coerce requires a session-start endpoint")
parley_compile_fail_test(mp_coerce_local_reorder
    mp_coerce_local_reorder.cxx
    "parley: local protocols are subtypes but not wire-compatible")
parley_compile_fail_test(mp_handshake_width_predecessor
    mp_handshake_width_predecessor.cxx
    "parley: multiparty protocols are not subtypes: the interaction mapping differs")
parley_compile_fail_test(mp_negotiated_no_predecessor
    mp_negotiated_no_predecessor.cxx
    "parley: mp_negotiated_handshake requires a global_predecessor declaration")
parley_compile_fail_test(negotiated_no_predecessor
    negotiated_no_predecessor.cxx
    "parley: negotiated_handshake requires a predecessor declaration")
parley_compile_fail_test(recv_at_offer
    recv_at_offer.cxx
    "parley: protocol expects offer here, not recv")
parley_compile_fail_test(match_missing_branch_in_loop
    match_missing_branch_in_loop.cxx
    "parley: offer handler missing")
parley_compile_fail_test(mp_handshake_invalid
    mp_handshake_invalid.cxx
    "parley: mp_handshake<G, Role> requires a projectable global protocol")

parley_compile_fail_test(send_at_select_head
    send_at_select_head.cxx "parley: protocol expects select here, not send")
parley_compile_fail_test(send_at_offer_head
    send_at_offer_head.cxx "parley: protocol expects offer here, not send")
parley_compile_fail_test(recv_at_select_head
    recv_at_select_head.cxx "parley: protocol expects select here, not recv")
parley_compile_fail_test(recv_at_offer_head
    recv_at_offer_head.cxx "parley: protocol expects offer here, not recv")
parley_compile_fail_test(select_at_offer_head
    select_at_offer_head.cxx "parley: protocol expects offer here, not select")
parley_compile_fail_test(offer_at_select_head
    offer_at_select_head.cxx "parley: protocol expects select here, not offer")
parley_compile_fail_test(recv_after_end
    recv_after_end.cxx "parley: protocol has ended; recv is not allowed here")
parley_compile_fail_test(select_after_end
    select_after_end.cxx "parley: protocol has ended; select is not allowed here")
parley_compile_fail_test(offer_after_end
    offer_after_end.cxx "parley: protocol has ended; offer is not allowed here")
parley_compile_fail_test(mp_send_to_at_recv_head
    mp_send_to_at_recv_head.cxx "parley: protocol expects recv_from here, not send_to")
parley_compile_fail_test(mp_send_to_at_select_head
    mp_send_to_at_select_head.cxx "parley: protocol expects select here, not send_to")
parley_compile_fail_test(mp_send_to_at_offer_head
    mp_send_to_at_offer_head.cxx "parley: protocol expects offer here, not send_to")
parley_compile_fail_test(mp_recv_from_at_send_head
    mp_recv_from_at_send_head.cxx "parley: protocol expects send_to here, not recv_from")
parley_compile_fail_test(mp_recv_from_at_select_head
    mp_recv_from_at_select_head.cxx "parley: protocol expects select here, not recv_from")
parley_compile_fail_test(mp_recv_from_at_offer_head
    mp_recv_from_at_offer_head.cxx "parley: protocol expects offer here, not recv_from")
parley_compile_fail_test(mp_select_at_send_head
    mp_select_at_send_head.cxx "parley: protocol expects send_to here, not select")
parley_compile_fail_test(mp_select_at_recv_head
    mp_select_at_recv_head.cxx "parley: protocol expects recv_from here, not select")
parley_compile_fail_test(mp_select_at_offer_head
    mp_select_at_offer_head.cxx "parley: protocol expects offer here, not select")
parley_compile_fail_test(mp_offer_at_send_head
    mp_offer_at_send_head.cxx "parley: protocol expects send_to here, not offer")
parley_compile_fail_test(mp_offer_at_recv_head
    mp_offer_at_recv_head.cxx "parley: protocol expects recv_from here, not offer")
parley_compile_fail_test(mp_offer_at_select_head
    mp_offer_at_select_head.cxx "parley: protocol expects select here, not offer")
parley_compile_fail_test(mp_recv_from_after_end
    mp_recv_from_after_end.cxx "parley: protocol has ended; recv_from is not allowed here")
parley_compile_fail_test(mp_select_after_end
    mp_select_after_end.cxx "parley: protocol has ended; select is not allowed here")
parley_compile_fail_test(mp_offer_after_end
    mp_offer_after_end.cxx "parley: protocol has ended; offer is not allowed here")
parley_compile_fail_test(mp_send_wrong_message_type
    mp_send_wrong_message_type.cxx "parley: wrong message type for send_to; the protocol's next send to this role carries a different type")
parley_compile_fail_test(endpoint_not_combinators
    endpoint_not_combinators.cxx "parley: endpoint protocol is not built from parley combinators")
parley_compile_fail_test(endpoint_var_unbound
    endpoint_var_unbound.cxx "parley: var<...> used outside its rec<...>")
parley_compile_fail_test(endpoint_duplicate_label
    endpoint_duplicate_label.cxx "parley: duplicate branch label in select/offer")
parley_compile_fail_test(endpoint_bad_transport
    endpoint_bad_transport.cxx "parley: transport must provide bool send_bytes")
parley_compile_fail_test(endpoint_bare_branch
    endpoint_bare_branch.cxx "parley: invalid protocol: branch<...> may only appear inside select/offer")
parley_compile_fail_test(endpoint_empty_select
    endpoint_empty_select.cxx "parley: select/offer must declare at least one branch")
parley_compile_fail_test(endpoint_empty_offer
    endpoint_empty_offer.cxx "parley: select/offer must declare at least one branch")
parley_compile_fail_test(mp_local_not_combinators
    mp_local_not_combinators.cxx "parley: local protocol is not built from parley local combinators")
parley_compile_fail_test(mp_lvar_unbound
    mp_lvar_unbound.cxx "parley: lvar<...> used outside its lrec<...>")
parley_compile_fail_test(mp_duplicate_llabel
    mp_duplicate_llabel.cxx "parley: duplicate branch label in lselect/loffer")
parley_compile_fail_test(mp_bare_lbranch
    mp_bare_lbranch.cxx "parley: invalid local protocol: lbranch<...> may only appear inside lselect/loffer")
parley_compile_fail_test(mp_empty_lselect
    mp_empty_lselect.cxx "parley: lselect/loffer must declare at least one branch")
parley_compile_fail_test(mp_empty_loffer
    mp_empty_loffer.cxx "parley: lselect/loffer must declare at least one branch")
parley_compile_fail_test(lseq_bad_element
    lseq_bad_element.cxx "parley: lseq element is not built from lsend/lrecv/lselect/loffer/lrec/lvar/lend")
parley_compile_fail_test(lrec_not_last
    lrec_not_last.cxx "parley: lrec/lvar may only appear last in lseq")
parley_compile_fail_test(lvar_not_last
    lvar_not_last.cxx "parley: lrec/lvar may only appear last in lseq")
parley_compile_fail_test(mp_bad_transport
    mp_bad_transport.cxx "parley: multiparty transport must provide bool send_to")
parley_compile_fail_test(gseq_bad_element
    gseq_bad_element.cxx "parley: gseq element is not built from gmsg/gchoice/grec/gvar/gend")
parley_compile_fail_test(grec_not_last
    grec_not_last.cxx "parley: grec/gvar may only appear last in gseq")
parley_compile_fail_test(gvar_not_last
    gvar_not_last.cxx "parley: grec/gvar may only appear last in gseq")
parley_compile_fail_test(roles_empty
    roles_empty.cxx "parley: roles list must not be empty")
parley_compile_fail_test(roles_duplicate
    roles_duplicate.cxx "parley: duplicate role in roles list")
parley_compile_fail_test(global_body_invalid
    global_body_invalid.cxx "parley: global protocol body is not built from gmsg/gchoice/grec/gvar/gend")
parley_compile_fail_test(gchoice_empty
    gchoice_empty.cxx "parley: gchoice must declare at least one branch")
parley_compile_fail_test(rec_not_last
    rec_not_last.cxx "parley: rec<...> must be the last element of seq<...>")
parley_compile_fail_test(var_not_last
    var_not_last.cxx "parley: var<...> must be the last element of seq<...>")
parley_compile_fail_test(payload_tag_missing
    payload_tag_missing.cxx "parley: no payload_tag for this payload type")
parley_compile_fail_test(label_id_missing
    label_id_missing.cxx "parley: no label_id for this branch label")
parley_compile_fail_test(label_id_duplicate
    label_id_duplicate.cxx "parley: duplicate label_id in this protocol")
parley_compile_fail_test(mp_label_id_missing
    mp_label_id_missing.cxx "parley: no label_id for this branch label")
parley_compile_fail_test(memcpy_codec_nontrivial
    memcpy_codec_nontrivial.cxx "parley: memcpy_codec requires a trivially copyable type")
parley_compile_fail_test(handshake_not_protocol
    handshake_not_protocol.cxx "parley: handshake<P> requires a protocol type")
parley_compile_fail_test(handshake_unbound_var
    handshake_unbound_var.cxx "parley: protocol has an unbound var")
parley_compile_fail_test(handshake_as_not_protocols
    handshake_as_not_protocols.cxx "parley: handshake_as<P, Q> requires protocol types")
parley_compile_fail_test(handshake_as_unbound_var
    handshake_as_unbound_var.cxx "parley: protocol has an unbound var")
parley_compile_fail_test(loop_body_wrong_endpoint
    loop_body_wrong_endpoint.cxx "parley: loop body must return loop_outcome<EP, R> with EP the endpoint type passed to loop()")
parley_compile_fail_test(loop_outcome_wrong_return
    loop_outcome_wrong_return.cxx "parley: loop body and loop match handlers must return again")
parley_compile_fail_test(match_handlers_disagree
    match_handlers_disagree.cxx "parley: offer handlers must all return the same type")
parley_compile_fail_test(result_not_copyable
    result_not_copyable.cxx "parley: result<T> is not copyable because T is not copyable")
parley_compile_fail_test(result_chain_changes_error_type
    result_chain_changes_error_type.cxx "parley: result combinator chain must keep parley::error as the error type")
parley_compile_fail_test(result_chain_changes_custom_error_type
    result_chain_changes_custom_error_type.cxx "parley: result combinator chain must keep the same custom error type")
parley_compile_fail_test(subtype_depth_exceeded
    subtype_depth_exceeded.cxx "parley: subtype check exceeded its depth budget")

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
    parley_compile_fail_test(async_endpoint_not_combinators
        async_endpoint_not_combinators.cxx "parley: endpoint protocol is not built from parley combinators")
    parley_compile_fail_test(async_endpoint_var_unbound
        async_endpoint_var_unbound.cxx "parley: var<...> used outside its rec<...>")
    parley_compile_fail_test(async_endpoint_duplicate_label
        async_endpoint_duplicate_label.cxx "parley: duplicate branch label in select/offer")
    parley_compile_fail_test(async_endpoint_bad_transport
        async_endpoint_bad_transport.cxx "parley: async transport must provide async_send")
    parley_compile_fail_test(async_endpoint_bare_branch
        async_endpoint_bare_branch.cxx "parley: invalid protocol: branch<...> may only appear inside select/offer")
    parley_compile_fail_test(async_endpoint_empty_select
        async_endpoint_empty_select.cxx "parley: select/offer must declare at least one branch")
    parley_compile_fail_test(async_mp_bad_transport
        async_mp_bad_transport.cxx "parley: async multiparty transport must provide async_send_to")
    parley_compile_fail_test(async_mp_local_not_combinators
        async_mp_local_not_combinators.cxx "parley: local protocol is not built from parley local combinators")
    parley_compile_fail_test(co_handshake_not_protocol
        co_handshake_not_protocol.cxx "parley: co_handshake<P> requires a protocol type")
    parley_compile_fail_test(co_handshake_unbound_var
        co_handshake_unbound_var.cxx "parley: protocol has an unbound var")
    parley_compile_fail_test(co_handshake_as_not_protocols
        co_handshake_as_not_protocols.cxx "parley: co_handshake_as<P, Q> requires protocol types")
    parley_compile_fail_test(async_match_handlers_disagree
        async_match_handlers_disagree.cxx "parley: offer handlers must all return the same type")
    parley_compile_fail_test(co_loop_body_wrong_endpoint
        co_loop_body_wrong_endpoint.cxx "parley: loop body must return loop_outcome<EP, R> with EP the endpoint type passed to co_loop()")
    parley_compile_fail_test(co_flow_recv_then_bad_continuation
        co_flow_recv_then_bad_continuation.cxx "parley: co_flow recv_then continuation must return")
    parley_compile_fail_test(co_mp_flow_recv_then_bad_continuation
        co_mp_flow_recv_then_bad_continuation.cxx "parley: co_mp_flow recv_then continuation must return")
endif()
