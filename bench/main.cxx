// parley performance characterization (Google
// Benchmark).
//
// A verification pass runs before timing: fixed round
// counts with full payload sequence/checksum checks,
// including parley-vs-baseline checksum agreement. Any
// mismatch aborts the process, so no number is ever
// reported for incorrect work. The verification line
// goes to stderr so JSON output on stdout stays clean.
//
// Timing, warmup, repetitions, and statistics are
// Google Benchmark's; see docs/performance.md for the
// measurement process (tools/run_bench.py) and the
// smoke invocation used by ctest.

#include "bench_common.hxx"

#include <cstring>

int main(int argc, char** argv) {
    bool list_only = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--benchmark_list_tests") == 0 ||
            std::strcmp(argv[i], "--benchmark_list_tests=true") == 0)
            list_only = true;
    }
    if (!list_only) {
        bench::verify_pingpong();
        bench::verify_mp();
        bench::verify_handshake();
        bench::verify_alloc();
        std::fprintf(stderr, "verification: ok\n");
    }
    benchmark::Initialize(&argc, argv);
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
