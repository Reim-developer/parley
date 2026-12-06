# Benchmark programs. Included when PARLEY_BUILD_BENCH
# is on. Benchmarks are not a CI gate: ctest runs a
# smoke invocation with minimal iterations and asserts
# only successful completion and checksum agreement.
# The TCP sections require POSIX sockets.

find_package(Threads REQUIRED)

add_executable(parley_bench
    bench/main.cxx
    bench/bench_pingpong.cxx
    bench/bench_mp.cxx
    bench/bench_handshake.cxx
    bench/bench_alloc.cxx)
target_link_libraries(parley_bench PRIVATE parley Threads::Threads)
target_compile_definitions(parley_bench PRIVATE
    PARLEY_BENCH_COMMIT="${PROJECT_VERSION}"
    PARLEY_BENCH_FLAGS="${CMAKE_BUILD_TYPE}")
parley_apply_warnings(parley_bench)

add_executable(parley_bench_calib bench/calibration.cxx)
target_link_libraries(parley_bench_calib PRIVATE parley
    Threads::Threads)
parley_apply_warnings(parley_bench_calib)

if(PARLEY_BUILD_TESTS)
    add_test(NAME bench_smoke
        COMMAND parley_bench smoke)
    set_tests_properties(bench_smoke PROPERTIES TIMEOUT 120)
endif()
