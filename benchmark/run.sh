#!/usr/bin/env bash
#
# run.sh - benchmark the current uhttp version and record the result.
#
# Each invocation appends one row to benchmark/data/results.csv. Runs are
# aggregated by version when the README report is generated, so you get a
# "current version vs previous versions" view.
#
# Build the current working tree:
#   ./benchmark/run.sh
#
# Build & benchmark an older revision under its own version label:
#   ./benchmark/run.sh --rev <git-rev> --version 0.0.0
#
# Profile the current working tree instead of recording a benchmark row:
#   ./benchmark/run.sh --profile
#
# Common overrides (env or flags):
#   PORT=18080 DURATION=10 WARMUP=2 CONNECTIONS=32 PIPELINE=1 WORKERS=4
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BENCH="$ROOT/benchmark"
CSV="$BENCH/data/results.csv"
RAW_DIR="$BENCH/data/raw"
BUILD="$BENCH/build"

PORT="${PORT:-18080}"
DURATION="${DURATION:-10}"
WARMUP="${WARMUP:-2}"
CONNECTIONS="${CONNECTIONS:-32}"
PIPELINE="${PIPELINE:-1}"
MODE="${MODE:-keepalive}"
WORKERS="${WORKERS:-2}"
TARGET="${TARGET:-uhttp}"
PAYLOAD_BYTES="${PAYLOAD_BYTES:-1024}"
LABEL="${LABEL:-}"
BATCH="${BATCH:-$(date -u +%Y%m%dT%H%M%SZ)}"
TASKSET_SERVER="${TASKSET_SERVER:-}"
TASKSET_CLIENT="${TASKSET_CLIENT:-}"
REV=""
VERSION_LABEL=""
REPORT=1
PRINT_VERSION=0
PROFILE=0
PAYLOAD="/tmp/uhttp-bench-payload.txt"

usage() {
    cat <<'USAGE'
run.sh - benchmark uhttp and record expanded metrics.

One row per run is appended to benchmark/data/results.csv with throughput,
full latency percentiles, server CPU/RSS, and binary size.

Build the current working tree:
  ./benchmark/run.sh

Benchmark an older revision under its own version label:
  ./benchmark/run.sh --rev <git-rev> --version 0.0.0

Useful overrides (env or flags):
  PORT=18080 DURATION=10 WARMUP=2 CONNECTIONS=32 PIPELINE=1
  MODE=keepalive|close WORKERS=4 TARGET=uhttp PAYLOAD_BYTES=1024

  --mode MODE        keepalive (default) or close
  --pipeline N       requests per batch (default 1)
  --connections N    concurrent connections (default 32)
  --batch ID         group related runs in the report (default timestamp)
  --label NAME       label for this case (default derived)
  --no-report        record the row without regenerating README tables
  --profile          profile the current working tree (no CSV row or report)
USAGE
}

while [ $# -gt 0 ]; do
    case "$1" in
        --port) PORT="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --warmup) WARMUP="$2"; shift 2 ;;
        --connections) CONNECTIONS="$2"; shift 2 ;;
        --pipeline) PIPELINE="$2"; shift 2 ;;
        --mode) MODE="$2"; shift 2 ;;
        --label) LABEL="$2"; shift 2 ;;
        --batch) BATCH="$2"; shift 2 ;;
        --taskset-server) TASKSET_SERVER="$2"; shift 2 ;;
        --taskset-client) TASKSET_CLIENT="$2"; shift 2 ;;
        --workers) WORKERS="$2"; shift 2 ;;
        --target) TARGET="$2"; shift 2 ;;
        --rev) REV="$2"; shift 2 ;;
        --version) VERSION_LABEL="$2"; shift 2 ;;
        --report) REPORT=1; shift ;;
        --print-version) PRINT_VERSION=1; shift ;;
        --no-report) REPORT=0; shift ;;
        --profile) PROFILE=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [ "$PROFILE" -eq 1 ]; then
    if [ -n "$REV" ]; then
        echo "run.sh: --profile only supports the current working tree" >&2
        exit 2
    fi
    exec "$BENCH/profile.sh" \
        --port "$PORT" --duration "$DURATION" --warmup "$WARMUP" \
        --connections "$CONNECTIONS" --pipeline "$PIPELINE" --mode "$MODE" \
        --payload-bytes "$PAYLOAD_BYTES"
