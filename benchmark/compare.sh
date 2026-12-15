#!/usr/bin/env bash
#
# compare.sh - benchmark uhttp against two well-known C HTTP libraries.
#
# Engines:
#   uhttp           this repository (assembly, 1 or 4 worker processes)
#   mongoose        Cesanta Mongoose 7.24 (single event loop)
#   libmicrohttpd   GNU libmicrohttpd 1.0.1 (internal epoll thread)
#
# The fair comparison uses one event loop / one worker for every engine, with
# the server pinned to CPU 0 and the load generator to CPU 1. A separate row
# shows uhttp's default 4-worker configuration unpinned.
#
# Dependencies are fetched at pinned versions by third_party/fetch.sh; nothing
# is vendored. See benchmark/README.md for the caveats.
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BENCH="$ROOT/benchmark"
BUILD="$BENCH/build"
TP="$BENCH/third_party"
SERVER_SRC="$BENCH/servers"
CSV="$BENCH/data/results.csv"
RAW_DIR="$BENCH/data/raw"

DURATION="${DURATION:-5}"
WARMUP="${WARMUP:-1}"
REPEATS="${REPEATS:-3}"
BASE_PORT="${BASE_PORT:-18200}"
PAYLOAD_BYTES="${PAYLOAD_BYTES:-1024}"
BATCH="${BATCH:-$(date -u +%Y%m%dT%H%M%SZ)}"
PIN=1
REPORT=0

usage() {
    cat <<'EOF'
compare.sh - uhttp vs Mongoose vs libmicrohttpd, expanded metrics.

  --quick            2s measured, 1s warmup
  --duration SEC     measured seconds per case (default 5)
  --warmup SEC       warmup seconds per case (default 1)
  --repeats N        repetitions per case (default 3; report uses the median)
  --base-port N      first port to use (default 18200)
  --no-pin           do not pin server/client to separate CPUs
  --report           regenerate README tables after the run
  --no-report        do not regenerate (default)
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --quick) DURATION=2; WARMUP=1; shift ;;
        --duration) DURATION="$2"; shift 2 ;;
        --warmup) WARMUP="$2"; shift 2 ;;
        --repeats) REPEATS="$2"; shift 2 ;;
        --base-port) BASE_PORT="$2"; shift 2 ;;
        --no-pin) PIN=0; shift ;;
        --report) REPORT=1; shift ;;
        --no-report) REPORT=0; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "compare.sh: unknown argument: $1" >&2; exit 2 ;;
    esac
done

mkdir -p "$BUILD" "$RAW_DIR"

if [ ! -f "$TP/env.sh" ]; then
    "$TP/fetch.sh"
fi
# shellcheck disable=SC1090
source "$TP/env.sh"

PAYLOAD="$BUILD/payload-${PAYLOAD_BYTES}.txt"
head -c "$PAYLOAD_BYTES" /dev/zero | tr '\0' 'x' > "$PAYLOAD"

UHTTP_VERSION="$(tr -d '[:space:]' < "$ROOT/VERSION" 2>/dev/null || echo 0.0.0)"
UHTTP_COMMIT="$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo -)"
if [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ]; then
    UHTTP_COMMIT="${UHTTP_COMMIT}+dirty"
fi

# ---------------------------------------------------------------------------
# Build comparison servers
# ---------------------------------------------------------------------------
echo "==> Building Mongoose $MONGOOSE_VERSION server"
gcc -O2 -I"$MONGOOSE_DIR" -o "$BUILD/mongoose_server" \
    "$SERVER_SRC/mongoose_server.c" "$MONGOOSE_DIR/mongoose.c" -pthread -lm

echo "==> Building libmicrohttpd $MHD_VERSION server"
if [ "$MHD_MODE" = "system" ]; then
    MHD_CFLAGS="$(pkg-config --cflags libmicrohttpd)"
    MHD_LIBS="$(pkg-config --libs libmicrohttpd)"
    # shellcheck disable=SC2086
    gcc -O2 $MHD_CFLAGS -o "$BUILD/mhd_server" "$SERVER_SRC/mhd_server.c" $MHD_LIBS
else
    gcc -O2 -I"$MHD_INCLUDE" -L"$MHD_LIBDIR" \
        -Wl,-rpath,"$MHD_LIBDIR" -o "$BUILD/mhd_server" \
        "$SERVER_SRC/mhd_server.c" -lmicrohttpd
fi

