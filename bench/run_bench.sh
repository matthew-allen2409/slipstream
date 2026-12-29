#!/usr/bin/env bash
# Reproducible tick-to-order benchmark run.
#
# Usage: bench/run_bench.sh [--no-build] [--quick] [--replay CSV] [--out DIR]
#   --no-build    use the existing build/bench binaries
#   --quick       fewer trades and microbenchmark repetitions (a smoke run, not for the README)
#   --replay CSV  also replay CSV in real time with md_client + oe_client (data/showcase_60s.csv
#                 takes a minute; data/QandT.csv about an hour)
#   --out DIR     where to write the logs (default bench/results/<UTC timestamp>)
#
# Runs, each with the processes pinned to their own physical cores:
#   1. machine info: CPU, kernel, governor, SMT, boot command line;
#   2. the per-stage microbenchmarks (slipstream_bench);
#   3. flood: flood_client as fast as it can go, then paced at $PACED_RATE trades/s. slipstream's
#      report gives tick-to-order; flood_client prints the client-side round trip;
#   4. optionally, the real-time CSV replay.
#
# Cores (environment overrides): SERVER_CPU=2, CLIENT_CPUS=4,6 (flood_client's sender and reader
# threads), BENCH_CPU=2. The defaults are separate physical P-cores on the i7-14700K this was
# written on (2-3, 4-5 and 6-7 are SMT pairs); check `lscpu -e` on another machine.
# For the steadiest numbers also set the governor to performance first:
#   sudo cpupower frequency-set -g performance
set -euo pipefail
cd "$(dirname "$0")/.."

SERVER_CPU="${SERVER_CPU:-2}"
CLIENT_CPUS="${CLIENT_CPUS:-4,6}"
BENCH_CPU="${BENCH_CPU:-2}"
FLOOD_TRADES="${FLOOD_TRADES:-500000}"
PACED_TRADES="${PACED_TRADES:-100000}"
PACED_RATE="${PACED_RATE:-20000}"
REPETITIONS=5

build=yes
replay=""
out=""
while (($#)); do
    case "$1" in
        --no-build) build=no; shift ;;
        --quick) FLOOD_TRADES=50000; PACED_TRADES=10000; REPETITIONS=1; shift ;;
        --replay) replay="${2:?--replay needs a CSV}"; shift 2 ;;
        --out) out="${2:?--out needs a directory}"; shift 2 ;;
        -h | --help) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "run_bench.sh: unknown option '$1'" >&2; exit 2 ;;
    esac
done

if [[ "$build" == yes ]]; then
    cmake --preset bench >/dev/null
    cmake --build --preset bench
fi

bin=build/bench
out="${out:-bench/results/$(date -u +%Y%m%dT%H%M%SZ)}"
mkdir -p "$out"
echo "writing logs to $out"

pids=()
cleanup() { for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done; }
trap cleanup EXIT

{
    echo "== machine =="
    echo "date        $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "commit      $(git rev-parse --short HEAD)$(git diff --quiet || echo ' (dirty)')"
    echo "kernel      $(uname -r)"
    lscpu | grep -E 'Model name|^CPU\(s\)|Thread\(s\) per core|MHz' || true
    echo "governor    $(cat /sys/devices/system/cpu/cpu"$SERVER_CPU"/cpufreq/scaling_governor 2>/dev/null || echo unknown)"
    echo "smt         $(cat /sys/devices/system/cpu/smt/active 2>/dev/null || echo unknown)"
    echo "cmdline     $(cat /proc/cmdline)"
    echo "pinning     slipstream cpu $SERVER_CPU, clients cpus $CLIENT_CPUS, microbench cpu $BENCH_CPU"
} | tee "$out/machine.txt"

echo
echo "== engine microbenchmarks =="
taskset -c "$BENCH_CPU" "$bin/bench/slipstream_bench" --benchmark_repetitions="$REPETITIONS" \
    --benchmark_report_aggregates_only=true | tee "$out/microbench.txt"

# Starts slipstream on free ports, pinned to SERVER_CPU, logging to $1. Sets md_port, oe_port and
# server_pid.
start_server() {
    local log="$1"
    taskset -c "$SERVER_CPU" "$bin/src/slipstream" --md-port 0 --oe-port 0 >"$log" 2>&1 &
    server_pid=$!
    pids+=("$server_pid")
    for _ in $(seq 50); do
        md_port="$(sed -n 's/^listening for market data on .*:\([0-9][0-9]*\)$/\1/p' "$log")"
        oe_port="$(sed -n 's/^listening for order entry on .*:\([0-9][0-9]*\)$/\1/p' "$log")"
        [[ -n "$md_port" && -n "$oe_port" ]] && return 0
        sleep 0.1
    done
    echo "run_bench.sh: slipstream did not start; see $log" >&2
    exit 1
}

# Prints the report's tick-to-order block from slipstream log $1.
show_latency() { sed -n '/^tick-to-order/,$p' "$1"; }

# flood NAME [flood_client options...]
flood() {
    local name="$1"
    shift
    echo
    echo "== flood: $name =="
    start_server "$out/$name.slipstream.txt"
    taskset -c "$CLIENT_CPUS" "$bin/bench/flood_client" --md-port "$md_port" --oe-port "$oe_port" \
        "$@" | tee "$out/$name.client.txt"
    wait "$server_pid"
    echo "-- slipstream"
    show_latency "$out/$name.slipstream.txt"
}

flood saturated --trades "$FLOOD_TRADES"
flood paced --trades "$PACED_TRADES" --rate "$PACED_RATE"

if [[ -n "$replay" ]]; then
    echo
    echo "== replay: $replay (real time) =="
    start_server "$out/replay.slipstream.txt"
    taskset -c "${CLIENT_CPUS%%,*}" "$bin/clients/md_client" --port "$md_port" --csv "$replay" \
        >"$out/replay.md.txt" 2>&1 &
    pids+=($!)
    taskset -c "${CLIENT_CPUS##*,}" "$bin/clients/oe_client" --port "$oe_port" --csv "$replay" \
        >"$out/replay.oe.txt" 2>&1 &
    pids+=($!)
    wait "$server_pid" || true
    show_latency "$out/replay.slipstream.txt"
fi

echo
echo "logs in $out"
