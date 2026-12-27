#!/usr/bin/env bash
#
# versions.sh - version-over-version comparison with the same C load generator.
#
# Builds the current tree plus the two newest historical releases from
# benchmark/versions.tsv (the latest three versions), then runs the four
# comparison workloads (keep-alive 1 conn, keep-alive 32 conns, keep-alive 32
# conns pipeline 16, close 32 conns) with one worker and both server and client
# pinned, exactly like compare.sh does for the libraries. Rows are recorded
# with label prefix "uhttp-vcmp-" so report.py can render them separately from
# the standard version table.
#
# Usage:
#   ./benchmark/versions.sh                 # record current + latest two historical
#   ./benchmark/versions.sh --report        # also regenerate the READMEs
#   ./benchmark/versions.sh --duration 3 --warmup 1 --repeats 2
#
# Options:
#   --quick           2s measured, 1s warmup per case
#   --duration SEC     measured seconds per case (default 5)
#   --warmup SEC       warmup seconds per case (default 1)
#   --repeats N        repetitions per case (default 3)
#   --base-port N      first port to use (default 19200)
#   --batch ID         batch identifier (default timestamp)
#   --no-pin           do not pin server/client to separate CPUs
#   --report           regenerate README tables after the run
#   --no-report        do not regenerate (default)
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BENCH="$ROOT/benchmark"
BUILD="$BENCH/build"
CSV="$BENCH/data/results.csv"
RAW_DIR="$BENCH/data/raw"
VERSIONS_FILE="$BENCH/versions.tsv"

DURATION="${DURATION:-5}"
WARMUP="${WARMUP:-1}"
REPEATS="${REPEATS:-3}"
BASE_PORT="${BASE_PORT:-19200}"
BATCH="${BATCH:-versions-$(date -u +%Y%m%dT%H%M%SZ)}"
PAYLOAD_BYTES="${PAYLOAD_BYTES:-1024}"
PIN=1
REPORT=0

usage() {
    sed -n '3,24p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --quick) DURATION=2; WARMUP=1; shift ;;
        --duration) DURATION="$2"; shift 2 ;;
        --warmup) WARMUP="$2"; shift 2 ;;
        --repeats) REPEATS="$2"; shift 2 ;;
        --base-port) BASE_PORT="$2"; shift 2 ;;
        --batch) BATCH="$2"; shift 2 ;;
        --no-pin) PIN=0; shift ;;
        --report) REPORT=1; shift ;;
        --no-report) REPORT=0; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "versions.sh: unknown argument: $1" >&2; exit 2 ;;
    esac
done

mkdir -p "$BUILD" "$RAW_DIR" "$(dirname "$CSV")"
PAYLOAD="$BUILD/payload-${PAYLOAD_BYTES}.txt"
head -c "$PAYLOAD_BYTES" /dev/zero | tr '\0' 'x' > "$PAYLOAD"

CUR_VER="$(tr -d '[:space:]' < "$ROOT/VERSION" 2>/dev/null || echo 0.0.0)"
CUR_REV="$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo -)"

# Resolve current + the latest two historical releases (skip duplicates of the
# current version). Never run more than three versions in one batch.
ENTRIES=()
HISTORY=()
if [ ! -f "$VERSIONS_FILE" ]; then
    echo "versions.sh: missing $VERSIONS_FILE" >&2
    exit 2
fi
while read -r ver rev _rest; do
    case "$ver" in ''|\#*) continue ;; esac
    if [ "$ver" = "$CUR_VER" ]; then
        continue
    fi
    HISTORY+=("$ver"$'\t'"$rev")
done < "$VERSIONS_FILE"
if [ "${#HISTORY[@]}" -gt 2 ]; then
    HISTORY=("${HISTORY[@]: -2}")
fi
for entry in "${HISTORY[@]}"; do
    ENTRIES+=("$entry")
done
ENTRIES+=("$CUR_VER"$'\t'"$CUR_REV")

echo "==> Version comparison on a $(nproc 2>/dev/null || echo 1)-CPU host, ${DURATION}s per case, batch $BATCH"
if [ "$PIN" -eq 1 ]; then
    echo "==> Pinning: server CPU 0, load generator CPU 1"
fi

# Serialize concurrent runs (post-commit hooks, manual runs).
exec 9>"$BUILD/.lock"
if command -v flock >/dev/null 2>&1; then
    if ! flock -w "${LOCK_WAIT:-0}" 9; then
        echo "versions.sh: another benchmark is in progress, skipping" >&2
        exit 0
    fi
fi

PORT="$BASE_PORT"
build_uhttp() {
    local ver="$1" rev="$2" port="$3" out="$4"
    local src="$BUILD/src-$ver.s" obj="$BUILD/uhttp-$ver.o"
    if [ "$ver" = "$CUR_VER" ]; then
        cp "$ROOT/uhttp.s" "$src"
    elif ! git -C "$ROOT" show "$rev:uhttp.s" > "$src" 2>/dev/null; then
        echo "versions.sh: cannot read uhttp.s at $rev for v$ver" >&2
        exit 1
    fi
    as --defsym SERVER_PORT="$port" --defsym WORKER_CORES=1 -o "$obj" "$src"
    ld -s -n --no-warn-rwx-segments -z noexecstack -o "$out" "$obj"
    rm -f "$obj"
}

run_case() {
    local ver="$1" rev="$2" bin="$3" port="$4" mode="$5" conns="$6" pipe="$7"
    local label="uhttp-vcmp-${ver}-${mode}-c${conns}-p${pipe}"
    local rep
    for ((rep = 0; rep < REPEATS; rep++)); do
        local args=(
            --bin "$bin" --port "$port" --target uhttp
            --version "$ver" --commit "$rev" --workers 1
            --label "$label" --batch "$BATCH"
            --mode "$mode" --pipeline "$pipe" --connections "$conns"
            --duration "$DURATION" --warmup "$WARMUP"
            --payload "$PAYLOAD" --csv "$CSV" --raw-dir "$RAW_DIR"
        )
        if [ "$PIN" -eq 1 ]; then
            args+=(--taskset-server 0 --taskset-client 1)
        fi
        rc=0
        "$BENCH/record.sh" "${args[@]}" || rc=$?
        if [ "$rc" -eq 3 ]; then
            echo "versions.sh: $label stalled, skipping this row" >&2
        elif [ "$rc" -ne 0 ]; then
            exit "$rc"
        fi
        sleep 0.15
    done
}

for entry in "${ENTRIES[@]}"; do
    ver="${entry%%$'\t'*}"
    rev="${entry#*$'\t'}"
    PORT=$((PORT + 1))
    bin="$BUILD/uhttp-vcmp-$ver-$PORT"
    build_uhttp "$ver" "$rev" "$PORT" "$bin"
    echo "==> v$ver @ $rev (port $PORT)"
    run_case "$ver" "$rev" "$bin" "$PORT" keepalive 1 1
    run_case "$ver" "$rev" "$bin" "$PORT" keepalive 32 1
    run_case "$ver" "$rev" "$bin" "$PORT" keepalive 32 16
    run_case "$ver" "$rev" "$bin" "$PORT" close 32 1
done

if [ "$REPORT" -eq 1 ]; then
    echo "==> Updating README tables"
    python3 "$BENCH/report.py" --target uhttp
fi
