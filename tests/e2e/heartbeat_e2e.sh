#!/usr/bin/env bash
# End-to-end test for the staleness heartbeat (M3 ticket 8, README Assumption 26).
#
# Runs slipstream with --heartbeat-ms 400 and both real clients on heartbeat.csv: steady trading,
# then a 1 s gap with no trades while market data keeps flowing. Checks that:
#   1. the OE client printed exactly two Heartbeats (about .650 and 1.050 s), so none during
#      steady trading and one per interval of silence, not one per poll() wakeup;
#   2. slipstream logged exactly two staleness warnings, the second for twice the silence of the
#      first (a heartbeat doesn't end the silence; only an OE message does);
#   3. market data during the gap did not reset the timer (otherwise there'd be none);
#   4. all three programs exit 0.
#
# Usage: tests/e2e/heartbeat_e2e.sh [BUILD_DIR]
#   BUILD_DIR defaults to build/debug. Build it first: cmake --build --preset debug
# Also registered with ctest as `e2e.heartbeat`.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
build="${1:-$root/build/debug}"

slipstream="$build/src/slipstream"
md_client="$build/clients/md_client"
oe_client="$build/clients/oe_client"
fixture="$here/heartbeat.csv"
heartbeat_ms=400

for bin in "$slipstream" "$md_client" "$oe_client"; do
    [[ -x "$bin" ]] || { echo "FAIL: $bin not found; build first" >&2; exit 1; }
done

work="$(mktemp -d)"
pids=()
cleanup() {
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    rm -rf "$work"
}
trap cleanup EXIT

fail() {
    echo "FAIL: $*" >&2
    for log in slipstream.out slipstream.err md.err oe.out oe.err; do
        [[ -s "$work/$log" ]] && { echo "--- $log" >&2; cat "$work/$log" >&2; }
    done
    exit 1
}

timeout 30 "$slipstream" --heartbeat-ms "$heartbeat_ms" --md-port 0 --oe-port 0 \
    >"$work/slipstream.out" 2>"$work/slipstream.err" &
server_pid=$!
pids+=("$server_pid")

port_of() { sed -n "s/^listening for $1 on .*:\([0-9][0-9]*\)$/\1/p" "$work/slipstream.out"; }
for _ in $(seq 50); do
    [[ -n "$(port_of 'market data')" && -n "$(port_of 'order entry')" ]] && break
    kill -0 "$server_pid" 2>/dev/null || fail "slipstream exited before listening"
    sleep 0.1
done
md_port="$(port_of 'market data')"
oe_port="$(port_of 'order entry')"
[[ -n "$md_port" && -n "$oe_port" ]] || fail "slipstream did not print its listening ports"

timeout 30 "$md_client" --port "$md_port" --csv "$fixture" >/dev/null 2>"$work/md.err" &
md_pid=$!
timeout 30 "$oe_client" --port "$oe_port" --csv "$fixture" >"$work/oe.out" 2>"$work/oe.err" &
oe_pid=$!
pids+=("$md_pid" "$oe_pid")

wait "$server_pid" || fail "slipstream exited with status $?"
wait "$md_pid" || fail "md_client exited with status $?"
wait "$oe_pid" || fail "oe_client exited with status $?"
pids=()

# 1 and 3. Two heartbeats reached the OE client, between the 3rd and 4th NewOrders.
grep -o '^\(NewOrder\|Heartbeat\)' "$work/oe.out" | tr '\n' ' ' >"$work/sequence" || true
want="NewOrder NewOrder NewOrder Heartbeat Heartbeat NewOrder "
[[ "$(<"$work/sequence")" == "$want" ]] ||
    fail "OE client received '$(<"$work/sequence")', expected '$want'"

# 2. Two warnings: about 400 ms and 800 ms of silence.
sed -n 's/.*warning: no message from order entry for \([0-9]*\) ms.*/\1/p' \
    "$work/slipstream.err" >"$work/silences"
[[ "$(wc -l <"$work/silences")" -eq 2 ]] ||
    fail "expected 2 staleness warnings, got $(wc -l <"$work/silences")"
{ read -r first; read -r second; } <"$work/silences"
((first >= heartbeat_ms && first < 2 * heartbeat_ms)) ||
    fail "first warning after $first ms of silence; expected [$heartbeat_ms, $((2 * heartbeat_ms)))"
((second >= 2 * heartbeat_ms && second < 3 * heartbeat_ms)) ||
    fail "second warning after $second ms of silence; expected [$((2 * heartbeat_ms)), $((3 * heartbeat_ms)))"

echo "PASS: 2 heartbeats during a 1 s OE gap ($first ms, $second ms of silence), none while trading"
