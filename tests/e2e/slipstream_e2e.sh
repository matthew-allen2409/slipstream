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
#   4. the report is printed.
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

# Port 0: the kernel picks free ports, and slipstream prints the ones it got. stdbuf, because
# stdout to a file is block-buffered and we read the ports while it runs.
stdbuf -oL timeout 30 "$slipstream" --symbol "$symbol" --vwap-window-ms "$window_ms" \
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

echo "PASS: $(wc -l <"$work/expected") $symbol quotes match the reference VWAP" \
    "($consumed consumed, $discarded discarded)"
