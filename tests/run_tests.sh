#!/bin/bash
# run_tests.sh - build & run uhttp's parser unit tests and integration tests.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TESTS="$ROOT/tests"
BUILD="$(mktemp -d)"
PORT="${UHTTP_TEST_PORT:-18099}"
PORT_MW="${UHTTP_TEST_PORT_MW:-18100}"
rc=0

cleanup() {
    rm -rf "$BUILD"
}
trap cleanup EXIT

echo "==> Building parser test object"
as -o "$BUILD/uhttp_test.o" "$ROOT/uhttp.s"
# uhttp.s ships its own _start; rename it so we can link against libc.
objcopy --redefine-sym _start=uhttp_entry "$BUILD/uhttp_test.o"

echo "==> Compiling parser_test.c"
gcc -O2 -Wall -Wextra -no-pie -o "$BUILD/parser_test" \
    "$TESTS/parser_test.c" "$BUILD/uhttp_test.o"

echo "==> Running parser tests"
if ! "$BUILD/parser_test"; then
    rc=1
fi

echo "==> Building server binary (port $PORT, 1 worker)"
as --defsym SERVER_PORT="$PORT" --defsym WORKER_CORES=1 \
    -o "$BUILD/server.o" "$ROOT/uhttp.s"
ld -s -n --no-warn-rwx-segments -z noexecstack -o "$BUILD/server" "$BUILD/server.o"

echo "==> Compiling integration test"
gcc -O2 -Wall -Wextra -o "$BUILD/integration_test" \
    "$TESTS/integration_test.c"

echo "==> Running integration tests (single worker)"
if ! "$BUILD/integration_test" "$BUILD/server" "$PORT"; then
    rc=1
fi

echo "==> Building server binary (port $PORT_MW, 4 workers)"
as --defsym SERVER_PORT="$PORT_MW" --defsym WORKER_CORES=4 \
    -o "$BUILD/server_mw.o" "$ROOT/uhttp.s"
ld -s -n --no-warn-rwx-segments -z noexecstack -o "$BUILD/server_mw" "$BUILD/server_mw.o"

echo "==> Running integration tests (multi-worker / SO_REUSEPORT)"
if ! "$BUILD/integration_test" "$BUILD/server_mw" "$PORT_MW"; then
    rc=1
fi

if [ "$rc" -eq 0 ]; then
    echo "==> ALL TESTS PASSED"
else
    echo "==> TESTS FAILED"
fi
exit "$rc"
