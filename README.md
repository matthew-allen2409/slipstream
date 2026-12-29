# Slipstream

[![CI](https://github.com/matthew-allen2409/slipstream/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/matthew-allen2409/slipstream/actions/workflows/ci.yml)

A single-instrument, volume-aware execution engine written in C++23.

## What it is

Slipstream sits between a market-data feed and an order-entry stream for one instrument. It:

- consumes a binary market-data feed over TCP and maintains a top-of-book (L1) view and a rolling
  VWAP over a configurable time window;
- receives candidate trades on a separate order-entry connection and decides, for each one,
  whether to accept or reject it based on:
  - **price band** — the trade must clear the rolling VWAP by a required edge (in basis points);
  - **size ceiling** — no single trade may exceed a maximum quantity;
  - **participation cap** — the firm's traded volume must stay within a fraction of market volume;
- ignores market data for any symbol other than the one it is configured for.

The engine core is deterministic and has no dependency on networking, so it can be driven and
tested directly without sockets. The hot path is designed to be allocation-free after warm-up.

Two replay clients are included that stream a CSV of quotes and trades into the engine over the
wire protocol, preserving the original inter-message timing.

> **Status:** the wire codec, decision engine and server (M1–M3) and the tick-to-order
> benchmarks (M4) are in place; the transport swap (M4, optional) is next.

## Code layout

```
slipstream/
├── src/
│   ├── core/      Fixed-point Price (×10,000), Symbol, 128-bit integer helpers, RingWindow
│   ├── codec/     Wire-format offsets, decoded message types, FrameParser
│   ├── engine/    Engine, Decision / RejectReason (does not depend on net)
│   ├── net/       RAII file descriptors, NetError, feed transport interface
│   ├── perf/      Monotonic clock, LatencyRecorder and percentile summary
│   └── app/       Command-line parsing and main()
├── clients/
│   ├── common/    Shared CSV replay logic
│   ├── md_client/ Market-data replay client
│   └── oe_client/ Order-entry replay client
├── tests/         GoogleTest suite, allocation guard, adversarial scenario files
├── bench/         Per-stage microbenchmarks, flood_client load generator, run_bench.sh
├── data/          Sample quote-and-trade data (QandT.csv)
└── cmake/         Warning, sanitizer and dependency configuration
```

Library dependencies flow in one direction:

```
core ← codec ← engine
         ↑
        net
```

Because `engine` does not link `net`, all decision logic is unit-testable in isolation.

## Building

### Requirements

- Linux
- CMake ≥ 3.28 and Ninja
- GCC ≥ 14 or Clang ≥ 18 (for `<expected>` and `<print>`)
- GoogleTest — used from the system if available, otherwise fetched automatically

### Build and test

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

### Presets

| Preset        | Purpose                                                                 |
|---------------|-------------------------------------------------------------------------|
| `debug`       | GCC, debug symbols                                                      |
| `clang-debug` | Clang with lld                                                          |
| `asan-ubsan`  | GCC with AddressSanitizer + UndefinedBehaviorSanitizer                  |
| `release`     | `-O3 -march=native -fno-omit-frame-pointer` (benchmarks, flame graphs)  |
| `bench`       | `release` plus the Google Benchmark targets                             |

First-party code builds with `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow
-Werror`.

## Running

Start the engine, then the two replay clients (in separate terminals):

```sh
# Engine
./build/release/src/slipstream \
    --symbol SYNTH1 \
    --max-quantity 500 \
    --participation-cap 0.15 \
    --vwap-window-ms 30000 \
    --band-bps 25.5 \
    --md-host 127.0.0.1 --md-port 14200 \
    --oe-host 127.0.0.1 --oe-port 14300 \
    --transport tcp

# Market-data replay
./build/release/clients/md_client --port 14200

# Order-entry replay
./build/release/clients/oe_client --port 14300
```

Or run all three together, with the output interleaved:

```sh
./run.sh --build                              # full data/QandT.csv, replayed in real time
./run.sh --csv tests/e2e/oe_client.csv        # a short fixture, under a second
```

The clients replay `data/QandT.csv` by default; pass `--csv PATH` to use another file. Once both
clients are connected, the engine signals the start of the session and both begin replaying on a
shared clock. Run any binary with `--help` for the full list of options.

### Engine options

| Option                       | Description                                         | Default          |
|------------------------------|-----------------------------------------------------|------------------|
| `--symbol SYM`               | Instrument to trade; all other symbols are discarded | `SYNTH1`        |
| `--max-quantity N`           | Ceiling on any single trade                         | `500`            |
| `--participation-cap F`      | Fraction of market volume in `[0, 1]`               | `0.15`           |
| `--vwap-window-ms N`         | Length of the trailing VWAP window                  | `30000`          |
| `--band-bps F`               | Required edge versus VWAP, in basis points          | `25.5`           |
| `--md-host H --md-port P`    | Market-data listen address                          | `127.0.0.1:14200` |
| `--oe-host H --oe-port P`    | Order-entry listen address                          | `127.0.0.1:14300` |
| `--transport tcp\|udp\|grpc` | Feed transport (`udp`/`grpc` are M4)                | `tcp`            |
| `--heartbeat-ms N`           | Heartbeat the OE client after N ms of its silence   | `5000`           |
| `-v`, `--verbose`            | One line per `--symbol` quote (ts, L1, VWAP) and trade decision | off |

Every option has a default (`SYNTH1`, a 30 s window, ports 14200/14300), so `slipstream` runs
with none. A port of 0 picks a free one, and the port chosen is printed. On exit `slipstream`
closes both connections and prints its report.

### End-to-end check

`tests/e2e/slipstream_e2e.sh` (ctest: `e2e.slipstream`) runs all three programs on a small
fixture with a 200 ms window and diffs `slipstream`'s `--verbose` VWAP trace against
`tests/e2e/vwap_reference.py`, an independent recomputation from the CSV.

### Benchmarks

```sh
bench/run_bench.sh                                   # microbenchmarks + two flood runs (~30 s)
bench/run_bench.sh --replay data/showcase_60s.csv    # ...plus a real-time CSV replay (+1 min)
bench/run_bench.sh --quick                           # smoke run
```

This builds the `bench` preset, records the machine (CPU, kernel, governor, SMT, boot line),
runs the per-stage microbenchmarks, then runs `slipstream` against `flood_client` twice,
each process pinned to its own physical core. Logs go to `bench/results/<timestamp>/`. See
[Performance metrics](#performance-metrics) for what each run measures.

## Performance metrics

### What tick-to-order measures

`slipstream` stamps every NewOrder with the time from **the `recv()` that brought its trade
into user space** to **the moment the order's `send()` returned** (the whole frame is with the
kernel). Between those it parses the frame, decodes the trade, runs every gate, builds and
encodes the NewOrder and makes the `send()` syscall. The report prints nearest-rank p50 / p99 /
p99.9, the max and the sample count:

```
tick-to-order p50   1.6 us
tick-to-order p99   2.0 us
tick-to-order p99.9 97.2 us
tick-to-order max   192.4 us
latency samples     500000
```

Design choices:

- **Clock:** `std::chrono::steady_clock`, which on Linux is `CLOCK_MONOTONIC` through the vDSO:
  no syscall, about 10 ns here (`BM_NowNs`). `rdtsc` would be cheaper but needs calibrating and
  an invariant TSC; not worth it at microsecond scale.
- **Recording:** `perf::LatencyRecorder` reserves room for 2^20 samples before the session starts,
  so recording a sample is a bounds check and a store, and never allocates (tested with the
  allocation guard). Samples past capacity are counted as dropped and the report says so.
- **Percentiles:** computed once at exit by sorting a copy. Nearest-rank, so every number
  reported is a latency that actually happened (no interpolation).
- **Batching is counted on purpose:** frames that arrive in one `recv()` share its timestamp, so
  the 5th trade in a batch includes the time spent on the first four. That is real queueing the
  5th order experienced.
- **What it cannot see:** time a trade spent in the kernel's socket buffer before `recv()`, the
  `poll()` wake-up, and time spent serving a market-data batch first when both sockets are
  ready. Kernel receive timestamps (`SO_TIMESTAMPING`) would capture those; instead,
  `flood_client` measures the client-side round trip, which includes them.

### Results

i7-14700K (P-cores, SMT on), Linux 7.3.5-arch1-1, `powersave` governor, no `isolcpus`; loopback
TCP; slipstream on CPU 2, clients on CPUs 4 and 6 (separate physical cores). Release build
(`-O3 -march=native`, LTO).

**Per-stage cost** (`slipstream_bench`, median of 5, no sockets):

| Stage                                        | Benchmark            | Time    |
|----------------------------------------------|----------------------|---------|
| Reassemble a Trade frame                     | `BM_FrameParseTrade` | 2.4 ns  |
| Decode a Trade body                          | `BM_DecodeTrade`     | 18.5 ns |
| Decide (every gate, VWAP read, participation)| `BM_DecideTrade`     | 10.6 ns |
| Build and encode the NewOrder                | `BM_EncodeNewOrder`  | 1.8 ns  |
| **All of the above, back to back**           | `BM_TradeToOrder`    | 39.5 ns |
| Quote into a full window (push + evict)      | `BM_VwapPushEvict`   | 9.0 ns  |
| One clock read                               | `BM_NowNs`           | 9.7 ns  |

**End to end** (`run_bench.sh`):

| Run                                     | Samples | p50    | p99    | p99.9   | max      |
|-----------------------------------------|--------:|-------:|-------:|--------:|---------:|
| Flood, as fast as possible (235k trades/s) | 500,000 | 1.6 us | 2.0 us | 97.2 us | 192.4 us |
| Paced, 20,000 trades/s                  | 100,000 | 1.5 us | 2.3 us | 7.8 us  | 63.4 us  |
| Real-time replay, `showcase_60s.csv`    | 23      | 61.3 us| 84.5 us| (n/a)   | 84.5 us  |

Client-side round trip from `flood_client` (trade due → NewOrder received): flood p50 6.9 us /
p99 491 us; paced p50 7.4 us / p99 17.2 us / p99.9 1.27 ms.

### Reading the numbers

- **The code is about 40 ns of the 1.5 us.** `BM_TradeToOrder` is everything between `recv()`
  and `send()` except the syscall and the two clock reads. The rest of the median is `send()`
  itself: on loopback it runs the receiver's whole TCP input path, and wakes the client, inside
  our syscall. A kernel-bypass stack, or a UDP/shared-memory transport, is where the next 1 us
  would come from, not the engine.
- **Flood p99.9 is mostly batching.** At saturation many trades arrive per `recv()`, so the tail is
  orders waiting behind others in the same batch. Paced at 20k/s, batches are rare and p99.9
  drops to 7.8 us.
- **The client's round trip is much worse than tick-to-order** (p99 491 us vs 2 us under flood):
  that gap is time trades spent queued in socket buffers before slipstream read them, which
  tick-to-order by definition cannot see. `flood_client --rate` measures from each trade's *due*
  time, not its actual send, so a stalled sender cannot hide that queueing (coordinated
  omission).
- **An idle machine is slow.** The real-time replay sends a handful of messages a second, and
  its p50 is 61 us, 40× the loaded number. Rerunning it with one unrelated core spinning brought
  the p50 to 15 us with no change to slipstream. Between messages the cores, and then the whole
  package, drop into deep C-states: clocks fall and private caches are flushed, so the next
  trade runs cold. Production systems avoid this with busy-polling instead of `poll()`, the
  `performance` governor, disabled deep C-states and `isolcpus`. None of those is applied here.
  Also, 23 samples is too few for p99.9, and the replay table says so rather than printing the max
  under another name.

