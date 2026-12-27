#!/usr/bin/env bash
#
# profile.sh - sample one uhttp worker under load and report hot functions.
#
# Builds the current working tree with symbols, starts one worker pinned to
# CPU 0, drives it with the shared C load generator pinned to CPU 1, and
# samples the worker RIP with the ptrace sampler in profile.py. Nothing is
# written to results.csv and no README tables are changed.
#
# Usage:
#   ./benchmark/profile.sh
#   ./benchmark/profile.sh --quick
#   ./benchmark/profile.sh --duration 10 --connections 32 --pipeline 16
#   ./benchmark/profile.sh --mode close --top 15
#   ./benchmark/profile.sh --mode close --sites
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BENCH="$ROOT/benchmark"
BUILD="$BENCH/build"
PORT="${PORT:-18080}"
DURATION="${DURATION:-5}"
WARMUP="${WARMUP:-1}"
CONNECTIONS="${CONNECTIONS:-32}"
PIPELINE="${PIPELINE:-1}"
MODE="${MODE:-keepalive}"
INTERVAL_MS="${INTERVAL_MS:-1}"
TOP="${TOP:-25}"
PIN="${PIN:-1}"
PAYLOAD_BYTES="${PAYLOAD_BYTES:-1024}"
SITES=0

usage() {
    sed -n '3,16p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --quick) DURATION=2; WARMUP=1; shift ;;
        --port) PORT="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --warmup) WARMUP="$2"; shift 2 ;;
        --connections) CONNECTIONS="$2"; shift 2 ;;
        --pipeline) PIPELINE="$2"; shift 2 ;;
        --mode) MODE="$2"; shift 2 ;;
        --interval-ms) INTERVAL_MS="$2"; shift 2 ;;
        --top) TOP="$2"; shift 2 ;;
        --no-pin) PIN=0; shift ;;
        --payload-bytes) PAYLOAD_BYTES="$2"; shift 2 ;;
        --sites) SITES=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "profile.sh: unknown argument: $1" >&2; exit 2 ;;
    esac
done

case "$MODE" in
    keepalive|close) ;;
    *) echo "profile.sh: --mode must be keepalive or close" >&2; exit 2 ;;
esac

mkdir -p "$BUILD"
LOADGEN="$BUILD/loadgen"
if [ ! -x "$LOADGEN" ] || [ "$BENCH/loadgen.c" -nt "$LOADGEN" ]; then
    echo "==> Building load generator"
    gcc -O2 -Wall -Wextra -pthread -o "$LOADGEN" "$BENCH/loadgen.c" -lm
fi

PAYLOAD="$BUILD/profile-payload-${PAYLOAD_BYTES}.txt"
if [ ! -f "$PAYLOAD" ] || [ "$(stat -c%s "$PAYLOAD")" -ne "$PAYLOAD_BYTES" ]; then
    head -c "$PAYLOAD_BYTES" /dev/zero | tr '\0' 'x' > "$PAYLOAD"
fi

BIN="$BUILD/profile-server"
OBJ="$BUILD/profile-server.o"
echo "==> Building profile server (1 worker, unstripped)"
as --defsym SERVER_PORT="$PORT" --defsym WORKER_CORES=1 -o "$OBJ" "$ROOT/uhttp.s"
ld -n --no-warn-rwx-segments -z noexecstack -o "$BIN" "$OBJ"
rm -f "$OBJ"

LOG="$BUILD/profile-server.log"
JSON="$BUILD/profile-loadgen.json"
LOADLOG="$BUILD/profile-loadgen.log"
rm -f "$LOG" "$JSON" "$LOADLOG"

SERVER_CMD=("$BIN")
CLIENT_CMD=("$LOADGEN"
    --port "$PORT" --path "$PAYLOAD"
    --duration "$DURATION" --warmup "$WARMUP"
    --connections "$CONNECTIONS" --pipeline "$PIPELINE" --mode "$MODE"
    --server-pgid 0)
if [ "$PIN" -eq 1 ] && command -v taskset >/dev/null 2>&1; then
    if [ "$(nproc 2>/dev/null || echo 1)" -ge 2 ]; then
        SERVER_CMD=(taskset -c 0 "${SERVER_CMD[@]}")
        CLIENT_CMD=(taskset -c 1 "${CLIENT_CMD[@]}")
    fi
fi

SPID=""
LPID=""
cleanup() {
    if [ -n "$LPID" ]; then
        kill -TERM "$LPID" 2>/dev/null || true
    fi
    if [ -n "$SPID" ]; then
        kill -TERM -- "-$SPID" 2>/dev/null || kill -TERM "$SPID" 2>/dev/null || true
        wait "$SPID" 2>/dev/null || true
    fi
}
trap cleanup EXIT

echo "==> Starting server on port $PORT"
setsid "${SERVER_CMD[@]}" >"$LOG" 2>&1 </dev/null &
SPID=$!

WORKER=""
for _ in $(seq 1 100); do
    WORKER="$(pgrep -P "$SPID" 2>/dev/null | head -n 1 || true)"
    if [ -n "$WORKER" ]; then
        break
    fi
    sleep 0.05
done
if [ -z "$WORKER" ]; then
    echo "profile.sh: worker process did not appear; server log:" >&2
    cat "$LOG" >&2 || true
    exit 1
fi

# record.sh needs a real pgid; patch the argument after the server pid is known.
CLIENT_CMD=("${CLIENT_CMD[@]}")
for i in "${!CLIENT_CMD[@]}"; do
    if [ "${CLIENT_CMD[$i]}" = "--server-pgid" ]; then
        CLIENT_CMD[$((i + 1))]="$SPID"
    fi
done

echo "==> Load: ${DURATION}s ${MODE}, ${CONNECTIONS} connections, pipeline ${PIPELINE}"
"${CLIENT_CMD[@]}" >"$JSON" 2>"$LOADLOG" &
LPID=$!
sleep "$WARMUP"

echo "==> Sampling worker $WORKER (${INTERVAL_MS} ms interval)"
PROFILE_ARGS=(--pid "$WORKER" --binary "$BIN"
    --duration "$DURATION" --interval-ms "$INTERVAL_MS" --top "$TOP")
if [ "$SITES" -eq 1 ]; then
    PROFILE_ARGS+=(--sites)
fi
python3 "$BENCH/profile.py" "${PROFILE_ARGS[@]}"

if ! wait "$LPID"; then
    echo "profile.sh: load generator failed" >&2
    cat "$LOADLOG" >&2 || true
    cat "$LOG" >&2 || true
    exit 1
fi
LPID=""
cat "$LOADLOG"
