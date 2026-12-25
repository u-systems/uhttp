<div align="center">

# µHTTP

**A bare-metal HTTP/1.1 engine written in pure x86-64 assembly.**

<sub>Current version <!-- VERSION_START -->v0.3.0<!-- VERSION_END --></sub>

No libc. No runtime. No dependencies. Just direct syscalls, an `io_uring`
event loop and a shared-nothing, process-per-core server.

[Quick start](#quick-start) · [Benchmarks](#benchmarks) · [How it works](#how-it-works) · [Roadmap](#roadmap)

</div>

<p align="center">
  <img src="examples/terminal.svg" alt="µHTTP building, serving a file over HTTP, and being benchmarked from a terminal" width="760">
</p>

> **Status:** Active pre-beta. µHTTP is the networking engine under the
> [µSystems](https://github.com/u-systems) stack and will power
> [µShield](https://github.com/u-systems/ushield) as `ushieldd-http`.

## Why

Modern backend stacks need hundreds of megabytes of downloads, resident memory
and nested abstractions just to listen on a socket and return a small payload.
µHTTP goes the other way: one static ELF, a few kilobytes of state, and direct
conversations with the kernel.

It started as a deep dive into x86-64 and System V ABI internals and grew into
the foundational HTTP layer for µSystems. The kernel and CPU can do a lot when
nothing sits in between.

## Highlights

| Area | What µHTTP does |
|------|-----------------|
| **Runtime** | 100% handwritten GNU assembler. No libc, no startup code, no allocator. |
| **Concurrency** | `fork()` workers pinned to cores via `sched_setaffinity`, each driving its own `io_uring` completion ring and sharing the port through `SO_REUSEPORT`. No epoll, no readiness polling. |
| **Sockets** | `socket` / `setsockopt` / `bind` / `listen` through raw syscalls; `accept`, `recv` and a periodic idle-reap timer are submitted as ring SQEs. Accepted connections get `TCP_NODELAY` so keep-alive responses are not held back by Nagle. |
| **Parsing** | Zero-copy request parser reading verbs, URI, query, headers and body directly off the wire. |
| **Keep-alive** | Persistent HTTP/1.1 connections with pipelining and idle-connection reaping. |
| **File serving** | Asynchronous static-file responses: `openat`, `send` and `close` run as ring SQEs; `fstat` and `pread64` fill a per-slot response buffer from the page cache. |
| **Responses** | Non-blocking `send` on the ring for file responses; synchronous `writev` for dynamic and error responses. |
| **State** | 64 cache-line-aligned request structs, 2 KB wire buffers and 2 KB response buffers, one per live connection, claimed with a bitmask. |
| **Hardening** | RFC 9112 request-smuggling rejection, duplicate-`Host` detection, path-traversal flagging, header/body bounds. |

## Quick start

Build the static binary:

```bash
./compile
```

Run it (the default port is `80`, so root or `CAP_NET_BIND_SERVICE` is needed):

```bash
sudo ./server
```

Unprivileged/test builds can override the port and worker count at assembly time:

```bash
as --defsym SERVER_PORT=8080 --defsym WORKER_CORES=1 -o server.o uhttp.s
ld -s -n --no-warn-rwx-segments -z noexecstack -o server server.o
./server
```

The built-in demo handler serves **absolute filesystem paths** from the page
cache, so you can request any file the process can read:

```bash
curl http://127.0.0.1:8080/etc/hostname
```

### Using it as a library

Link against µHTTP with your own entry point and register a handler. The
handler receives the parsed `http_request`, the raw wire buffer, and the client
fd; reply with `http_send_response`:

```asm
# void handler(http_request *req, char *wire, int fd)
lea rdi, [rip + my_headers]   # header bytes
mov rsi, my_headers_len
lea rdx, [rip + my_body]      # body bytes
mov rcx, my_body_len
call http_send_response
```

Assemble with `--defsym UHTTP_NO_START=1` to omit µHTTP's `_start` when your
program provides its own. Exported entry points: `http_start_server`,
`http_init`, `http_read_request`, `http_parse_request`, `http_send_response`.

### Tests

```bash
./tests/run_tests.sh
```

This runs the socketpair-based parser suite and end-to-end integration tests
(single-worker and 4-worker `SO_REUSEPORT`).

## Benchmarks

Numbers below are regenerated from `benchmark/data/results.csv`. Each minor
version is the median of its recorded runs, measured with the same C epoll load
generator against a 1 KiB static file. Higher throughput is better; lower
latency and memory are better. The same suite compares µHTTP with Mongoose and
libmicrohttpd on the same host.

<!-- BENCHMARK_START -->
### Results by minor version

<p align="center"><img src="benchmark/charts/0.3.0/versions.svg" alt="µHTTP throughput and p99 latency by minor version" width="880"></p>

| Version | Latest | Throughput | Δ throughput | p95 | p99 | Δ p99 | RSS peak | Runs |
|:--------|:-------|-----------:|-------------:|----:|----:|------:|--------:|-----:|
| **v0.3** | `*` | **143,166 req/s** | +50.5% | 0.48 ms | 0.66 ms | -32.4% | 424 kB | 3 |
| v0.2 | `6d5467d` | 95,105 req/s | +33.3% | 0.71 ms | 0.97 ms | -36.9% | 176 kB | 3 |
| v0.1 | `031a22f` | 71,349 req/s | - | 0.68 ms | 1.54 ms | - | 176 kB | 3 |

Patch releases are grouped by minor version; per-commit changes and the Mongoose/libmicrohttpd comparison are in [`benchmark/README.md`](benchmark/README.md).

<sub>Median of standard runs per minor version · loadgen-c-epoll · 32 connections · 4 workers · updated 2026-12-25. Δ is relative to the previous minor version. Throughput: higher is better; p95, p99 and RSS: lower is better. Earlier python-asyncio rows stay in the CSV but are excluded from this table. Run `benchmark/run.sh` on your own hardware for comparable numbers.</sub>
<!-- BENCHMARK_END -->

<!-- COMPARE_SUMMARY_START -->
### Comparison with Mongoose and libmicrohttpd

<p align="center"><img src="benchmark/charts/0.3.0/compare.svg" alt="µHTTP vs Mongoose vs libmicrohttpd throughput" width="960"></p>

| Case | µHTTP | Mongoose | libmicrohttpd |
|:-----|------:|---------:|--------------:|
| keep-alive, 1 connection | 35,020 req/s | 29,116 req/s | 28,718 req/s |
| keep-alive, 32 connections | 192,806 req/s | 97,881 req/s | 71,240 req/s |
| keep-alive, 32 connections, pipeline 16 | 172,445 req/s | 88,031 req/s | 72,675 req/s |
| close, 32 connections | 38,827 req/s | 24,866 req/s | 40,909 req/s |

<p align="center"><img src="benchmark/charts/0.3.0/latency.svg" alt="µHTTP vs Mongoose vs libmicrohttpd p99 latency" width="960"></p>

| p99 | µHTTP | Mongoose | libmicrohttpd |
|:----|------:|---------:|--------------:|
| keep-alive, 1 connection | 0.04 ms | 0.04 ms | 0.05 ms |
| keep-alive, 32 connections | 0.57 ms | 0.82 ms | 1.08 ms |
| keep-alive, 32 connections, pipeline 16 | 3.29 ms | 6.20 ms | 7.61 ms |
| close, 32 connections | 1.12 ms | 1.94 ms | 1.20 ms |

<p align="center"><img src="benchmark/charts/0.3.0/footprint.svg" alt="µHTTP vs Mongoose vs libmicrohttpd footprint" width="960"></p>

| Footprint | µHTTP | Mongoose | libmicrohttpd |
|:----------|------:|---------:|--------------:|
| Binary | 8.8 kB | 180.6 kB | 16.2 kB |
| Shared library | - | - | 229.9 kB |
| Peak RSS | 208 kB | 2.7 MB | 5.3 MB |

<sub>2 vCPU · QEMU Virtual CPU version 2.5+ · 1024 B static file; single event loop/worker for all engines, server pinned to CPU 0 and the load generator to CPU 1 (the 4-worker µHTTP row is unpinned). Medians of the recorded repeats. req/s: higher is better; latency, size and RSS: lower is better. Full p50/p90/p95/p99/p99.9, CPU and per-case details: [`benchmark/README.md`](benchmark/README.md).</sub>

At one connection µHTTP is +20% versus Mongoose and +22% versus libmicrohttpd. At 32 connections it is +97% and +171%. With 16-deep pipelining it is +96% and +137%. Negative means µHTTP is slower in that case. These are local loopback numbers on the machine above, not a universal ranking.

Peak RSS at 32 connections: µHTTP 208 kB, Mongoose 2.7 MB, libmicrohttpd 5.3 MB. µHTTP is a freestanding static ELF; Mongoose and libmicrohttpd link a C runtime and the latter a shared library.
<!-- COMPARE_SUMMARY_END -->

### Reproducing / recording your own

```bash
./benchmark/run.sh              # benchmark current working tree, append + update README
./benchmark/run.sh --print-version                # show the version taken from the branch
./benchmark/run.sh --rev v0.1.0 --version 0.1.0   # benchmark an older revision
./benchmark/compare.sh          # compare with Mongoose and libmicrohttpd on this host
python3 benchmark/report.py     # rebuild the tables + local chart from the CSV
```

The version label defaults to the current branch name (`v0.2.0`,
`release/0.2.0`, …) and falls back to the `VERSION` file on `main`. A
`post-commit` hook and a CI job both record a benchmark on every commit, so
each change gets a data point.

The raw per-run data lives in `benchmark/data/results.csv`; `report.py` also
renders the charts under `benchmark/charts/` (committed). Per-commit changes and
deltas are in [`benchmark/README.md`](benchmark/README.md). Benchmark results on
shared CI runners are noisy, so treat them as relative indicators and re-run on
dedicated hardware for precise numbers.

## How it works

1. **Boot** - `_start` hands off to `http_init`, which forks `WORKER_CORES`
   processes and pins each one to a CPU.
2. **Serve** - every worker opens its own listening socket with
   `SO_REUSEADDR | SO_REUSEPORT`, brings up its own `io_uring` instance
   (`io_uring_setup` plus three `mmap`s for the submission ring, completion ring
   and SQE array), and primes the ring with an accept SQE and a periodic
   idle-reap timer. The worker then blocks in `io_uring_enter` until a
   completion is posted; accepted connections get `TCP_NODELAY`.
3. **Parse** - bytes are appended to a per-connection 2 KB buffer, reassembled
   across TCP segments, and decoded into a 64-byte `http_request` struct; 64-bit
   flag bitmasks record method, version, header presence and protocol/security
   violations.
4. **Dispatch** - an optional user handler runs, otherwise the built-in file
   server answers. Static responses submit `openat` as a ring SQE, run `fstat`
   and `pread64` into a per-slot response buffer, send with an async `send`
   (chunking larger files), and close the file with an async `close`. HTTP/1.1
   connections stay alive, pipelined requests are served back-to-back, and idle
   sockets are reaped after 30 s.

The ring layer is the whole event loop: there is no `epoll` descriptor and no
readiness query, just `user_data`-tagged completions (`op | slot << 8`) handed
back from the kernel and dispatched to a fixed jump table. Accept, receive,
file open/send/close and the idle-reap timer run on the ring; `fstat` and
`pread64` stay synchronous because the files come from the page cache and an
extra ring round trip costs more than the copy.

The parser and response builders are unit-tested against the real assembly via
a `socketpair`-fed harness, so protocol regressions are caught without a
network.

## Roadmap

- [x] **Asynchronous epoll loop** - level-triggered, non-blocking event loop with connection buffering per worker.
- [x] **Keep-alive & pipelining** - persistent HTTP/1.1 connections with back-to-back pipelined requests.
- [x] **io_uring completion ring** - `accept`, `recv`, static-file `open`/`send`/`close` and the idle-reap timer run as ring SQEs; the event loop is a completion queue, not a poll.
- [ ] **Kernel-polled and batched I/O** - `IORING_SETUP_SQPOLL` for zero-syscall submission, multishot `accept`/`recv`, linked operations, and registered buffers/files.
- [ ] **AF_XDP datapath** - NIC DMA straight into a userspace UMEM. Needs a userspace TCP stack and a NIC with native XDP support, so it is a separate track from the ring work above.
- [ ] **Handcrafted ELF header** - replace GNU `ld` output to reach the absolute minimum binary size.
- [ ] **Developer DSL** - assembly macros for routes, middleware and status returns.
- [x] **Per-commit benchmarks** - versioned data, per-commit history and README report.

## License

MIT License. Developed independently by [tralsesec](https://github.com/tralsesec)
under [µSystems](https://github.com/u-systems).
