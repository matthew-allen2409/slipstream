#!/usr/bin/env bash
# End-to-end test for md_client (M1 ticket 11; server messages, M3).
#
# Runs md_client against test_sink with a small fixture CSV, once per scenario, and checks that:
#   - md_client sends nothing before OPEN (test_sink fails if it does);
#   - the frames test_sink receives decode to exactly the quotes expected, in order;
#   - replay starts at OPEN, not at connect (full run only): the last quote is 2015 - 3 = 2012 ms
#     after the first row, so it must arrive at least ~2 s after OPEN, even though test_sink
#     waited before sending OPEN;
#   - md_client prints nothing on stdout, and both programs exit 0.
#
# Scenarios:
#   full               every quote, then end of file
#   halt-mid           HALT after 2 quotes: market data keeps flowing, every quote still sent
#   close-mid          CLOSE after 5 quotes: the client sees it while waiting and stops
#   disconnect-mid     the server hangs up after 5 quotes: the client stops and exits 0
#   close-before-open  CLOSE instead of OPEN: nothing sent, exit 0
#
# Quote 5 is at 00.241 and quote 6 at 00.586, so after the 5th quote the client is waiting for a
# third of a second: plenty of time to see CLOSE or the hang-up before it would send again.
#
# Usage: tests/e2e/md_client_e2e.sh [BUILD_DIR]
#   BUILD_DIR defaults to build/debug. Build it first: cmake --build --preset debug
# Also registered with ctest as `e2e.md_client`.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
build="${1:-$root/build/debug}"

md_client="$build/clients/md_client"
test_sink="$build/tests/test_sink"
fixture="$here/md_client.csv"
expected="$here/md_client.expected"
all_quotes="$(wc -l <"$expected")"
open_delay_ms=300
min_last_frame_ms=2000

for bin in "$md_client" "$test_sink"; do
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

# run_scenario NAME QUOTES SINK_ARGS...
#   QUOTES: how many quotes test_sink should receive (the first QUOTES of the fixture).
run_scenario() {
    scenario="$1"
    local quotes="$2"
    shift 2
    rm -f "$work"/*

    "$test_sink" --port-file "$work/port" --open-delay-ms "$open_delay_ms" "$@" \
        >"$work/received" 2>"$work/sink.err" &
    sink_pid=$!

    # Wait up to 5 s for test_sink to publish its port.
    for _ in $(seq 50); do
        [[ -f "$work/port" ]] && break
        kill -0 "$sink_pid" 2>/dev/null || fail "test_sink exited before listening"
        sleep 0.1
    done
    [[ -f "$work/port" ]] || fail "test_sink did not start listening"

    timeout 30 "$md_client" --csv "$fixture" --port "$(<"$work/port")" \
        >"$work/client.out" 2>"$work/client.err" ||
        fail "md_client exited with status $?"

    wait "$sink_pid" || { status=$?; sink_pid=""; fail "test_sink exited with status $status"; }
    sink_pid=""

    head -n "$quotes" "$expected" >"$work/want"
    diff -u "$work/want" "$work/received" >"$work/diff" ||
        { cat "$work/diff" >&2; fail "test_sink received the wrong quotes"; }

    [[ ! -s "$work/client.out" ]] || fail "md_client printed to stdout; it should only send"

    if ((quotes == all_quotes)); then
        local last_ms
        last_ms="$(sed -n 's/^last_frame_ms=//p' "$work/sink.err")"
        [[ -n "$last_ms" ]] || fail "test_sink did not report last_frame_ms"
        ((last_ms >= min_last_frame_ms)) ||
            fail "last quote arrived ${last_ms} ms after OPEN; expected >= ${min_last_frame_ms}" \
                "ms (was the replay clock started before OPEN?)"
    fi

    echo "ok: $scenario"
}

run_scenario full "$all_quotes"
run_scenario halt-mid "$all_quotes" --halt-after 2
grep -q 'HALT' "$work/client.err" || fail "md_client did not note the HALT on stderr"
run_scenario close-mid 5 --close-after 5
run_scenario disconnect-mid 5 --disconnect-after 5
run_scenario close-before-open 0 --close-before-open

echo "PASS: md_client e2e, 5 scenarios"
