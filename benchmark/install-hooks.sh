#!/usr/bin/env bash
#
# install-hooks.sh - install (or remove) a post-commit hook that benchmarks
# uhttp after every local commit and refreshes the report tables.
#
# The hook runs in the background with a short duration so it does not block
# your workflow. It skips commits whose message contains "[skip benchmark]";
# set UHTTP_SKIP_BENCHMARK=1 to skip a single commit.
#
# Usage:
#   ./benchmark/install-hooks.sh
#   ./benchmark/install-hooks.sh --uninstall
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOOK="$ROOT/.git/hooks/post-commit"

if [ "${1:-}" = "--uninstall" ]; then
    rm -f "$HOOK"
    echo "Removed $HOOK"
    exit 0
fi

if [ ! -d "$ROOT/.git" ]; then
    echo "error: $ROOT is not a git repository" >&2
    exit 1
fi

cat > "$HOOK" <<'HOOK'
#!/bin/sh
# uhttp post-commit benchmark hook (managed by benchmark/install-hooks.sh)
root=$(git rev-parse --show-toplevel 2>/dev/null) || exit 0
[ -x "$root/benchmark/run.sh" ] || exit 0

# Opt-out for a single commit.
[ "${UHTTP_SKIP_BENCHMARK:-0}" = "1" ] && exit 0

msg=$(git log -1 --pretty=%B 2>/dev/null || true)
case "$msg" in
    *"[skip benchmark]"*) exit 0 ;;
esac

cd "$root" || exit 0
mkdir -p benchmark/data/raw
# Detach into a new session so the benchmark survives the hook exiting, and
# wait for any in-flight run instead of dropping this commit's measurement.
DURATION="${UHTTP_BENCH_DURATION:-5}" \
CONNECTIONS="${UHTTP_BENCH_CONNECTIONS:-32}" \
LOCK_WAIT="${UHTTP_BENCH_LOCK_WAIT:-600}" \
    setsid ./benchmark/run.sh --report >>benchmark/data/raw/hook.log 2>&1 </dev/null &
HOOK

chmod +x "$HOOK"
echo "Installed $HOOK"
echo "Runs on every commit (background, ~${UHTTP_BENCH_DURATION:-5}s)."
echo "Tune with UHTTP_BENCH_DURATION / UHTTP_BENCH_CONNECTIONS."
