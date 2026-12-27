#!/usr/bin/env python3
"""Sample one uhttp worker's user RIP with ptrace and aggregate by symbol.

This is a local, no-perf profiler: it stops the worker briefly, reads RIP, and
resumes it at a fixed wall-clock interval. Kernel time is therefore attributed
to the user instruction after the blocking syscall, which is where the worker
returns when the kernel wakes it.
"""
import argparse
import bisect
import ctypes
import errno
import os
import signal
import subprocess
import sys
import time

PTRACE_CONT = 7
PTRACE_GETREGS = 12
PTRACE_INTERRUPT = 0x4207
PTRACE_SEIZE = 0x4206
PTRACE_DETACH = 17
__WALL = 0x40000000


class UserRegs(ctypes.Structure):
    _fields_ = [
        (name, ctypes.c_ulonglong)
        for name in (
            "r15 r14 r13 r12 rbp rbx r11 r10 r9 r8 rax rcx rdx rsi rdi "
            "orig_rax rip cs eflags rsp ss fs_base gs_base ds es fs gs"
        ).split()
    ]


_libc = ctypes.CDLL(None, use_errno=True)
_libc.ptrace.restype = ctypes.c_long
_libc.ptrace.argtypes = [
    ctypes.c_ulong,
    ctypes.c_int,
    ctypes.c_void_p,
    ctypes.c_void_p,
]
_libc.waitpid.restype = ctypes.c_int
_libc.waitpid.argtypes = [
    ctypes.c_int,
    ctypes.POINTER(ctypes.c_int),
    ctypes.c_int,
]


def ptrace(request, pid, addr=0, data=0):
    ctypes.set_errno(0)
    result = _libc.ptrace(
        ctypes.c_ulong(request),
        ctypes.c_int(pid),
        ctypes.c_void_p(addr),
        ctypes.c_void_p(data),
    )
    if result == -1:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err))
    return result


def wait_stopped(pid):
    while True:
        status = ctypes.c_int()
        result = _libc.waitpid(pid, ctypes.byref(status), __WALL)
        if result >= 0:
            return status.value
        err = ctypes.get_errno()
        if err == errno.EINTR:
            continue
        raise OSError(err, os.strerror(err))


def load_symbols(binary):
    output = subprocess.check_output(
        ["nm", "-n", binary], text=True, stderr=subprocess.DEVNULL
    )
    symbols = []
    for line in output.splitlines():
        fields = line.split(maxsplit=2)
        if len(fields) != 3 or fields[1] not in ("t", "T"):
            continue
        try:
            address = int(fields[0], 16)
        except ValueError:
            continue
        symbols.append((address, fields[2]))
    symbols.sort()
    return symbols


def sample(pid, duration, interval_s):
    regs = UserRegs()
    samples = []
    stopped = False
    seized = False
    stop_requested = False

    def on_stop(_signum, _frame):
        nonlocal stop_requested
        stop_requested = True

    old_term = signal.signal(signal.SIGTERM, on_stop)
    old_int = signal.signal(signal.SIGINT, on_stop)

    try:
        ptrace(PTRACE_SEIZE, pid)
        seized = True
        deadline = time.monotonic() + duration
        next_sample = time.monotonic()
        while not stop_requested and time.monotonic() < deadline:
            ptrace(PTRACE_INTERRUPT, pid)
            stopped = True
            wait_stopped(pid)
            ptrace(PTRACE_GETREGS, pid, 0, ctypes.addressof(regs))
            samples.append(int(regs.rip))
            ptrace(PTRACE_CONT, pid)
            stopped = False

            next_sample += interval_s
            delay = next_sample - time.monotonic()
            if delay > 0:
                time.sleep(delay)
    finally:
        signal.signal(signal.SIGTERM, old_term)
        signal.signal(signal.SIGINT, old_int)
        if seized:
            try:
                if not stopped:
                    ptrace(PTRACE_INTERRUPT, pid)
                    wait_stopped(pid)
                ptrace(PTRACE_DETACH, pid)
            except OSError:
                pass
    return samples


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pid", type=int, required=True)
    ap.add_argument("--binary", required=True)
    ap.add_argument("--duration", type=float, default=5.0)
    ap.add_argument("--interval-ms", type=float, default=1.0)
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--sites", action="store_true",
                    help="also list the hottest instruction offsets")
    args = ap.parse_args()

    if args.duration <= 0:
        ap.error("--duration must be positive")
    if args.interval_ms <= 0:
        ap.error("--interval-ms must be positive")

    symbols = load_symbols(args.binary)
    if not symbols:
        print("profile.py: no text symbols in binary (do not strip it)", file=sys.stderr)
        return 2
    addresses = [addr for addr, _ in symbols]

    samples = sample(args.pid, args.duration, args.interval_ms / 1000.0)
    if not samples:
        print("profile.py: no samples collected", file=sys.stderr)
        return 1

    counts = {}
    unknown = 0
    for rip in samples:
        idx = bisect.bisect_right(addresses, rip) - 1
        if idx < 0:
            unknown += 1
            continue
        name = symbols[idx][1]
        counts[name] = counts.get(name, 0) + 1

    total = len(samples)
    print(
        f"Samples: {total} from pid {args.pid} every {args.interval_ms:g} ms "
        f"for {args.duration:g}s"
    )
    print("RIP is sampled in user context; kernel waits land on the syscall site")
    print(f"{'share':>7}  {'samples':>7}  symbol")
    print(f"{'------':>7}  {'-------':>7}  ------")
    for name, count in sorted(counts.items(), key=lambda kv: (-kv[1], kv[0]))[: args.top]:
        print(f"{100.0 * count / total:6.2f}%  {count:7d}  {name}")
    if unknown:
        print(f"{100.0 * unknown / total:6.2f}%  {unknown:7d}  [outside binary]")
    if args.sites:
        from collections import Counter
        by_rip = Counter(samples)
        print(f"\n{'share':>7}  {'samples':>7}  site")
        print(f"{'------':>7}  {'-------':>7}  ----")
        for rip, count in by_rip.most_common(args.top):
            idx = bisect.bisect_right(addresses, rip) - 1
            if idx < 0:
                site = f"0x{rip:x}"
            else:
                site = f"{symbols[idx][1]}+0x{rip - addresses[idx]:x}"
            print(f"{100.0 * count / total:6.2f}%  {count:7d}  {site}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