fi

mkdir -p "$BUILD" "$RAW_DIR" "$(dirname "$CSV")"
head -c "$PAYLOAD_BYTES" /dev/zero | tr '\0' 'x' > "$PAYLOAD"

# ---------------------------------------------------------------------------
# Version resolution
#
# The version is taken from the branch name (e.g. v0.2.0, release/0.2.0,
# 0.2.0-rc1).  When the branch does not look like a version (main, develop,
# feature/*) we fall back to the VERSION file.  In CI the checkout is usually
# detached, so GITHUB_REF_NAME / GITHUB_HEAD_REF are used as the branch.
# ---------------------------------------------------------------------------
normalize_version() {
    local v="$1"
    v="${v#refs/heads/}"; v="${v#refs/tags/}"
    v="${v#release/}"; v="${v#release-}"
    v="${v#hotfix/}"; v="${v#hotfix-}"
    v="${v#version/}"; v="${v#version-}"
    case "$v" in
        v[0-9]*) v="${v#v}" ;;
    esac
    printf '%s\n' "$v"
}

is_version() {
    printf '%s' "$1" | grep -Eq '^[0-9]+(\.[0-9]+)+([._+-][0-9A-Za-z]+)*$'
}

current_branch() {
    local branch=""
    branch="$(git -C "$ROOT" symbolic-ref -q --short HEAD 2>/dev/null || true)"
    if [ -z "$branch" ]; then
        branch="${GITHUB_REF_NAME:-${GITHUB_HEAD_REF:-}}"
    fi
    printf '%s\n' "$branch"
}

BRANCH="$(current_branch)"

if [ -z "$VERSION_LABEL" ]; then
    if [ -n "$BRANCH" ]; then
        candidate="$(normalize_version "$BRANCH")"
        if is_version "$candidate"; then
            VERSION_LABEL="$candidate"
        fi
    fi
fi

if [ -z "$VERSION_LABEL" ] && [ -n "$REV" ]; then
    if tag="$(git -C "$ROOT" describe --tags --exact-match "$REV" 2>/dev/null)"; then
        candidate="$(normalize_version "$tag")"
        is_version "$candidate" && VERSION_LABEL="$candidate"
    fi
    if [ -z "$VERSION_LABEL" ]; then
        VERSION_LABEL="$(git -C "$ROOT" show "$REV:VERSION" 2>/dev/null | tr -d '[:space:]' || true)"
    fi
fi

if [ -z "$VERSION_LABEL" ]; then
    if [ -f "$ROOT/VERSION" ]; then
        VERSION_LABEL="$(tr -d '[:space:]' < "$ROOT/VERSION")"
    else
        VERSION_LABEL="0.0.0"
    fi
fi

if [ "$PRINT_VERSION" -eq 1 ]; then
    printf '%s\n' "$VERSION_LABEL"
    exit 0
fi

# Serialize concurrent runs (e.g. overlapping post-commit hooks).
exec 9>"$BUILD/.lock"
if command -v flock >/dev/null 2>&1; then
    if ! flock -w "${LOCK_WAIT:-0}" 9; then
        echo "benchmark: another run is in progress, skipping" >&2
        exit 0
    fi
fi

WORKTREE=""
cleanup() {
    if [ -n "${SPID:-}" ]; then
        kill -TERM -- "-$SPID" 2>/dev/null || kill -TERM "$SPID" 2>/dev/null || true
    fi
    if [ -n "$WORKTREE" ]; then
        git -C "$ROOT" worktree remove --force "$WORKTREE" 2>/dev/null || true
    fi
}
trap cleanup EXIT

