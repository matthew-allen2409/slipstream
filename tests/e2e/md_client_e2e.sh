#!/usr/bin/env bash
# End-to-end test for md_client (M1 ticket 11).
#
# Starts test_sink, runs md_client against it with a small fixture CSV, and checks that:
#   1. md_client sends nothing before OPEN (test_sink fails if it does);
#   2. the frames test_sink receives decode to exactly the fixture's quotes, in order;
#   3. replay starts at OPEN, not at connect: the last quote is 2015 - 3 = 2012 ms after the
#      first row, so it must arrive at least ~2 s after OPEN, even though test_sink waited
#      before sending OPEN;
#   4. both programs exit 0.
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

fail() {
    echo "FAIL: $*" >&2
    for log in sink.err client.out client.err; do
        [[ -s "$work/$log" ]] && { echo "--- $log" >&2; cat "$work/$log" >&2; }
    done
    exit 1
}

"$test_sink" --port-file "$work/port" --open-delay-ms "$open_delay_ms" \
    >"$work/received" 2>"$work/sink.err" &
sink_pid=$!

# Wait up to 5 s for test_sink to publish its port.
for _ in $(seq 50); do
    [[ -f "$work/port" ]] && break
    kill -0 "$sink_pid" 2>/dev/null || fail "test_sink exited before listening"
    sleep 0.1
done
[[ -f "$work/port" ]] || fail "test_sink did not start listening"
port="$(<"$work/port")"

timeout 30 "$md_client" --csv "$fixture" --port "$port" \
    >"$work/client.out" 2>"$work/client.err" ||
    fail "md_client exited with status $?"

wait "$sink_pid" || { status=$?; sink_pid=""; fail "test_sink exited with status $status"; }
sink_pid=""

diff -u "$expected" "$work/received" >"$work/diff" ||
    { cat "$work/diff" >&2; fail "received quotes differ from $expected"; }

[[ ! -s "$work/client.out" ]] || fail "md_client printed to stdout; it should only send"

last_ms="$(sed -n 's/^last_frame_ms=//p' "$work/sink.err")"
[[ -n "$last_ms" ]] || fail "test_sink did not report last_frame_ms"
((last_ms >= min_last_frame_ms)) ||
    fail "last quote arrived ${last_ms} ms after OPEN; expected >= ${min_last_frame_ms} ms" \
        "(was the replay clock started before OPEN?)"

echo "PASS: md_client sent $(wc -l <"$expected") quotes after OPEN; last at ${last_ms} ms"
