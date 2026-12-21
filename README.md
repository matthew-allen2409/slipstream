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
3. **Participation is capped per window.** There are no market trades, so market volume comes
   from quotes: `Σ(bid_qty + ask_qty)` over the `--symbol` quotes in the VWAP window. Executed
   volume is `Σqty` over the trades **accepted** in the same window, and both roll on the same
   "now" (Assumption 19). A trade is accepted only if `(executed + qty) ≤ cap × market`,
   checked in integers as `(executed + qty) · 10⁶ ≤ cap_ppm · market`; landing exactly on the
   cap is allowed, and an empty window accepts nothing. The CLI table says "since start";
   this deliberately departs from it, because a since-start cap lets a busy morning pay for a
   burst of orders into a quiet afternoon, which is exactly the footprint the cap exists to
   hide. Known weakness: resting liquidity that is re-quoted unchanged is counted again with
   every quote. A side-matched cap would be stricter in one-sided markets (Known issue 1).
4. **Every `--symbol` trade gets an answer.** §2.2 says send nothing before warm-up; §6 M3 says
   every trade gets an `A` or `R`. Read together: nothing is **accepted** before warm-up, but
   every `--symbol` trade is answered with a `NewOrder`, `R` until the gates pass. Trades for
   other symbols are never answered (Assumption 9).
5. **Cross-socket ordering.** MD and OE are independent streams; a trade is evaluated against the
   book and VWAP as they stand when the trade arrives.
6. **Timestamps.** `ts_ns` is "nanoseconds since the Unix epoch", but the CSV has only
   `HH:MM:SS.mmm`. Times are taken as that time on 1970-01-01 UTC; there is no `--date` flag.
   Only differences between timestamps matter.
7. **Prices.** Decimal prices become fixed point ×10,000 with no floating point. A price with more
   than 4 decimal places is rejected as a bad row rather than rounded (the supplied file has
   none).
8. **Aggressor.** The CSV's `Aggressor` column (missing from §5's sample) is authoritative for
   trades, and must be `B` or `S`. A trade with any other value, blank included, is a bad row,
   like an unparseable price (Assumption 7). There is no "unknown" side on the wire either:
   `slipstream` rejects a Trade frame whose aggressor isn't `B` or `S` as malformed. Quotes
   leave the column blank.

**Clients and session**

9. **Symbols.** The clients send every symbol in the file; `slipstream` filters to `--symbol`,
   counting and dropping the rest before they reach the book or VWAP.
