#!/usr/bin/env bash
#
# record.sh - start one server, drive it with the C load generator, and append
# one expanded metrics row to benchmark/data/results.csv.
#
# This is the shared workhorse for run.sh (uhttp vs itself) and compare.sh
# (uhttp vs Mongoose/libmicrohttpd). It never edits the READMEs; callers decide
# when to regenerate reports.
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BENCH="$ROOT/benchmark"
BUILD="$BENCH/build"
CSV="$BENCH/data/results.csv"
RAW_DIR="$BENCH/data/raw"
LOADGEN="$BUILD/loadgen"

BIN=""
PORT=""
TARGET="uhttp"
VERSION_LABEL=""
COMMIT=""
WORKERS=""
LIB_BYTES="0"
LABEL=""
BATCH="$(date -u +%Y%m%dT%H%M%SZ)"
MODE="keepalive"
PIPELINE="1"
CONNECTIONS="32"
DURATION="10"
WARMUP="2"
PAYLOAD=""
PAYLOAD_BYTES="1024"
TASKSET_SERVER=""
TASKSET_CLIENT=""
SERVER_ARGS=()

usage() {
    cat <<'EOF'
record.sh - run one benchmark case and append a row to results.csv.

Required:
  --bin PATH          server binary to start
  --port N            TCP port to listen on
  --target NAME       uhttp | mongoose | libmicrohttpd | ...
  --version V         version label
  --commit C          commit/version identifier (use "-" if unknown)
  --workers N         server workers/event loops (metadata)

Optional:
  --lib-bytes N       shared-library bytes used by the server (0 for static)
  --mode MODE         keepalive (default) or close
  --pipeline N        requests per batch (default 1)
  --connections N     concurrent connections (default 32)
  --duration SEC      measured seconds (default 10)
  --warmup SEC        warmup seconds (default 2)
  --payload PATH      file served by the server (default generated 1 KiB)
  --payload-bytes N   generated payload size (default 1024)
  --label NAME        case label (default derived from target/workers/mode)
  --batch ID          report batch id (default timestamp)
  --csv PATH          override results CSV
  --raw-dir DIR       override raw log/json directory
  --taskset-server C  pin the server with taskset -c C
  --taskset-client C  pin the load generator with taskset -c C
  --server-arg ARG    pass ARG to the server (repeatable)
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --bin) BIN="$2"; shift 2 ;;
        --port) PORT="$2"; shift 2 ;;
        --target) TARGET="$2"; shift 2 ;;
        --version) VERSION_LABEL="$2"; shift 2 ;;
        --commit) COMMIT="$2"; shift 2 ;;
        --workers) WORKERS="$2"; shift 2 ;;
        --lib-bytes) LIB_BYTES="$2"; shift 2 ;;
        --label) LABEL="$2"; shift 2 ;;
        --batch) BATCH="$2"; shift 2 ;;
        --mode) MODE="$2"; shift 2 ;;
        --pipeline) PIPELINE="$2"; shift 2 ;;
        --connections) CONNECTIONS="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --warmup) WARMUP="$2"; shift 2 ;;
        --payload) PAYLOAD="$2"; shift 2 ;;
        --payload-bytes) PAYLOAD_BYTES="$2"; shift 2 ;;
        --csv) CSV="$2"; shift 2 ;;
        --raw-dir) RAW_DIR="$2"; shift 2 ;;
        --taskset-server) TASKSET_SERVER="$2"; shift 2 ;;
        --taskset-client) TASKSET_CLIENT="$2"; shift 2 ;;
        --server-arg) SERVER_ARGS+=("$2"); shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "record.sh: unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$BIN" ] || [ -z "$PORT" ] || [ -z "$VERSION_LABEL" ] || [ -z "$COMMIT" ]; then
    echo "record.sh: --bin, --port, --version and --commit are required" >&2
    exit 2
fi
if [ ! -x "$BIN" ]; then
    echo "record.sh: server binary not executable: $BIN" >&2
    exit 2
