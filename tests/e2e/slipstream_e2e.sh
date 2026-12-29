#!/usr/bin/env bash
# End-to-end test for slipstream (M2 ticket 11): the three real programs, and an independent
# check of the rolling VWAP.
#
# Starts slipstream on free ports with --verbose and a 200 ms window, runs md_client and
# oe_client against it on a small all-symbols fixture, and checks that:
#   1. slipstream's per-quote trace (ts, L1, VWAP) matches vwap_reference.py, which recomputes
#      the spec's VWAP straight from the CSV, from scratch at every quote;
#   2. only --symbol quotes reached the engine: the report's consumed/discarded counts match;
#   3. both clients got OPEN (each replayed its whole file) and all three programs exit 0;
#   4. the report is printed;
#   5. every --symbol trade was answered with exactly one NewOrder (M3 ticket 6): the OE client
#      printed one per --symbol trade slipstream consumed, none for other symbols, with order IDs 1, 2, 3, ... in
#      order, each matching slipstream's own --verbose decision line;
#   6. no heartbeat: the OE client is never silent for 5 s;
#   7. the report has tick-to-order p50/p99/p99.9 lines and one latency sample per NewOrder.
#
# Usage: tests/e2e/slipstream_e2e.sh [BUILD_DIR]
#   BUILD_DIR defaults to build/debug. Build it first: cmake --build --preset debug
# Also registered with ctest as `e2e.slipstream`.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
build="${1:-$root/build/debug}"

slipstream="$build/src/slipstream"
md_client="$build/clients/md_client"
oe_client="$build/clients/oe_client"
fixture="$here/slipstream.csv"
symbol=SYNTH1
window_ms=200

for bin in "$slipstream" "$md_client" "$oe_client"; do
    [[ -x "$bin" ]] || { echo "FAIL: $bin not found; build first" >&2; exit 1; }
done
command -v python3 >/dev/null || { echo "FAIL: python3 is needed for the VWAP reference" >&2; exit 1; }

work="$(mktemp -d)"
pids=()
cleanup() {
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    rm -rf "$work"
}
trap cleanup EXIT

fail() {
    echo "FAIL: $*" >&2
    for log in slipstream.out slipstream.err md.out md.err oe.out oe.err; do
        [[ -s "$work/$log" ]] && { echo "--- $log" >&2; cat "$work/$log" >&2; }
    done
    exit 1
}

# Port 0: the kernel picks free ports, and slipstream prints (and flushes) the ones it got.
timeout 30 "$slipstream" --symbol "$symbol" --vwap-window-ms "$window_ms" \
    --md-port 0 --oe-port 0 --verbose >"$work/slipstream.out" 2>"$work/slipstream.err" &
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

timeout 30 "$md_client" --port "$md_port" --csv "$fixture" >"$work/md.out" 2>"$work/md.err" &
md_pid=$!
timeout 30 "$oe_client" --port "$oe_port" --csv "$fixture" >"$work/oe.out" 2>"$work/oe.err" &
oe_pid=$!
pids+=("$md_pid" "$oe_pid")

wait "$server_pid" || fail "slipstream exited with status $?"
wait "$md_pid" || fail "md_client exited with status $?"
wait "$oe_pid" || fail "oe_client exited with status $?"
pids=()

# 1. The trace, against the independent reference.
python3 "$here/vwap_reference.py" "$fixture" "$symbol" "$window_ms" >"$work/reference"
grep '^md: ' "$work/reference" >"$work/expected"
grep '^md: ' "$work/slipstream.out" >"$work/actual" || true
diff -u "$work/expected" "$work/actual" >"$work/diff" ||
    { cat "$work/diff" >&2; fail "slipstream's VWAP trace differs from vwap_reference.py"; }

# 2. Symbol filtering, from the report.
read -r _ consumed discarded < <(grep '^counts: ' "$work/reference")
grep -qx "quotes  *$consumed consumed, $discarded discarded (other symbols)" "$work/slipstream.out" ||
    fail "report should show $consumed quotes consumed and $discarded discarded"

# 3. Both clients started on OPEN and replayed the whole file.
rows="$(grep -vc '^#' "$fixture")"
grep -q "Rows read: $rows" "$work/md.err" || fail "md_client did not replay all $rows rows"
grep -q "Rows read: $rows" "$work/oe.err" || fail "oe_client did not replay all $rows rows"

# 4. The report.
grep -qx '=== SLIPSTREAM EXECUTION REPORT ===' "$work/slipstream.out" || fail "no report printed"
grep -q '^rolling VWAP  ' "$work/slipstream.out" || fail "report has no rolling VWAP line"
for p in p50 p99 p99.9; do
    grep -Eq "^tick-to-order $p +[0-9]+\.[0-9] us$" "$work/slipstream.out" ||
        fail "report has no tick-to-order $p line"
done

# 5. One NewOrder per --symbol trade slipstream consumed, received by the OE client. Counted from
#    the report, not the fixture: the session ends when the first client finishes (Assumption
#    13), so trades after the last quote are never sent.
trades="$(sed -n 's/^trades  *\([0-9]*\) consumed.*/\1/p' "$work/slipstream.out")"
[[ -n "$trades" && "$trades" -gt 0 ]] || fail "report shows no $symbol trades consumed"
grep '^NewOrder{' "$work/oe.out" >"$work/orders" || true
[[ "$(wc -l <"$work/orders")" -eq "$trades" ]] ||
    fail "expected $trades NewOrders (one per $symbol trade consumed), oe_client printed $(wc -l <"$work/orders")"
# One tick-to-order sample per NewOrder.
grep -qx "latency samples  *$trades" "$work/slipstream.out" ||
    fail "report should show $trades latency samples (one per NewOrder)"
grep -v "^NewOrder{id=[0-9]* $symbol " "$work/orders" >"$work/other" &&
    fail "NewOrder for a symbol other than $symbol: $(head -1 "$work/other")"
sed 's/^NewOrder{id=\([0-9]*\) .*/\1/' "$work/orders" >"$work/ids"
seq 1 "$trades" | diff -u - "$work/ids" >"$work/diff" ||
    { cat "$work/diff" >&2; fail "order IDs should be 1..$trades in order"; }
# Each order's ID, status and trade ID as slipstream decided them, and as the client got them.
sed -n 's/^oe: trade=\([-0-9]*\) .* -> order=\([0-9]*\) \([AR]\).*/\2 \3 \1/p' \
    "$work/slipstream.out" >"$work/decided"
sed 's/^NewOrder{id=\([0-9]*\) .* status=\([AR]\) .* trade_id=\([-0-9]*\) .*/\1 \2 \3/' \
    "$work/orders" >"$work/received"
diff -u "$work/decided" "$work/received" >"$work/diff" ||
    { cat "$work/diff" >&2; fail "the NewOrders received differ from slipstream's decisions"; }

# 6. Trades are never 5 s apart here, so no heartbeat (M3 ticket 8).
grep -q '^Heartbeat' "$work/oe.out" && fail "unexpected heartbeat: no 5 s OE silence in this fixture"

echo "PASS: $(wc -l <"$work/expected") $symbol quotes match the reference VWAP" \
    "($consumed consumed, $discarded discarded); $trades trades answered with NewOrders"
