# Build options. Included by the top-level CMakeLists.txt
# after project().

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(PARLEY_TOP_LEVEL ON)
else()
    set(PARLEY_TOP_LEVEL OFF)
endif()

option(PARLEY_BUILD_TESTS "Build parley tests" ${PARLEY_TOP_LEVEL})
option(PARLEY_BUILD_EXAMPLES "Build parley examples" ${PARLEY_TOP_LEVEL})
option(PARLEY_BUILD_BENCH "Build parley benchmarks" ${PARLEY_TOP_LEVEL})
option(PARLEY_INSTALL "Install parley" ${PARLEY_TOP_LEVEL})
option(PARLEY_FUZZING "Build the libFuzzer target" OFF)
option(PARLEY_COMPILE_BUDGET
    "Check representative TU compile times against pinned budgets" OFF)
option(PARLEY_BUILD_SIM_TESTS
    "Build deterministic chaos tests over simulnetx (requires C++20)" OFF)
