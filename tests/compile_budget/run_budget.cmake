# Compile-time budget check for one representative
# translation unit.
#
# Methodology: compile the TU to an object file at
# -O0 three times with the project compiler and take
# the minimum elapsed wall time (the minimum filters
# scheduler noise; the median of the same runs is
# within a few percent). The budget fails when the
# minimum exceeds BUDGET_SECONDS. Budgets are pinned
# at roughly twice the values measured on the
# development VM (gcc 13.3 / clang 18, C++20 -O0:
# binary_protocol 2.7s, mp_projection 2.6s,
# async_chain 3.5s, subtyping 2.0s), which absorbs CI
# runner variance while still catching order-of-
# magnitude template-instantiation regressions.
#
# Required -D variables: SOURCE, COMPILER,
# COMPILER_ID, INCLUDE_DIR, BUDGET_SECONDS, WORK_DIR.

set(flags "-std=c++20" "-O0" "-I${INCLUDE_DIR}" "-c")
set(out_flag "-o")
if(COMPILER_ID STREQUAL "MSVC")
    set(flags "/std:c++20" "/Od" "/I${INCLUDE_DIR}" "/c")
    set(out_flag "/Fo")
endif()

set(best "")
foreach(run RANGE 1 3)
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E time
            ${COMPILER} ${flags} ${SOURCE}
            ${out_flag}${WORK_DIR}/budget_${run}.o
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR
            "compile budget: ${SOURCE} failed to compile:\n${err}")
    endif()
    string(REGEX MATCH "Elapsed time \\(seconds\\): ([0-9.]+)"
        _ "${err}${out}")
    if(NOT CMAKE_MATCH_1)
        message(FATAL_ERROR
            "compile budget: cannot parse elapsed time from:\n${err}${out}")
    endif()
    set(elapsed "${CMAKE_MATCH_1}")
    if(best STREQUAL "" OR elapsed LESS best)
        set(best "${elapsed}")
    endif()
endforeach()

message(STATUS
    "compile budget: ${SOURCE} best ${best}s of 3, "
    "budget ${BUDGET_SECONDS}s")
if(best GREATER BUDGET_SECONDS)
    message(FATAL_ERROR
        "compile budget exceeded: ${SOURCE} took ${best}s "
        "(budget ${BUDGET_SECONDS}s)")
endif()