fi
if [ -z "$WORKERS" ]; then
    WORKERS="1"
fi
LABEL="${LABEL:-${TARGET}-${WORKERS}w-${MODE}-c${CONNECTIONS}-p${PIPELINE}}"

mkdir -p "$BUILD" "$RAW_DIR" "$(dirname "$CSV")"

if [ -z "$PAYLOAD" ]; then
    PAYLOAD="/tmp/uhttp-bench-payload-${PAYLOAD_BYTES}.txt"
    head -c "$PAYLOAD_BYTES" /dev/zero | tr '\0' 'x' > "$PAYLOAD"
fi

if [ ! -x "$LOADGEN" ] || [ "$BENCH/loadgen.c" -nt "$LOADGEN" ]; then
    echo "==> Building load generator"
    gcc -O2 -Wall -Wextra -pthread -o "$LOADGEN" "$BENCH/loadgen.c" -lm
fi

STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
SAFE_VERSION="$(printf '%s' "$VERSION_LABEL" | tr -c 'A-Za-z0-9._-' '_')"
SAFE_COMMIT="$(printf '%s' "$COMMIT" | tr -c 'A-Za-z0-9._-' '_')"
SAFE_LABEL="$(printf '%s' "$LABEL" | tr -c 'A-Za-z0-9._-' '_')"
RAW_BASE="$RAW_DIR/${SAFE_VERSION}_${SAFE_COMMIT}_${SAFE_LABEL}_${STAMP}"
RAW_LOG="$RAW_BASE.log"
RAW_JSON="$RAW_BASE.json"
BIN_BYTES="$(stat -c%s "$BIN")"
PAYLOAD_BYTES_ACTUAL="$(stat -c%s "$PAYLOAD")"
HOST_CPUS="$(nproc 2>/dev/null || echo 1)"
HOST_MODEL="$(awk -F: '/model name/ {gsub(/^ +/, "", $2); print $2; exit}' /proc/cpuinfo 2>/dev/null || true)"
if [ -z "$HOST_MODEL" ]; then
    HOST_MODEL="$(uname -m)"
fi

SPID=""
cleanup() {
    if [ -n "$SPID" ]; then
        kill -TERM -- "-$SPID" 2>/dev/null || kill -TERM "$SPID" 2>/dev/null || true
    fi
}
trap cleanup EXIT

if [ -n "$TASKSET_SERVER" ]; then
    setsid taskset -c "$TASKSET_SERVER" "$BIN" "${SERVER_ARGS[@]}"         >"$RAW_LOG" 2>&1 </dev/null &
else
    setsid "$BIN" "${SERVER_ARGS[@]}" >"$RAW_LOG" 2>&1 </dev/null &
fi
SPID=$!

echo "==> [$LABEL] ${DURATION}s, ${CONNECTIONS} connections, ${PIPELINE} pipeline, ${MODE}"
LOADGEN_CMD=("$LOADGEN"
    --port "$PORT"
    --path "$PAYLOAD"
    --duration "$DURATION"
    --warmup "$WARMUP"
    --connections "$CONNECTIONS"
    --pipeline "$PIPELINE"
    --mode "$MODE"
    --server-pgid "$SPID")
if [ -n "$TASKSET_CLIENT" ]; then
    LOADGEN_CMD=(taskset -c "$TASKSET_CLIENT" "${LOADGEN_CMD[@]}")
fi
if ! "${LOADGEN_CMD[@]}" > "$RAW_JSON"; then
    echo "[-] load generator failed; server log:" >&2
    cat "$RAW_LOG" >&2 || true
    exit 1
fi

kill -TERM -- "-$SPID" 2>/dev/null || kill -TERM "$SPID" 2>/dev/null || true
SPID=""
sleep 0.1

python3 - "$CSV" "$RAW_JSON" "$VERSION_LABEL" "$COMMIT" "$TARGET" \
    "$WORKERS" "$LABEL" "$MODE" "$PIPELINE" "$BATCH" "$BIN_BYTES" \
    "$LIB_BYTES" "$PAYLOAD_BYTES_ACTUAL" "$HOST_CPUS" "$HOST_MODEL" <<'PY'