# ---------------------------------------------------------------------------
# Resolve source tree (current working tree or an older revision)
# ---------------------------------------------------------------------------
SRC="$ROOT/uhttp.s"
if [ -n "$REV" ]; then
    COMMIT="$(git -C "$ROOT" rev-parse --short "$REV")"
    WORKTREE="$BUILD/src-$COMMIT"
    git -C "$ROOT" worktree add --detach --force "$WORKTREE" "$REV" >/dev/null
    SRC="$WORKTREE/uhttp.s"
else
    COMMIT="$(git -C "$ROOT" rev-parse --short HEAD)"
    if [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no)" ]; then
        COMMIT="${COMMIT}+dirty"
    fi
fi

# ---------------------------------------------------------------------------
# Build a server binary bound to the benchmark port
# ---------------------------------------------------------------------------
BIN="$BUILD/server"
SRC_TO_BUILD="$SRC"
ASFLAGS=()

if grep -q '\.ifndef SERVER_PORT' "$SRC"; then
    ASFLAGS=(--defsym SERVER_PORT="$PORT" --defsym WORKER_CORES="$WORKERS")
else
    # Older revisions hardcode port 80 and ignore WORKER_CORES at runtime;
    # patch just the port so the benchmark can run unprivileged.
    SRC_TO_BUILD="$BUILD/uhttp_patched.s"
    python3 - "$SRC" "$SRC_TO_BUILD" "$PORT" <<'PY'
import re, sys
src, dst, port = sys.argv[1], sys.argv[2], sys.argv[3]
text = open(src).read()
patched, n = re.subn(
    r'(DEF_SOCKADDR_IN\s+sockaddr_any\s*,\s*)80(\s*,)',
    lambda m: m.group(1) + port + m.group(2),
    text,
    count=1,
)
if n == 0:
    sys.exit("could not patch a port into the historical source")
open(dst, "w").write(patched)
PY
fi

echo "==> Building uhttp ($VERSION_LABEL @ $COMMIT${BRANCH:+, branch $BRANCH})"
as "${ASFLAGS[@]}" -o "$BUILD/server.o" "$SRC_TO_BUILD"
ld -s -n --no-warn-rwx-segments -z noexecstack -o "$BIN" "$BUILD/server.o"

# ---------------------------------------------------------------------------
# Start server, run load generator, stop server, append row
# ---------------------------------------------------------------------------
if [ -z "$LABEL" ]; then
    LABEL="${TARGET}-version-${WORKERS}w-${MODE}-c${CONNECTIONS}-p${PIPELINE}"
fi

RECORD_ARGS=(
    --bin "$BIN"
    --port "$PORT"
    --target "$TARGET"
    --version "$VERSION_LABEL"
    --commit "$COMMIT"
    --workers "$WORKERS"
    --label "$LABEL"
    --batch "$BATCH"
    --mode "$MODE"
    --pipeline "$PIPELINE"
    --connections "$CONNECTIONS"
    --duration "$DURATION"
    --warmup "$WARMUP"
    --payload "$PAYLOAD"
    --csv "$CSV"
    --raw-dir "$RAW_DIR"
)
if [ -n "$TASKSET_SERVER" ]; then
    RECORD_ARGS+=(--taskset-server "$TASKSET_SERVER")
fi
if [ -n "$TASKSET_CLIENT" ]; then
    RECORD_ARGS+=(--taskset-client "$TASKSET_CLIENT")
fi
attempt=0
while :; do
    if "$BENCH/record.sh" "${RECORD_ARGS[@]}"; then
        break
    fi
    rc=$?
    if [ "$rc" -ne 3 ]; then
        exit "$rc"
    fi
    attempt=$((attempt + 1))
    if [ "$attempt" -ge 5 ]; then
        echo "run.sh: stalled 5 times in a row, giving up" >&2
        exit 3
    fi
    echo "run.sh: stalled run, retrying (attempt $attempt)" >&2
done

if [ "$REPORT" -eq 1 ]; then
    echo "==> Updating chart + README"
    python3 "$BENCH/report.py" --target "$TARGET"
fi