MHD_LIB_BYTES=0
if [ -e "$MHD_LIBDIR/libmicrohttpd.so" ]; then
    MHD_LIB_BYTES="$(stat -Lc%s "$MHD_LIBDIR/libmicrohttpd.so")"
fi

if ! grep -q '\.ifndef SERVER_PORT' "$ROOT/uhttp.s"; then
    echo "compare.sh: uhttp.s does not support SERVER_PORT/WORKER_CORES" >&2
    exit 1
fi

build_uhttp() {
    local port="$1" workers="$2" out="$3"
    as --defsym SERVER_PORT="$port" --defsym WORKER_CORES="$workers" \
        -o "$BUILD/uhttp-$port.o" "$ROOT/uhttp.s"
    ld -s -n --no-warn-rwx-segments -z noexecstack \
        -o "$out" "$BUILD/uhttp-$port.o"
    rm -f "$BUILD/uhttp-$port.o"
}

PORT="$BASE_PORT"
run_case_once() {
    local engine="$1" workers="$2" mode="$3" conns="$4" pipeline="$5"
    local pin="$6"
    local port="$PORT"
    PORT=$((PORT + 1))

    local bin version commit label target lib_bytes
    local -a server_args=()

    case "$engine" in
        uhttp)
            bin="$BUILD/uhttp-$port"
            build_uhttp "$port" "$workers" "$bin"
            version="$UHTTP_VERSION"
            commit="$UHTTP_COMMIT"
            target="uhttp"
            lib_bytes=0
            label="uhttp-compare-${workers}w-${mode}-c${conns}-p${pipeline}"
            ;;
        mongoose)
            bin="$BUILD/mongoose_server"
            version="$MONGOOSE_VERSION"
            commit="-"
            target="mongoose"
            lib_bytes=0
            label="mongoose-1t-${mode}-c${conns}-p${pipeline}"
            server_args=(--server-arg "$port")
            ;;
        libmicrohttpd)
            bin="$BUILD/mhd_server"
            version="$MHD_VERSION"
            commit="-"
            target="libmicrohttpd"
            lib_bytes="$MHD_LIB_BYTES"
            label="mhd-1t-${mode}-c${conns}-p${pipeline}"
            server_args=(--server-arg "$port" --server-arg "$PAYLOAD")
            ;;
        *)
            echo "compare.sh: unknown engine $engine" >&2
            exit 2
            ;;
    esac

    local -a args=(
        --bin "$bin"
        --port "$port"
        --target "$target"
        --version "$version"
        --commit "$commit"
        --workers "$workers"
        --lib-bytes "$lib_bytes"
        --label "$label"
        --batch "$BATCH"
        --mode "$mode"
        --pipeline "$pipeline"
        --connections "$conns"
        --duration "$DURATION"
        --warmup "$WARMUP"
        --payload "$PAYLOAD"
        --csv "$CSV"
        --raw-dir "$RAW_DIR"
    )
    if [ "$pin" -eq 1 ]; then
        args+=(--taskset-server 0 --taskset-client 1)
    fi
    args+=("${server_args[@]}")
    local attempt=0 rc=0
    while :; do
        if "$BENCH/record.sh" "${args[@]}"; then
            return 0
        fi
        rc=$?
        if [ "$rc" -ne 3 ]; then
            return "$rc"
        fi
        attempt=$((attempt + 1))
        if [ "$attempt" -ge 5 ]; then
            echo "compare.sh: case stalled 5 times in a row, giving up" >&2
            return 3
        fi
        echo "compare.sh: stalled case, retrying (attempt $attempt)" >&2
    done
}

run_case() {
    local rep
    for ((rep = 0; rep < REPEATS; rep++)); do
        run_case_once "$@"
    done
}

echo "==> Comparing on a $(nproc)-CPU host, ${DURATION}s per case, batch $BATCH"
if [ "$PIN" -eq 1 ]; then
    echo "==> Pinning: server CPU 0, load generator CPU 1 (single event loop)"
fi

for engine in uhttp mongoose libmicrohttpd; do
    workers=1
    run_case "$engine" "$workers" keepalive 1 1 "$PIN"
    run_case "$engine" "$workers" keepalive 32 1 "$PIN"
    run_case "$engine" "$workers" keepalive 32 16 "$PIN"
    run_case "$engine" "$workers" close 32 1 "$PIN"
done

echo "==> uhttp default: 4 workers, unpinned"
run_case uhttp 4 keepalive 32 1 0

if [ "$REPORT" -eq 1 ]; then
    echo "==> Updating README tables"
    python3 "$BENCH/report.py" --target uhttp --batch "$BATCH"
fi
