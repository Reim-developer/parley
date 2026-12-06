# Benchmark programs (Google Benchmark). Included when
# PARLEY_BUILD_BENCH is on. Benchmarks are not a CI
# gate: ctest runs a short smoke invocation and asserts
# successful completion; the verification pass inside
# the benchmark binary asserts payload checksums and
# parley/baseline agreement before timing starts. The
# TCP sections require POSIX sockets.

find_package(Threads REQUIRED)

include(FetchContent)
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(benchmark
    GIT_REPOSITORY https://github.com/google/benchmark.git
    GIT_TAG v1.9.4
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(benchmark)

# Consume Google Benchmark headers as system headers so
# parley's warning set does not diagnose upstream code.
# INTERFACE_SYSTEM_INCLUDE_DIRECTORIES flags entries of
# INTERFACE_INCLUDE_DIRECTORIES as system; both
# properties must carry the paths.
get_target_property(_parley_gb_includes benchmark
    INTERFACE_INCLUDE_DIRECTORIES)
if(_parley_gb_includes)
    set_target_properties(benchmark PROPERTIES
        INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_parley_gb_includes}")
endif()

add_executable(parley_bench
    bench/main.cxx
    bench/bench_pingpong.cxx
    bench/bench_mp.cxx
    bench/bench_handshake.cxx
    bench/bench_alloc.cxx)
target_link_libraries(parley_bench PRIVATE parley
    benchmark::benchmark Threads::Threads)
parley_apply_warnings(parley_bench)

add_executable(parley_bench_calib bench/calibration.cxx)
target_link_libraries(parley_bench_calib PRIVATE parley
    benchmark::benchmark Threads::Threads)
parley_apply_warnings(parley_bench_calib)

if(PARLEY_BUILD_TESTS)
    add_test(NAME bench_smoke
        COMMAND parley_bench
            --benchmark_min_time=0.02s
            --benchmark_repetitions=1)
    set_tests_properties(bench_smoke PROPERTIES TIMEOUT 120)
endif()
