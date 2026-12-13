#!/usr/bin/env bash
# Runs a whole local session: slipstream plus both replay clients, with their output interleaved.
#
#   slipstream's lines print as they are ("session open", "md: ts=... vwap=..." with --verbose);
#   the clients' lines are prefixed [md_client] / [oe_client].
#
# Usage: ./run.sh [--preset NAME] [--csv PATH] [--build] [--verbose]
#   --preset NAME  CMake preset whose binaries to run (default debug: build/debug)
#   --csv PATH     replay file for both clients (default data/QandT.csv; the full file replays in
#                  real time and takes about an hour. tests/e2e/oe_client.csv takes under a second)
#   --build        build the preset first
#   --verbose      pass --verbose to slipstream: a line per SYNTH1 quote (ts, L1, VWAP) and trade
#
# Ctrl-C stops all three. Exits with slipstream's status.

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$root"

preset=debug
csv=data/QandT.csv
# slipstream's default ports.
md_port=14200
oe_port=14300
build=no
server_args=()

usage() { sed -n '2,14p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

while (($#)); do
    case "$1" in
        --preset) preset="${2:?--preset needs a value}"; shift 2 ;;
        --csv) csv="${2:?--csv needs a value}"; shift 2 ;;
        --build) build=yes; shift ;;
        -v | --verbose) server_args+=(--verbose); shift ;;
        -h | --help) usage; exit 0 ;;
        *) echo "run.sh: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

bin="$root/build/$preset"
if [[ "$build" == yes ]]; then
    cmake --build --preset "$preset"
fi

server="$bin/src/slipstream"
md_client="$bin/clients/md_client"
oe_client="$bin/clients/oe_client"
for exe in "$server" "$md_client" "$oe_client"; do
    [[ -x "$exe" ]] || {
        echo "run.sh: $exe not found; build first (or pass --build)" >&2
        exit 1
    }
done
[[ -f "$csv" ]] || { echo "run.sh: no such CSV: $csv" >&2; exit 1; }

pids=()
cleanup() {
    for pid in "${pids[@]}"; do
        kill "$pid" 2>/dev/null || true
    done
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# Runs a program in the background with each line of its stdout and stderr prefixed [NAME]. The
# program itself is the background job, so $! is its pid and killing that stops it. (A
# backgrounded pipeline would give a subshell's pid instead, and kill would miss the program.)
start_prefixed() {
    local name="$1"
    shift
    stdbuf -oL "$@" > >(sed -u "s/^/[$name] /") 2>&1 &
}

# stdbuf: slipstream prints through stdio, which buffers whole blocks when stdout is a pipe.
stdbuf -oL "$server" "${server_args[@]}" &
server_pid=$!
pids+=("$server_pid")

# The clients retry while nothing is listening yet, so they can start straight away.
start_prefixed md_client "$md_client" --port "$md_port" --csv "$csv"
md_pid=$!
start_prefixed oe_client "$oe_client" --port "$oe_port" --csv "$csv"
oe_pid=$!
pids+=("$md_pid" "$oe_pid")

alive() { kill -0 "$1" 2>/dev/null; }

# Wait for whichever finishes next until slipstream has. If both clients are gone while
# slipstream still runs (say they failed before connecting), it would wait for them forever.
while :; do
    finished=""
    wait -n -p finished "$server_pid" "$md_pid" "$oe_pid" && code=0 || code=$?
    if [[ "$finished" == "$server_pid" ]]; then
        status=$code
        break
    fi
    if ! alive "$md_pid" && ! alive "$oe_pid"; then
        echo "run.sh: both clients have exited; stopping slipstream" >&2
        kill "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
        status=1
        break
    fi
done
# Give the clients a few seconds to see the session end and print their summaries, then stop any
# still running (e.g. one that connected to something else holding the port and waits for OPEN).
for _ in $(seq 50); do
    alive "$md_pid" || alive "$oe_pid" || break
    sleep 0.1
done
cleanup
wait 2>/dev/null || true
exit "$status"
