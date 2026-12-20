#!/usr/bin/env bash
#
# hey.sh - standard-client cross-check with `hey`.
#
# Runs the same three engines as compare.sh but drives them with `hey` instead
# of the bundled C load generator, so the numbers can be sanity-checked with a
# widely used external tool. Only the cases `hey` supports are run:
# keep-alive (1 and 32 connections) and close (32 connections).
#
# Rows are appended to benchmark/data/results.csv with tool="hey" and a
# separate batch, so report.py can render a dedicated section.
#
# requires: hey (go install github.com/rakyll/hey@latest)
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BENCH="$ROOT/benchmark"
BUILD="$BENCH/build"
TP="$BENCH/third_party"
SERVER_SRC="$BENCH/servers"
CSV="$BENCH/data/results.csv"
RAW_DIR="$BENCH/data/raw"

DURATION="${DURATION:-8}"
BASE_PORT="${BASE_PORT:-18300}"
REPEATS="${REPEATS:-3}"
PAYLOAD_BYTES="${PAYLOAD_BYTES:-1024}"
BATCH="${BATCH:-hey-$(date -u +%Y%m%dT%H%M%SZ)}"

usage() {
    cat <<'EOF'
hey.sh - cross-check the engines with the standard `hey` tool.

  --duration SEC   measured seconds per case (default 8)
  --repeats N      repetitions per engine/case (default 3)
  --base-port N    first port to use (default 18300)
  --batch ID       result batch id (default timestamp)
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --duration) DURATION="$2"; shift 2 ;;
        --repeats) REPEATS="$2"; shift 2 ;;
        --base-port) BASE_PORT="$2"; shift 2 ;;
        --batch) BATCH="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "hey.sh: unknown argument: $1" >&2; exit 2 ;;
    esac
done

if ! command -v hey >/dev/null 2>&1; then
    echo "hey.sh: 'hey' not found (go install github.com/rakyll/hey@latest)" >&2
    exit 1
fi

mkdir -p "$BUILD" "$RAW_DIR"
[ -f "$TP/env.sh" ] || "$TP/fetch.sh"
# shellcheck disable=SC1090
source "$TP/env.sh"

PAYLOAD="$BUILD/payload-${PAYLOAD_BYTES}.txt"
head -c "$PAYLOAD_BYTES" /dev/zero | tr '\0' 'x' > "$PAYLOAD"

UHTTP_VERSION="$(tr -d '[:space:]' < "$ROOT/VERSION" 2>/dev/null || echo 0.0.0)"

echo "==> Building comparison servers"
gcc -O2 -I"$MONGOOSE_DIR" -o "$BUILD/mongoose_server" \
    "$SERVER_SRC/mongoose_server.c" "$MONGOOSE_DIR/mongoose.c" -pthread -lm
if [ "$MHD_MODE" = "system" ]; then
    # shellcheck disable=SC2046
    gcc -O2 $(pkg-config --cflags libmicrohttpd) -o "$BUILD/mhd_server" \
        "$SERVER_SRC/mhd_server.c" $(pkg-config --libs libmicrohttpd)
else
    gcc -O2 -I"$MHD_INCLUDE" -L"$MHD_LIBDIR" \
        -Wl,-rpath,"$MHD_LIBDIR" -o "$BUILD/mhd_server" \
        "$SERVER_SRC/mhd_server.c" -lmicrohttpd
fi
MHD_LIB_BYTES=0
[ -e "$MHD_LIBDIR/libmicrohttpd.so" ] && \
    MHD_LIB_BYTES="$(stat -Lc%s "$MHD_LIBDIR/libmicrohttpd.so")"

build_uhttp() {
    local port="$1" workers="$2" out="$3"
    as --defsym SERVER_PORT="$port" --defsym WORKER_CORES="$workers" \
        -o "$BUILD/uhttp-$port.o" "$ROOT/uhttp.s"
    ld -s -n --no-warn-rwx-segments -z noexecstack \
        -o "$out" "$BUILD/uhttp-$port.o"
    rm -f "$BUILD/uhttp-$port.o"
}

HOST_CPUS="$(nproc 2>/dev/null || echo 1)"
HOST_MODEL="$(awk -F: '/model name/ {gsub(/^ +/, "", $2); print $2; exit}' \
    /proc/cpuinfo 2>/dev/null || true)"
[ -n "$HOST_MODEL" ] || HOST_MODEL="$(uname -m)"

PORT="$BASE_PORT"
run_case() {
    local engine="$1" mode="$2" conns="$3"
    local port="$PORT"; PORT=$((PORT + 1))

    local bin target version commit lib_bytes
    local -a sargs=()
    case "$engine" in
        uhttp)
            bin="$BUILD/uhttp-hey-$port"; build_uhttp "$port" 1 "$bin"
            target="uhttp"; version="$UHTTP_VERSION"; commit=""; lib_bytes=0 ;;
        mongoose)
            bin="$BUILD/mongoose_server"
            target="mongoose"; version="$MONGOOSE_VERSION"; commit="-"; lib_bytes=0
            sargs=("$port") ;;
        libmicrohttpd)
            bin="$BUILD/mhd_server"
            target="libmicrohttpd"; version="$MHD_VERSION"; commit="-"
            lib_bytes="$MHD_LIB_BYTES"; sargs=("$port" "$PAYLOAD") ;;
        *) echo "hey.sh: unknown engine $engine" >&2; exit 2 ;;
    esac

    local label="${target}-hey-${mode}-c${conns}-p1"
    local raw="$RAW_DIR/${target}_${mode}_c${conns}_${port}.hey"
    local rep attempt rc
    for ((rep = 0; rep < REPEATS; rep++)); do
        for attempt in 1 2 3 4 5; do
            local log="$RAW_DIR/hey-server-$port.log"
            setsid taskset -c 0 "$bin" "${sargs[@]}" >"$log" 2>&1 </dev/null &
            local spid=$!
            sleep 0.5
            local heyout="$RAW_DIR/${label}-${port}-${rep}.txt"
            local extra=()
            [ "$mode" = "close" ] && extra=(-disable-keepalive)
            if taskset -c 1 hey -z "${DURATION}s" -c "$conns" "${extra[@]}" \
                    "http://127.0.0.1:$port$PAYLOAD" >"$heyout" 2>&1; then
                kill -TERM -- "-$spid" 2>/dev/null || true
                if python3 "$BENCH/hey_record.py" "$CSV" "$heyout" "$BATCH" \
                    "$target" "$version" "$commit" "$label" "$mode" \
                    "$conns" "$bin" "$lib_bytes" "$PAYLOAD_BYTES" \
                    "$HOST_CPUS" "$HOST_MODEL" "$DURATION"; then
                    rc=0
                else
                    rc=1
                fi
            else
                kill -TERM -- "-$spid" 2>/dev/null || true
                rc=1
            fi
            sleep 0.2
            [ "$rc" -eq 0 ] && break
            echo "hey.sh: retrying $label" >&2
        done
    done
}

echo "==> hey cross-check · ${DURATION}s per case · batch $BATCH"
for engine in uhttp mongoose libmicrohttpd; do
    run_case "$engine" keepalive 1
    run_case "$engine" keepalive 32
    run_case "$engine" close 32
done
echo "==> done; run: python3 benchmark/report.py"