import csv, datetime, json, os, sys
(csv_path, metrics_path, version, commit, target, workers, label, mode,
 pipeline, batch, bin_bytes, lib_bytes, payload_bytes, host_cpus,
 host_model) = sys.argv[1:16]
m = json.load(open(metrics_path))
header = [
    "timestamp", "batch", "target", "version", "commit", "label", "mode",
    "workers", "threads", "procs", "connections", "pipeline", "duration_s",
    "requests", "requests_per_sec", "bytes", "errors",
    "latency_avg_ms", "latency_min_ms", "latency_p50_ms", "latency_p90_ms",
    "latency_p95_ms", "latency_p99_ms", "latency_p999_ms", "latency_max_ms",
    "latency_stddev_ms", "server_cpu_user_s", "server_cpu_sys_s",
    "server_cpu_total_s", "client_cpu_s", "rss_idle_kb", "rss_peak_kb",
    "binary_bytes", "lib_bytes", "tool", "payload_bytes", "host_cpus",
    "host_model",
]
row = {
    "timestamp": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "batch": batch,
    "target": target,
    "version": version,
    "commit": commit,
    "label": label,
    "mode": mode,
    "workers": workers,
    "threads": m.get("threads", ""),
    "procs": m.get("procs", ""),
    "connections": m["connections"],
    "pipeline": pipeline,
    "duration_s": m["duration_s"],
    "requests": m["requests"],
    "requests_per_sec": m["requests_per_sec"],
    "bytes": m["bytes"],
    "errors": m["errors"],
    "latency_avg_ms": m["latency_avg_ms"],
    "latency_min_ms": m["latency_min_ms"],
    "latency_p50_ms": m["latency_p50_ms"],
    "latency_p90_ms": m["latency_p90_ms"],
    "latency_p95_ms": m["latency_p95_ms"],
    "latency_p99_ms": m["latency_p99_ms"],
    "latency_p999_ms": m["latency_p999_ms"],
    "latency_max_ms": m["latency_max_ms"],
    "latency_stddev_ms": m["latency_stddev_ms"],
    "server_cpu_user_s": m["server_cpu_user_s"],
    "server_cpu_sys_s": m["server_cpu_sys_s"],
    "server_cpu_total_s": m["server_cpu_total_s"],
    "client_cpu_s": m["client_cpu_s"],
    "rss_idle_kb": m["rss_idle_kb"],
    "rss_peak_kb": m["rss_peak_kb"],
    "binary_bytes": bin_bytes,
    "lib_bytes": lib_bytes,
    "tool": "loadgen-c-epoll",
    "payload_bytes": payload_bytes,
    "host_cpus": host_cpus,
    "host_model": host_model,
}
exists = os.path.exists(csv_path) and os.path.getsize(csv_path) > 0
if m["requests_per_sec"] < 1000 and m["duration_s"] >= 1:
    print(
        "record.sh: stalled run ({rps:.0f} req/s over {d:.1f}s); not recording"
        .format(rps=m["requests_per_sec"], d=m["duration_s"]),
        file=sys.stderr,
    )
    sys.exit(3)
headers = header
if exists:
    with open(csv_path, newline="") as fh:
        headers = next(csv.reader(fh))
with open(csv_path, "a", newline="") as fh:
    w = csv.DictWriter(fh, fieldnames=headers)
    if not exists:
        w.writeheader()
    w.writerow({k: row.get(k, "") for k in headers})
print(
    "==> {label}: {rps} req/s · p50 {p50} ms · p95 {p95} ms · "
    "p99 {p99} ms · {err} errors".format(
        label=label, rps=m["requests_per_sec"], p50=m["latency_p50_ms"],
        p95=m["latency_p95_ms"], p99=m["latency_p99_ms"], err=m["errors"],
    )
)
PY
