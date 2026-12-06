# Performance characterization

Measured with the programs under `bench/` against
parley 0.8.0. The numbers characterize this build on
one machine; they are not guarantees. Reproduce with:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target parley_bench
./build/parley_bench all
```

## Methodology

| Item | Value |
|---|---|
| Compiler | GCC 13.3.0, C++20, Release (`-O3 -DNDEBUG`) |
| Machine | AMD EPYC 9D25 (shared virtual machine, 4 hardware threads visible) |
| Kernel | Linux 7.0.0-44-generic |
| Timer | `std::chrono::steady_clock` |
| Statistic | Median of 7 runs (9 for handshakes), after untimed warmup on the same session |
| Verification | Every payload is sequence-checked and checksummed; parley and baseline checksums must agree |
| Baseline | Hand-rolled length-prefixed framing (identical 4-byte little-endian prefix, one write) over the same transports, with the same payload copies; the in-memory baseline pipe matches `memory_transport`'s mutex/condition-variable byte-queue structure without parley types |
| TCP | Loopback, `TCP_NODELAY` on both sides, one client thread and one server thread. The TCP section is POSIX-only; on Windows the benchmark reports it as skipped and runs the remaining sections |

One ping-pong operation is a round trip (two
messages). Iterations per run: in-memory lockstep
500000, in-memory threaded 100000, TCP 20000,
multiparty 200000 lockstep / 50000 threaded,
handshakes 200000/100000 library-side, allocations
10000.

Lockstep measurements drive both endpoints from one
thread and isolate library work. Threaded measurements
include operating-system scheduling on a shared
virtual machine and vary between runs; the lockstep
medians and the parley/baseline ratios are the
portable figures.

## Binary ping-pong, in-memory

Median nanoseconds per round trip.

| Payload | parley | Baseline | Ratio | Overhead |
|---|---:|---:|---:|---:|
| 8 B, lockstep | 302 | 104 | 2.92 | +198 ns |
| 256 B, lockstep | 517 | 278 | 1.86 | +238 ns |
| 4096 B, lockstep | 3735 | 3033 | 1.23 | +702 ns |
| 8 B, threaded | 11739 | 11416 | 1.03 | +323 ns |
| 256 B, threaded | 12043 | 11563 | 1.04 | +480 ns |
| 4096 B, threaded | 15890 | 15098 | 1.05 | +792 ns |

Lockstep throughput at 8 B: 6.63M messages/s
(parley), 19.3M messages/s (baseline).

## Binary ping-pong, loopback TCP

Median nanoseconds per round trip.

| Payload | parley | Baseline | Ratio | Overhead |
|---|---:|---:|---:|---:|
| 8 B | 18275 | 17999 | 1.02 | +276 ns |
| 256 B | 18471 | 18596 | 0.99 | −125 ns |
| 4096 B | 23003 | 22058 | 1.04 | +945 ns |

Round-trip time is dominated by socket and scheduling
costs; the parley overhead is within run spread at
8 B and 256 B.

## Multiparty cycle

Three roles (client, server, logger), one cycle =
authentication, query, and log: 3 payload messages,
5 frames.

| Mode | ns/cycle | Messages/s | Frames/s |
|---|---:|---:|---:|
| Lockstep | 919 | 3.27M | 5.44M |
| Threaded | 24588 | 122k | 203k |

The threaded figure is scheduling-bound on this
machine.

## Handshake cost

Library-side figures measure one side's handshake
work with the peer hello pre-queued; threaded figures
include peer work and scheduling.

| Handshake | Library-side | Threaded main-side |
|---|---:|---:|
| Binary (22-byte hello) | 208 ns | 9945 ns |
| Multiparty, 3 roles (32-byte hello) | 331 ns | 24792 ns |

## Steady-state allocations

Counted with a replacement global `operator new`
after warmup, 10000 operations.

| Case | Allocations/op |
|---|---:|
| Fixed-size message round trip | 0 |
| `std::string` 8 B round trip | 0 |
| `std::string` 256 B round trip | 2 (1 per message) |
| `std::string` 4096 B round trip | 2 (1 per message) |
| Multiparty cycle | 0 |

The string allocations above small-string size are
the decoded message materialization (one allocation
per received message). The baseline performs no
materialization and allocates 0 in all cases; the
materialization cost is included in the parley
timings above.

## Interpretation limits

- Single machine, loopback TCP, shared virtual
  machine: absolute threaded numbers do not transfer
  to other hardware or to network paths with real
  latency.
- The baseline implements framing only: no protocol
  checking, no typed decode, no error values. The
  ratio column prices those properties, not an
  equivalent implementation.
- Payloads are fixed patterns of the stated sizes;
  codec cost for other message shapes differs.
- No comparison against other session-type or
  serialization libraries is made.
