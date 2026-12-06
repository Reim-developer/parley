# Performance

This document substantiates the load-bearing
performance claims of parley 1.0.0 with measurements
from the programs under `bench/`. Each claim section
states the measured figures, the version and commit
measured, the machine and compiler, and the command
that reproduces the measurement. The figures
characterize one build on one machine; they are not
guarantees, and no comparison against other
session-type or serialization libraries is made.

## Measurement process

Benchmarks are Google Benchmark cases. Timing,
warmup, repetitions, and statistics are the
framework's; a verification pass inside the benchmark
binary runs before timing and aborts the process on
any payload sequence or checksum mismatch, including
parley/baseline checksum agreement.

```sh
python3 tools/run_bench.py
```

builds the Release benchmark target, runs it with 7
repetitions and aggregate JSON output, merges
environment metadata (git commit, compiler, CPU,
kernel, date), and writes
`bench/results/<date>-<commit>.json`. Result files
are regenerable and gitignored. To compare two
result files:

```sh
python3 tools/compare_bench.py OLD.json NEW.json
```

reports per-case median deltas and exits nonzero
when a case regresses beyond the noise threshold
(default 5%) or its allocations per operation
increase.

The figures below are medians of 7 repetitions
measured at commit `4c7e9db` (the 0.9.0 code base,
which 1.0.0 freezes without code changes)
with GCC 13.3.0, Release (`-O3 -DNDEBUG`), on an AMD
EPYC 9D25 shared virtual machine (4 hardware threads
visible, Linux 7.0.0-44-generic). One ping-pong
operation is a round trip (two messages). Lockstep
measurements drive both endpoints from one thread
and isolate library work; threaded measurements
include operating-system scheduling on a shared
virtual machine and vary between runs. The baseline
is hand-rolled length-prefixed framing (identical
4-byte little-endian prefix, one write) over the
same transports with the same payload copies; the
in-memory baseline pipe matches `memory_transport`'s
mutex/condition-variable byte-queue structure
without parley types. TCP is loopback with
`TCP_NODELAY` on both sides; the TCP cases are
POSIX-only.

## Claim 1: runtime overhead vs hand-rolled baseline

Median nanoseconds per round trip. Threaded and TCP
figures are wall time (real time); lockstep figures
are CPU time on one thread.

In-memory:

| Payload | parley | Baseline | Ratio | Overhead |
|---|---:|---:|---:|---:|
| 8 B, lockstep | 443 | 215 | 2.07 | +229 ns |
| 256 B, lockstep | 681 | 375 | 1.82 | +306 ns |
| 4096 B, lockstep | 3804 | 3133 | 1.21 | +671 ns |
| 8 B, threaded | 14618 | 13279 | 1.10 | +1340 ns |
| 256 B, threaded | 11657 | 13243 | 0.88 | −1586 ns |
| 4096 B, threaded | 19592 | 15498 | 1.26 | +4094 ns |

Loopback TCP:

| Payload | parley | Baseline | Ratio | Overhead |
|---|---:|---:|---:|---:|
| 8 B | 17904 | 17954 | 1.00 | −50 ns |
| 256 B | 18526 | 18226 | 1.02 | +300 ns |
| 4096 B | 23345 | 23248 | 1.00 | +97 ns |

Lockstep throughput at 8 B is 4.51M messages/s
(parley) against 9.32M messages/s (baseline). The
baseline implements framing only: no protocol
checking, no typed decode, no error values. The
ratio column prices those properties, not an
equivalent implementation. Threaded in-memory
figures are scheduling-dominated on this machine
and move between runs (the 256 B threaded parley
median landed below its baseline median in this
run); the lockstep rows isolate library work. On
TCP, round-trip time is dominated by socket and
scheduling costs and the parley overhead is within
2% of the baseline at every payload size.

## Claim 2: steady-state allocation counts

Counted with a replacement global `operator new`
after warmup; reported as Google Benchmark counters
per operation.

| Case | Allocations/op | Bytes/op |
|---|---:|---:|
| Fixed-size message round trip | 0 | 0 |
| `std::string` 8 B round trip | 0 | 0 |
| `std::string` 256 B round trip | 2 | 514 |
| `std::string` 4096 B round trip | 2 | 8194 |
| Multiparty cycle | 0 | 0 |

The string allocations above small-string size are
the decoded message materialization, one allocation
per received message; the baseline performs no
materialization and allocates 0 in all cases. The
materialization cost is included in the Claim 1
timings. The zero-allocation property for
fixed-size messages is also asserted by the test
suite (`tests/test_alloc.cxx`), independent of this
measurement.

## Claim 3: handshake cost

Library-side figures measure one side's handshake
work with the peer hello pre-queued, batched 64
handshakes per benchmark iteration so framework
timer overhead is amortized; the figure is the
median CPU time per batch divided by the batch size.
Threaded figures use persistent peer threads and
include scheduling; the handoff rows measure a
condition-variable wakeup loop on its own, for
scale.

| Handshake | Library-side | Threaded main-side | Threaded wall |
|---|---:|---:|---:|
| Binary (22-byte hello) | 387 ns | 3745 ns | 12113 ns |
| Multiparty, 3 roles (32-byte hello) | 714 ns | 10035 ns | 38726 ns |
| Handoff baseline, 1 peer | — | — | 10987 ns |
| Handoff baseline, 2 peers | — | — | 11640 ns |

The library-side work per side is sub-microsecond
for both handshake kinds. Threaded figures are
scheduling-bound on this machine: the binary
threaded wall time is within 10% of a bare
condition-variable handoff.

## Claim 4: multiparty per-cycle cost

Three roles (client, server, logger); one cycle is
select(Query) plus Request, LogEntry, and Response:
3 payload messages, 5 frames.

| Mode | ns/cycle | Messages/s | Frames/s |
|---|---:|---:|---:|
| Lockstep | 945 | 3.17M | 5.29M |
| Threaded | 25548 | 117k | 196k |

The lockstep figure is the library cost of a full
3-role cycle with every payload verified; the
threaded figure is scheduling-bound on this
machine.

## Interpretation limits

- Single machine, loopback TCP, shared virtual
  machine: absolute threaded numbers do not transfer
  to other hardware or to network paths with real
  latency. Lockstep medians and parley/baseline
  ratios are the portable figures.
- Payloads are fixed patterns of the stated sizes;
  codec cost for other message shapes differs.
- The 0.8.0 figures in earlier revisions of this
  document were measured with a hand-rolled harness
  and are not directly comparable; this revision
  re-measures every figure under the Google
  Benchmark methodology above.
