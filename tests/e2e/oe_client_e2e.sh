#!/usr/bin/env bash
# End-to-end test for oe_client (M1 ticket 12).
#
# Runs oe_client against test_sink with a 4-trade fixture, once per scenario, and checks:
#   - test_sink received exactly the trades expected (all 4, or the first 2 if the server stopped
#     the replay), in order, and nothing before OPEN;
#   - oe_client printed exactly the NewOrders test_sink sent back (and CLOSE, if sent);
#   - both programs exit 0.
#
# Scenarios:
#   immediate         replies as each trade arrives, CLOSE at EOF: reads while replaying
#   after-eof         replies only after the client's FIN, then CLOSE: needs the half-close
#   after-eof-hangup  as after-eof, but the server just disconnects instead of sending CLOSE
#   close-mid         CLOSE after 2 trades: the client stops replaying and exits 0
#   disconnect-mid    disconnect after 2 trades: the client stops replaying and exits 0
#   close-before-open CLOSE instead of OPEN: the client sends nothing and exits 0
#
# Usage: tests/e2e/oe_client_e2e.sh [BUILD_DIR]
#   BUILD_DIR defaults to build/debug. Build it first: cmake --build --preset debug
# Also registered with ctest as `e2e.oe_client`.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
build="${1:-$root/build/debug}"

oe_client="$build/clients/oe_client"
test_sink="$build/tests/test_sink"
fixture="$here/oe_client.csv"
all_trades="$here/oe_client.trades"
all_orders="$here/oe_client.orders"
close_line="SessionControl{ts=0 CLOSE}"
# The last trade is 450 ms after the first; anything much less means the replay ignored the
# schedule.
min_last_frame_ms=440

for bin in "$oe_client" "$test_sink"; do
    [[ -x "$bin" ]] || { echo "FAIL: $bin not found; build first" >&2; exit 1; }
done

work="$(mktemp -d)"
sink_pid=""
cleanup() {
    [[ -n "$sink_pid" ]] && kill "$sink_pid" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT

scenario=""
fail() {
    echo "FAIL [$scenario]: $*" >&2
    for log in sink.err client.out client.err; do
        [[ -s "$work/$log" ]] && { echo "--- $log" >&2; cat "$work/$log" >&2; }
    done
    exit 1
}

# run_scenario NAME TRADES CLOSE(yes|no) SINK_ARGS...
#   TRADES: how many trades the sink should receive, and NewOrders the client should print.
#   CLOSE:  whether the client should print CLOSE after them.
run_scenario() {
    scenario="$1"
    local trades="$2" close="$3"
    shift 3
    rm -f "$work"/*

    "$test_sink" --port-file "$work/port" --open-delay-ms 100 "$@" \
        >"$work/received" 2>"$work/sink.err" &
    sink_pid=$!

    for _ in $(seq 50); do
        [[ -f "$work/port" ]] && break
        kill -0 "$sink_pid" 2>/dev/null || fail "test_sink exited before listening"
        sleep 0.1
    done
    [[ -f "$work/port" ]] || fail "test_sink did not start listening"

    timeout 30 "$oe_client" --csv "$fixture" --port "$(<"$work/port")" \
        >"$work/client.out" 2>"$work/client.err" ||
        fail "oe_client exited with status $?"

    wait "$sink_pid" || { status=$?; sink_pid=""; fail "test_sink exited with status $status"; }
    sink_pid=""

    head -n "$trades" "$all_trades" >"$work/want_received"
    diff -u "$work/want_received" "$work/received" >"$work/diff" ||
        { cat "$work/diff" >&2; fail "test_sink received the wrong trades"; }

    head -n "$trades" "$all_orders" >"$work/want_printed"
    [[ "$close" == yes ]] && echo "$close_line" >>"$work/want_printed"
    diff -u "$work/want_printed" "$work/client.out" >"$work/diff" ||
        { cat "$work/diff" >&2; fail "oe_client printed the wrong messages"; }

    if ((trades == 4)); then
        local last_ms
        last_ms="$(sed -n 's/^last_frame_ms=//p' "$work/sink.err")"
        ((last_ms >= min_last_frame_ms)) ||
            fail "last trade arrived ${last_ms} ms after OPEN; expected >= ${min_last_frame_ms} ms"
    fi

    echo "ok: $scenario"
}

run_scenario immediate 4 yes --reply immediate --close-at-eof
run_scenario after-eof 4 yes --reply after-eof --close-at-eof
run_scenario after-eof-hangup 4 no --reply after-eof
run_scenario close-mid 2 yes --reply immediate --close-after 2
run_scenario disconnect-mid 2 no --reply immediate --disconnect-after 2
run_scenario close-before-open 0 no --close-before-open

echo "PASS: oe_client e2e, 6 scenarios"