10. **Shared replay clock.** Both clients replay against the **first row of the file**, not their
    own first row (per §2's example, the OE client sends its first trade 500 ms after start).
    The clock starts when the client receives `SessionControl{OPEN}` from `slipstream`, not at
    connect time, so both clients start together however long the other took to connect.
11. **Client networking in M1.** M1 says "nothing related to sockets", yet the clients must
    connect to send. The clients use blocking sockets. Both wait in `ppoll` on their socket
    between rows rather than sleeping (`ServerListener`), so they see what the server sends as it
    arrives: the OE client prints replies, and half-closes at end of file so late replies aren't
    lost; the MD client sends only quotes but still stops on CLOSE, and notes HALT and OPEN
    without pausing (a halt stops orders, not market data). Either client exits 0 when the
    server ends the session: CLOSE (even before OPEN) or hanging up.
12. **Listen addresses.** §2.1 describes `--md-host/--md-port` and `--oe-host/--oe-port` as the
    clients' addresses, but `slipstream` is the side that binds and listens (M2), so they are
    its listen addresses.
13. **Startup and teardown.** `slipstream` accepts one MD and one OE connection, in either order;
    further connections are refused. Once both are connected it sends OPEN to both. The session
    lasts as long as the **order-entry** client: trades are what `slipstream` judges, so it ends
    when OE disconnects, closing the MD connection, then prints its report. If MD finishes first
    (the usual case: a file's last rows are often trades), `slipstream` stops reading MD and
    keeps answering trades until OE finishes. §2's aside says either client closing ends the
    session; that would silently drop every trade after the last quote.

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

**Decision engine**

18. **Warm-up and the quote floor.** Two separate gates. **Warm-up** opens once:
    `now − first --symbol quote ts ≥ vwap_window` (feed time). The **quote floor** applies to
    every trade: the window must hold at least 10 quotes. §2.2's reason ("a VWAP from fewer
    than 10 quotes is noise") holds as much after a quiet spell as at startup, and the floor
    implies §2.2's "10 quotes observed". On `data/QandT.csv` with a 30 s window the floor
    rejects 2% (SYNTH1), 5% (SYNTH2), 11% (SYNTH4), 93% (SYNTH3) and 92% (SYNTH5) of trades
    after warm-up; with 60 s, 0 / 0 / 0 / 36% / 18%. Thin books need a longer window.
19. **"Now" at decision time.** A trade moves "now" to `max(latest --symbol quote ts, trade
    ts)`, evicting expired quotes and executions before VWAP, the quote floor or participation
    are read, so a trade long after the last quote never sees a stale VWAP. A trade stamped
    earlier than the latest quote (the two clients are separate streams, Assumption 5) is
    judged against the state as it stands; time never moves backwards. An accepted trade is
    recorded at "now". Trades for other symbols never move time.
20. **Band test.** `B` is held in tenths of a basis point (`b`, so 25.5 bps is 255). Buy:
    `ask · 100000 ≤ V · (100000 − b)` and `tpx ≥ ask`. Sell: `bid · 100000 ≥ V · (100000 + b)`
    and `tpx ≤ bid`. 128-bit products, no division, edges inclusive as §2.2 writes them. A buy
    with no ask, or a sell with no bid, is rejected (no book).
21. **Max quantity rejects, never clips.** `qty > --max-quantity` is rejected. Clipping would
    invent a trade that never happened; this is a replay of real trades.
22. **Every trade has a side.** Because the aggressor is always `B` or `S` (Assumption 8), the
    engine needs no "unknown side" gate, and every `NewOrder` echoes a real side, as §4.1
    requires.
23. **Gate order.** Gates run in a fixed order and the first failure is the reported reason:
    warm-up → halted → max quantity → quote floor → no book → band → participation. Participation is last because it is the only gate with state, and only a
    trade that passed everything else may count toward it.
24. **HALT.** During HALT every `--symbol` trade is answered `R` (halted); quotes keep updating
    the book and VWAP. Halted trades do not count toward participation.
25. **NewOrder fields.** `client_order_id` starts at 1 and increases by 1 per NewOrder, accepted
    or rejected. `ts_ns` is the absolute send time (`system_clock`). `qty`, `side` and
    `trade_id` echo the trade, and `limit_px` is the trade price.
26. **Staleness heartbeat.** Silence is measured from the OE client only, on `steady_clock`,
    starting at OPEN; any OE message (even a trade for another symbol) ends it, and market data
    never does. After 5 s of silence (`--heartbeat-ms`, settable so tests run fast) `slipstream`
    logs a warning on stderr and sends `Heartbeat{ts_ns}` (wall time, like a NewOrder), then
    waits another full interval: one heartbeat per 5 s of silence, however often the loop wakes.
    It is a deadline, not a tick: `poll()`'s timeout is the time left until it, rounded up to
    whole milliseconds. Heartbeats continue during HALT, since liveness is separate from trading.
    A failed heartbeat send ends the session, like a failed NewOrder.

## Known issues

1. **Participation is measured against both sides of the book.** The cap compares all accepted
   quantity, buys and sells together, with all displayed quantity, bids and asks together
   (Assumption 3). But a buy can only take liquidity from the ask, and a sell only from the bid.
   In a one-sided market the combined measure hides a large footprint: with 2,900 bid and 100
   ask in the window, a 450 buy is 15% of the 3,000 total and passes a 15% cap, yet it is 4.5×
   everything sellers offered. A side-matched cap fixes this: buys over ask quantity and sells
   over bid quantity, each checked against the cap. It wasn't built for M3 because §2.1 states
   the cap as a single number against "market volume", and bids and asks in the supplied data
   are mostly balanced, so the two measures rarely disagree. The change is contained in the
   participation tracking (two sums per window instead of one) and its tests.

## Performance metrics

_To be added._
