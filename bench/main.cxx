// parley performance characterization.
//
// Usage: parley_bench [all|memory|tcp|mp|handshake|alloc]
//
// Every timed section warms up untimed, then reports the
// median of 7 runs (steady_clock), with run spread and a
// data checksum that must agree between parley and the
// hand-rolled baseline.

#include "bench_common.hxx"

#include <cstring>
#include <fstream>
#include <string>

namespace bench {
std::uint64_t g_sink = 0;
bool g_failed = false;
bool g_smoke = false;
}  // namespace bench

namespace {

std::string read_first_line(const char* path) {
    std::ifstream in(path);
    std::string line;
    if (in && std::getline(in, line)) return line;
    return "unknown";
}

std::string cpu_model() {
    std::ifstream in("/proc/cpuinfo");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("model name", 0) == 0) {
            const auto pos = line.find(':');
            if (pos != std::string::npos) {
                std::string m = line.substr(pos + 1);
                const auto first = m.find_first_not_of(" \t");
                return first == std::string::npos ? m : m.substr(first);
            }
        }
    }
    return "unknown";
}

void print_env() {
    std::printf("parley bench\n");
    std::printf("parley commit: %s\n", PARLEY_BENCH_COMMIT);
#if defined(__VERSION__)
    std::printf("compiler: %s\n", __VERSION__);
#elif defined(_MSC_VER)
    std::printf("compiler: MSVC %d\n", _MSC_VER);
#else
    std::printf("compiler: unknown\n");
#endif
    std::printf("flags: %s\n", PARLEY_BENCH_FLAGS);
    std::printf("cpu: %s (%u hardware threads)\n", cpu_model().c_str(),
                std::thread::hardware_concurrency());
    std::printf("kernel: %s\n",
                read_first_line("/proc/sys/kernel/osrelease").c_str());
    std::printf(
        "method: warmup + median of 7 runs, steady_clock; "
        "op = round trip (2 msgs) unless noted\n");
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    const char* section = argc > 1 ? argv[1] : "all";
    const bool smoke = std::strcmp(section, "smoke") == 0;
    bench::g_smoke = smoke;
    const bool all = std::strcmp(section, "all") == 0 || smoke;
    if (!all && std::strcmp(section, "memory") != 0 &&
        std::strcmp(section, "tcp") != 0 && std::strcmp(section, "mp") != 0 &&
        std::strcmp(section, "handshake") != 0 &&
        std::strcmp(section, "alloc") != 0) {
        std::printf(
            "usage: parley_bench [all|memory|tcp|mp|handshake|alloc|smoke]\n");
        return 2;
    }
    print_env();
    if (all || std::strcmp(section, "memory") == 0) bench::bench_memory();
    if (all || std::strcmp(section, "tcp") == 0) bench::bench_tcp();
    if (all || std::strcmp(section, "mp") == 0) bench::bench_mp();
    if (all || std::strcmp(section, "handshake") == 0)
        bench::bench_handshake();
    if (all || std::strcmp(section, "alloc") == 0) bench::bench_alloc();
    std::printf("\nglobal checksum sink: %llu\n",
                static_cast<unsigned long long>(bench::g_sink));
    if (bench::g_failed) {
        std::printf("RESULT: FAILURES PRESENT\n");
        return 1;
    }
    std::printf("RESULT: all benchmarks passed verification\n");
    return 0;
}
