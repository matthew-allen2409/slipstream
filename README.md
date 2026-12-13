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

> **Status:** early development. The project scaffold, core types and wire codec are in place;
> the engine logic, server event loop and benchmarks are in progress.

## Code layout

```
slipstream/
├── src/
│   ├── core/      Fixed-point Price (×10,000), Symbol, 128-bit integer helpers, RingWindow
│   ├── codec/     Wire-format offsets, decoded message types, FrameParser
│   ├── engine/    Engine, Decision / RejectReason (does not depend on net)
│   ├── net/       RAII file descriptors, NetError, feed transport interface
│   ├── perf/      Monotonic clock and LatencyRecorder
│   └── app/       Command-line parsing and main()
├── clients/
│   ├── common/    Shared CSV replay logic
│   ├── md_client/ Market-data replay client
│   └── oe_client/ Order-entry replay client
├── tests/         GoogleTest suite, allocation guard, adversarial scenario files
├── bench/         Engine microbenchmarks, flood client, run_bench.sh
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

| Option                       | Description                                         |
|------------------------------|-----------------------------------------------------|
| `--symbol SYM`               | Instrument to trade; all other symbols are discarded |
| `--max-quantity N`           | Ceiling on any single trade                         |
| `--participation-cap F`      | Fraction of market volume in `[0, 1]`, e.g. `0.15`  |
| `--vwap-window-ms N`         | Length of the trailing VWAP window                  |
| `--band-bps F`               | Required edge versus VWAP, in basis points          |
| `--md-host H --md-port P`    | Market-data listen address                          |
| `--oe-host H --oe-port P`    | Order-entry listen address                          |
| `--transport tcp\|udp\|grpc` | Feed transport (default `tcp`; `udp`/`grpc` are M4) |
| `-v`, `--verbose`            | One line per `--symbol` quote (ts, L1, VWAP) and trade |

Every option has a default (`SYNTH1`, a 30 s window, ports 14200/14300), so `slipstream` runs
with none. A port of 0 picks a free one, and the port chosen is printed. On exit `slipstream`
closes both connections and prints its report.

### End-to-end check

`tests/e2e/slipstream_e2e.sh` (ctest: `e2e.slipstream`) runs all three programs on a small
fixture with a 200 ms window and diffs `slipstream`'s `--verbose` VWAP trace against
`tests/e2e/vwap_reference.py`, an independent recomputation from the CSV.

### Benchmarks

```sh
./bench/run_bench.sh
```

This builds the `bench` preset, records basic machine information, and runs the engine
microbenchmarks pinned to a single core.

## Assumptions

The spec leaves some questions open or answers them inconsistently. Each decision is recorded
here, and code cites them as "README Assumption N".

**Wire format and data**

1. **Body sizes.** The spec gives Trade = 49 bytes and NewOrder = 42 bytes, but its field tables
   add up to **41** and **50**. This implementation follows the field tables (`codec/wire.hpp`).
2. **VWAP definition.** The spec's worked example: each quote's VWAP is
   `(bid_qty·bid_px + ask_qty·ask_px) / (bid_qty + ask_qty)`, and the rolling VWAP is the
   **mean of the per-quote VWAPs** in the window. Trades never enter VWAP. §2 mentions "trade
   prints", but the worked example and §1 compute VWAP from quotes, and there are no market
   trades in the data. This is not textbook `Σ(px·qty) / Σqty`.
3. **Participation window.** The CLI table says "cumulative since start"; the worked example uses
   the rolling window. _Open: decided in M3._
4. **Warm-up vs. always-reply.** §2.2 says send nothing before warm-up; M3 says every trade gets an
   `A`/`R`. _Open: decided in M3._
5. **Cross-socket ordering.** MD and OE are independent streams; a trade is evaluated against the
   book and VWAP as they stand when the trade arrives.
6. **Timestamps.** `ts_ns` is "nanoseconds since the Unix epoch", but the CSV has only
   `HH:MM:SS.mmm`. Times are taken as that time on 1970-01-01 UTC; there is no `--date` flag.
   Only differences between timestamps matter.
7. **Prices.** Decimal prices become fixed point ×10,000 with no floating point. A price with more
   than 4 decimal places is rejected as a bad row rather than rounded (the supplied file has
   none).
8. **Aggressor.** The CSV's `Aggressor` column (missing from §5's sample) is authoritative for
   trades. A blank aggressor on a trade becomes `'?'` (Unknown); quotes leave it blank.

**Clients and session**

9. **Symbols.** The clients send every symbol in the file; `slipstream` filters to `--symbol`,
   counting and dropping the rest before they reach the book or VWAP.
10. **Shared replay clock.** Both clients replay against the **first row of the file**, not their
    own first row (per §2's example, the OE client sends its first trade 500 ms after start).
    The clock starts when the client receives `SessionControl{OPEN}` from `slipstream`, not at
    connect time, so both clients start together however long the other took to connect.
11. **Client networking in M1.** M1 says "nothing related to sockets", yet the clients must
    connect to send. The clients use blocking sockets: the MD client only connects, waits for
    OPEN and sends; the OE client waits in `ppoll` between trades so it can print replies, and
    half-closes at end of file so late replies aren't lost.
12. **Listen addresses.** §2.1 describes `--md-host/--md-port` and `--oe-host/--oe-port` as the
    clients' addresses, but `slipstream` is the side that binds and listens (M2), so they are
    its listen addresses.
13. **Startup and teardown.** `slipstream` accepts one MD and one OE connection, in either order;
    further connections are refused. Once both are connected it sends OPEN to both. When either
    client disconnects, it closes the other connection and prints its report.

**Rolling VWAP**

14. **Feed time.** The window runs on feed time, not wall time: "now" is the `ts_ns` of the latest
    `--symbol` quote, and the window holds quotes with `ts_ns > now − vwap_window` (a quote
    exactly one window old has expired, matching §10's eviction loop).
15. **Zero quantity cancels.** A zero `bid_qty` empties the bid side of the L1 book (its price is
    ignored); likewise for the ask. A zero price with a non-zero quantity is a valid price. In
    the per-quote VWAP a cancelled side contributes nothing, which the formula does naturally.
    A quote with **both** sides zero empties the book and has no VWAP, so it is not added to
    the window.
16. **Arithmetic and rounding.** Each per-quote VWAP is computed in 128-bit integers
    (`core::Notional`; `qty·px` cannot overflow for any `u32` quantity and `i64` price) and
    rounded half away from zero to the ×10,000 grid. The window keeps a 128-bit sum of those,
    and the mean is rounded once more when read. Two roundings put the result within about
    0.0001 of the exact value, far below what a basis-point band can detect. (An exact running
    mean of ratios isn't possible: `Σn / Σd` is textbook VWAP, a different number.)
17. **Window capacity: fail closed.** The window is a fixed ring buffer of 4,096 quotes,
    allocated once. In `data/QandT.csv` the most quotes of one symbol in any window is 32 (30 s)
    or 212 (300 s), and no symbol has more than 2,142 quotes in the whole hour, so even a
    full-hour window fits. If a window ever overflows, `slipstream` stops with an error rather
    than evicting early: a VWAP over a silently truncated window is worse than none.

## Performance metrics

_To be added._
