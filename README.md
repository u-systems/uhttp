<div align="center">

# µHTTP

**A bare-metal HTTP/1.1 engine written in pure x86-64 assembly.**

<sub>Current version <!-- VERSION_START -->v0.5.0<!-- VERSION_END --></sub>

No libc. No runtime. No dependencies. Just direct syscalls, an `io_uring`
event loop and a shared-nothing, process-per-core server.

[Quick start](#quick-start) · [Benchmarks](#benchmarks) · [How it works](#how-it-works) · [Roadmap](#roadmap)

</div>

<p align="center">
  <img src="assets/terminal.svg" alt="µHTTP building, serving a file over HTTP, and being benchmarked from a terminal" width="760">
</p>

> **Status:** Stable beta. µHTTP is the networking engine under the
> [µSystems](https://github.com/u-systems) stack and will power
> [µShield](https://github.com/u-systems/ushield) as `ushieldd-http`.
>
> **Note:** Starting with v0.4, AI assistance is used to accelerate iteration;
> every change is still designed, reviewed, tested, and benchmarked to the same
> standard.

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
| **Runtime** | Pure x86-64 GNU assembler. No libc, no startup code, no allocator. |
| **Concurrency** | A lightweight supervisor forks workers pinned to cores via `sched_setaffinity`; each worker drives its own `io_uring` completion ring and shares the port through `SO_REUSEPORT`. No epoll, no readiness polling. The supervisor waits for workers and returns `0` after a coordinated stop drains. |
| **Sockets** | `socket` / `setsockopt` / `bind` / `listen` through raw syscalls; `accept`, `recv`, client `close` and a periodic idle-reap timer are submitted as ring SQEs. The listener sets `TCP_NODELAY` and `SO_SNDTIMEO` once; Linux inherits both on accepted connections, so per-connection socket setup adds no syscalls. |
| **Parsing** | Zero-copy request parser reading verbs, URI, query, headers and body directly off the wire into a 128-byte request with a per-request 64-byte handler scratchpad. |
| **Keep-alive** | Persistent HTTP/1.1 connections with pipelining and idle-connection reaping; adjacent pipelined responses are coalesced with `MSG_MORE` before the final flush. |
| **File serving** | Asynchronous static-file responses: `openat` and `close` run as ring SQEs; `fstat` and `pread64` fill a per-slot response buffer from the page cache. Each worker also caches the last whole small file (up to 1536 bytes) and reuses it until a TSC-based validation interval elapses, so repeat requests skip the ring file work. |
| **Handlers & routes** | Static route tables run an ordered handler chain. A NULL/empty route path is a global pre-handler; other paths match on segment-aligned prefixes. Handlers return `UHTTP_CONTINUE` or `UHTTP_HANDLED`, share the 64-byte scratchpad, and can defer a request with `uhttp_async(next, ready)`. |
| **Responses** | Handlers stage status line, headers and body into a per-slot 2 KB response buffer; the engine sends asynchronously by default, or `uhttp_flush` sends synchronously for explicit control. Lone responses use the async ring `send`; adjacent pipelined responses are corked with `MSG_MORE` through a synchronous non-blocking `sendto` fast path, with the async ring taking over on partial writes or `EAGAIN`. The built-in demo's fallback `400`/`404` replies and the synchronous `http_send_response`/`uhttp_flush` path use `writev`. |
| **Lifecycle & governors** | Pause, resume and stop from handler code with `CURRENT` or `ALL` targets. Graceful stop drains in-flight handlers and responses; immediate stop leaves after the current handler step. Per-worker statistics feed an optional governor callback. |
| **Hardening** | Case-insensitive exact header validation, strict RFC 9112 framing, required HTTP/1.1 `Host`, duplicate-`Host`/smuggling rejection, path-traversal and control-character checks, header/body bounds. |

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

This built-in handler is a demo, not a safe static root: it has no document-root
jail or MIME/range layer. Bind and expose it only on trusted interfaces, or
provide a route table with your own handler.

### Using it as a library

The public C API is in [`include/uhttp.h`](include/uhttp.h) and defines ABI
version `3`. Build the static archive and the example with:

```bash
make all
./examples/hello 8080
curl http://127.0.0.1:8080/hello
```

[`examples/tour.c`](examples/tour.c) is the wider tour: a static route table
with a middleware chain, scratch state shared across handlers, a staged
response replaced by a later handler, `uhttp_flush`, duplicate-aware header
lookup, a per-worker governor over `uhttp_stats`, and the pause/resume/stop
lifecycle commands. Build and run it with `make all` and
`./examples/tour 8080`.

A handler receives the parsed request as `const uhttp_request *req` and an
engine-owned, staged response. Request metadata and `wire` bytes are read-only;
the response remains mutable because the handler fills it through `uhttp_reply`
and friends. For cross-handler state, use `uhttp_scratch(req)`, which returns
a mutable pointer to the 64-byte per-request scratchpad and `NULL` for a `NULL`
request. Routes are a static array of `{path, handler}` entries. A `NULL` or
empty path
is the global pre-handler and runs for every request; any other path matches
the URI on a segment boundary, so `/admin` matches `/admin` and `/admin/x` but
not `/adminx`. Routes run in table order. `UHTTP_CONTINUE` passes the request
and any staged response to the next matching handler; `UHTTP_HANDLED` ends the
chain. A later handler can inspect or replace a staged response. If the chain
ends without a staged response, the engine sends `404`. With no route table, the
built-in demo file server remains the fallback.

```c
#include <uhttp.h>

static uhttp_action hello(const uhttp_request *req, uhttp_response *res)
{
    static const char body[] = "hello from C\n";
    if (uhttp_reply(req, res, UHTTP_200_OK, "text/plain",
                    body, sizeof body - 1) == 0)
        return UHTTP_HANDLED;
    static const char err[] = "500 Internal Server Error\n";
    uhttp_reply(req, res, UHTTP_500_INTERNAL_SERVER_ERROR, NULL,
                err, sizeof err - 1);
    return UHTTP_HANDLED;
}

int main(void)
{
    static const uhttp_route routes[] = {
        {NULL, hello},
    };
    uhttp_config cfg = UHTTP_CONFIG_INIT;
    cfg.port = 8080;
    cfg.bind_addr = UHTTP_IPV4(127, 0, 0, 1);
    cfg.routes = routes;
    cfg.route_count = sizeof routes / sizeof routes[0];
    return uhttp_serve(&cfg) != 0;
}
```

Link with `cc -Iinclude your_app.c libuhttp.a`; `make install PREFIX=/usr/local`
installs the header and archive. `UHTTP_CONFIG_INIT` defaults to port `80`, four
workers, `0.0.0.0` and the built-in demo file server. The route table and
function pointers must remain valid while the server runs. `cfg.flags` and
`cfg.reserved` must be zero. `uhttp_serve` returns `-1` for an invalid config
(bad ABI, workers over `UHTTP_MAX_WORKERS`, routes without a table, or a route
with a `NULL` handler). On success it forks workers, and the supervisor returns
`0` after a stop request has drained and every worker has exited. The legacy
assembly entry points (`http_start_server`, `http_init`,
`http_send_response`, `http_read_request`, `http_parse_request`) stay available
in the header for existing callers; assemble with `--defsym UHTTP_NO_START=1`
when linking them into a C program.

#### Request model

The request model is resolved once per complete request. The parser fills a
128-byte `uhttp_request` with flags, field offsets, the header block location
(`headers_off`), the client descriptor, a pointer to the per-connection raw
`wire` buffer, and `scratch[64]` at offset 64. The parser zeroes the full
request, including `scratch`, before each request. Handlers see the request as
read-only and access the scratchpad through `uhttp_scratch(req)`: it is
temporary per-request storage shared by every handler in the chain, not an
allocator. Responses are never copied into the request and requests are not
reparsed. Accessors slice fields directly with no allocation or string copies,
and `uhttp_header` starts at the header block and scans header lines on demand.
Pointers into the request are valid only during the handler chain; copy anything
you need to keep. Validate a request with `UHTTP_REQ_VALID(req)`, which is a
single flag test on the fast path. When it is false, `uhttp_req_error(req)`
returns a `uhttp_request_error` code for the exact violation and
`uhttp_req_error_status()` maps it to the HTTP status to reply with. Two small
helpers cover the common routing checks:
`uhttp_uri_eq(req, "/exact")` and `uhttp_uri_under(req, "/prefix")` (segment
boundary, so `/admin` matches `/admin/x` but not `/administrator`).
`uhttp_scratch_str(req)` exposes the scratchpad as a `char *` for
`snprintf`-style use, and `UHTTP_REPLY_LITERAL(req, res, status, type, literal)`
stages a string literal using its compile-time length. µHTTP provides the medium; you build the protocol.

#### Headers and responses

Read any request header with `uhttp_header`, which matches field names
case-insensitively and trims surrounding spaces and tabs:

```c
size_t len = 0;
const char *id = uhttp_header(req, "X-Request-Id", &len);
if (uhttp_header_ambiguous(id, len)) {
    /* reject: the client sent X-Request-Id more than once */
} else if (uhttp_header_absent(id, len)) {
    /* reject: no X-Request-Id */
} else if (!UHTTP_HEADER_EQ(id, len, "trusted")) {
    /* reject: unexpected value */
}
```

If a field name occurs more than once, `uhttp_header` returns `NULL` and sets
`*len` to `UHTTP_HEADER_DUPLICATE`. `uhttp_header_ambiguous`,
`uhttp_header_absent` and `UHTTP_HEADER_EQ` keep those checks short and
allocation-free. The parser already rejects duplicate `Host`, duplicate or
conflicting `Content-Length`, and any `Transfer-Encoding`.

Add response headers with `uhttp_reply_headers`. It validates field names and
values, rejects CR/LF injection and duplicated framework headers, and limits
the extra header block to `UHTTP_MAX_EXTRA_HEADERS` bytes:

```c
uhttp_response_header headers[] = {
    {"Cache-Control", "no-store"},
    {"Set-Cookie", "id=42; Path=/"},
};
uhttp_reply_headers(req, res, UHTTP_200_OK, "application/json",
                    headers, 2, body, body_len);
```

`uhttp_reply_extra` is the raw-header variant for callers that already have
complete `Name: value\r\n` lines. It applies the same line-ending and
framework-header checks. `uhttp_reply`, `uhttp_reply_headers` and
`uhttp_reply_extra` stage the response into the engine's 2 KB per-slot buffer
and set `UHTTP_RESPONSE_READY`; they handle `HEAD` by keeping the real
`Content-Length` while omitting the body. Handlers may inspect or rewrite
`res->data[0..res->len)` directly while `res->len` stays within `res->cap`.
The engine owns `data` and `cap`.

#### Async send vs uhttp_flush

By default the dispatcher sends a staged response asynchronously after the
handler chain returns, using the ring send path so a slow client does not block
the handler. `uhttp_flush(req, res)` sends the staged bytes synchronously
through the `writev`-based `http_send_response` and sets
`UHTTP_RESPONSE_FLUSHED`; the engine then advances the connection without
sending the response a second time. Use it when bytes must be on the wire before
the handler returns. Do not modify a flushed response. A handler that returns
`UHTTP_HANDLED` without staging a response leaves the engine to send `404`.

#### Per-worker governors and stats

Set `cfg.governor` to a callback and `cfg.governor_every` to the request
interval (use the presets `UHTTP_GOVERNOR_EVERY_REQUEST`, `_FAST`, `_BALANCED`
or `_ECONOMY`; `0` defaults to balanced). Each worker calls the callback after
every N dispatched requests with a `uhttp_stats` snapshot: dispatched requests,
parser errors, bytes in, completed bytes out, active connections, worker id and
worker count. Counters are per worker and are not shared between processes.
Use the callback for read-only observation or local decision-making; any
cross-worker policy state must be coordinated outside µHTTP (for now).

```c
static void govern(const uhttp_stats *stats)
{
    if (stats->active_connections > 1000)
        uhttp_pause(UHTTP_TARGET_ALL, UHTTP_CONTROL_GRACEFUL);
}

uhttp_config cfg = UHTTP_CONFIG_INIT;
cfg.governor_every = UHTTP_GOVERNOR_EVERY_FAST;
cfg.governor = govern;
```

`uhttp_pause`, `uhttp_resume` and `uhttp_stop` are the implemented lifecycle
commands; a governor can call them directly, and a stopped worker lets
`uhttp_serve` return `0` once every worker has exited.

#### Lifecycle control

Handlers and governors can call `uhttp_pause(target, mode)`,
`uhttp_resume(target)` and `uhttp_stop(mode)`. Lifecycle commands only set
control state and are observed at safe loop boundaries; a handler invocation is
never interrupted.

- `UHTTP_TARGET_CURRENT` applies to the calling worker only.
- `UHTTP_TARGET_ALL` coordinates every worker through a process-shared control
  block and wakes sleeping workers.
- `UHTTP_CONTROL_IMMEDIATE` pauses or stops at the next safe boundary.
- `UHTTP_CONTROL_GRACEFUL` pause lets in-flight staged responses finish before
  the worker parks; graceful stop stops accepting new connections, drains
  active responses, closes clients and lets `uhttp_serve` return `0`.
- Immediate stop leaves immediately after the current handler step without
  waiting for in-flight client completion.

Stopping one individual worker while leaving the others running is
intentionally unsupported. The current worker can be paused or resumed locally;
use `ALL` for coordinated lifecycle changes. `uhttp_pause`, `uhttp_resume` and
`uhttp_stop` return `0` on success and `-1` for an invalid target, mode or a
missing shared control block.

### Tests

```bash
./tests/run_tests.sh
```

This runs the socketpair-based parser suite, end-to-end integration tests
(single-worker and 4-worker `SO_REUSEPORT`), and C API tests (1 and 2 workers).

## Benchmarks

Numbers below are regenerated from `benchmark/data/results.csv`. Each minor
version is the median of its recorded runs, measured with the same C epoll load
generator against a 1 KiB static file. Higher throughput is better; lower
latency and memory are better. The same suite compares µHTTP with Mongoose and
libmicrohttpd on the same host.

The release-over-release table and the cross-engine table come from separate
batches, so their numbers differ slightly; each is an independent run on the
same 2-vCPU host. v0.5.0 adds a per-worker cache for the last small static file
served (whole files up to 1536 bytes). A hit reuses the cached body for a
TSC-based validation interval and then refills from the open/read path, so
changes on disk are picked up on the first request after the interval. In the
pinned one-worker release comparison the cache lifts keep-alive 1 and 32
connections by about 20% and 27% and pipeline 16 by about 105%; close stays
level because that workload is client-bound. Keep-alive p99 improves at 1 and
32 connections; pipeline 16 p99 is still higher than v0.4.0 because one client
now drives far deeper batches, but the absolute throughput win is large. The
standard 2-worker run reaches 173,067 req/s and the stripped binary stays
16.4 kB, since the cache does not push the image over the next page boundary.
The standard median is spread over several noisy runs, so read it as a trend
and re-run `benchmark/run.sh` on a quiet host for precise numbers.

<!-- BENCHMARK_START -->
### Results by minor version

<p align="center"><img src="benchmark/charts/0.5.0/versions.svg" alt="µHTTP throughput and p99 latency by minor version" width="880"></p>

| Version | Latest | Throughput | Δ throughput | p95 | p99 | Δ p99 | RSS peak | Runs |
|:--------|:-------|-----------:|-------------:|----:|----:|------:|--------:|-----:|
| **v0.5** | `*` | **173,067 req/s** | +23.8% | 0.32 ms | 1.19 ms | +57.6% | 360 kB | 3 |
| v0.4 | `0a00d12` | 139,832 req/s | -2.3% | 0.49 ms | 0.75 ms | +14.3% | 440 kB | 7 |
| v0.3 | `62e3a10` | 143,166 req/s | +50.5% | 0.48 ms | 0.66 ms | -32.4% | 424 kB | 3 |
| v0.2 | `6d5467d` | 95,105 req/s | +33.3% | 0.71 ms | 0.97 ms | -36.9% | 176 kB | 3 |
| v0.1 | `031a22f` | 71,349 req/s | - | 0.68 ms | 1.54 ms | - | 176 kB | 3 |

Patch releases are grouped by minor version; exact-version results and the Mongoose/libmicrohttpd comparison are in [`benchmark/README.md`](benchmark/README.md).

<sub>Median of standard runs per minor version · loadgen-c-epoll · 32 connections · 2 workers · updated 2026-12-27. Δ is relative to the previous minor version. Throughput: higher is better; p95, p99 and RSS: lower is better. This is the standard keep-alive p1 workload only; the full per-case release matrix is in the Version over version table. Earlier python-asyncio rows stay in the CSV but are excluded from this table. Run `benchmark/run.sh` on your own hardware for comparable numbers.</sub>
<!-- BENCHMARK_END -->

The table above is the standard `run.sh` workload only: keep-alive, 32
connections, pipeline 1, 2 workers (the default on this 2-vCPU host), unpinned,
10 s. It aggregates every recorded standard run per minor version and reports
the median, so it is a long-term trend across many runs, not a controlled
code-to-code A/B. The controlled comparison is the Version over version table
below.

<!-- VERSIONCOMPARE_START -->
### Version over version

<p align="center"><img src="benchmark/charts/0.5.0/versions-compare.svg" alt="µHTTP throughput and p99 by release" width="960"></p>

Batch `versions-20261227T132702Z` · same C load generator for every release · one worker, server pinned to CPU 0 and client to CPU 1 · medians of the repeats.

| Version | keep-alive 1 conn | keep-alive 32 conns | pipeline 16 | close 32 conns |
|:--------|------------------:|--------------------:|------------:|---------------:|
| v0.5.0 | 42,238 req/s | 246,391 req/s | 689,389 req/s | 38,926 req/s |
| v0.4.0 | 35,074 req/s | 194,473 req/s | 336,686 req/s | 39,266 req/s |
| v0.3.0 | 36,242 req/s | 195,353 req/s | 175,087 req/s | 40,003 req/s |

| p99 | keep-alive 1 conn | keep-alive 32 conns | pipeline 16 | close 32 conns |
|:----|------------------:|--------------------:|------------:|---------------:|
| v0.5.0 | 0.03 ms | 0.32 ms | 4.87 ms | 1.10 ms |
| v0.4.0 | 0.04 ms | 0.50 ms | 2.09 ms | 1.16 ms |
| v0.3.0 | 0.04 ms | 0.58 ms | 3.13 ms | 1.17 ms |

<sub>This table is a controlled A/B: each release is rebuilt from its own commit and re-measured in the same batch, on the same host, with the same client, so the numbers reflect code differences rather than changes in measurement conditions. It does not cap or normalize any version. A `-` means the run stalled below the 1000 req/s floor and was not recorded. The latest three versions are shown here; older batches stay in the CSV. The minor-version table above uses the already-recorded standard runs. Full p50/p90/p95/p99/p99.9, CPU, RSS and per-case detail: [`benchmark/README.md`](benchmark/README.md).</sub>
<!-- VERSIONCOMPARE_END -->

The table above rebuilds each release from its own commit and runs every release
in the same batch, one worker pinned to CPU 0 with the load generator on CPU 1.
This isolates code changes from measurement drift and does not mix historical
runs. `pipeline 16` issues 16 requests per connection before reading the
responses, so its latency is batch-completion time, not per-request service
time.

<!-- COMPARE_SUMMARY_START -->
### Comparison with Mongoose and libmicrohttpd

<p align="center"><img src="benchmark/charts/0.5.0/compare.svg" alt="µHTTP vs Mongoose vs libmicrohttpd throughput" width="960"></p>

| Case | µHTTP | Mongoose | libmicrohttpd |
|:-----|------:|---------:|--------------:|
| keep-alive, 1 connection | 41,993 req/s | 29,909 req/s | 29,116 req/s |
| keep-alive, 32 connections | 244,867 req/s | 98,166 req/s | 75,372 req/s |
| keep-alive, 32 connections, pipeline 16 | 687,763 req/s | 47,303 req/s | 75,376 req/s |
| close, 32 connections | 38,460 req/s | 25,468 req/s | 40,595 req/s |

<p align="center"><img src="benchmark/charts/0.5.0/latency.svg" alt="µHTTP vs Mongoose vs libmicrohttpd p99 latency" width="960"></p>

| p99 | µHTTP | Mongoose | libmicrohttpd |
|:----|------:|---------:|--------------:|
| keep-alive, 1 connection | 0.03 ms | 0.04 ms | 0.05 ms |
| keep-alive, 32 connections | 0.33 ms | 0.88 ms | 1.08 ms |
| keep-alive, 32 connections, pipeline 16 | 4.61 ms | 5.82 ms | 7.23 ms |
| close, 32 connections | 1.10 ms | 1.97 ms | 1.24 ms |

<p align="center"><img src="benchmark/charts/0.5.0/footprint.svg" alt="µHTTP vs Mongoose vs libmicrohttpd footprint" width="960"></p>

| Footprint | µHTTP | Mongoose | libmicrohttpd |
|:----------|------:|---------:|--------------:|
| Binary | 16.4 kB | 180.6 kB | 16.2 kB |
| Shared library | - | - | 229.9 kB |
| Peak RSS | 268 kB | 2.7 MB | 5.3 MB |

<sub>2 vCPU · QEMU Virtual CPU version 2.5+ · 1024 B static file; single event loop/worker for all engines, server pinned to CPU 0 and the load generator to CPU 1 (the 4-worker µHTTP row is unpinned). Medians of the recorded repeats. req/s: higher is better; latency, size and RSS: lower is better. Full p50/p90/p95/p99/p99.9, CPU and per-case details: [`benchmark/README.md`](benchmark/README.md).</sub>

At one connection µHTTP is +40% versus Mongoose and +44% versus libmicrohttpd. At 32 connections it is +149% and +225%. With 16-deep pipelining it is +1354% and +812%. Negative means µHTTP is slower in that case. These are local loopback numbers on the machine above, not a universal ranking.

Peak RSS at 32 connections: µHTTP 268 kB, Mongoose 2.7 MB, libmicrohttpd 5.3 MB. µHTTP is a freestanding static ELF; Mongoose and libmicrohttpd link a C runtime and the latter a shared library.
<!-- COMPARE_SUMMARY_END -->

The tables above compare one event loop per engine on the same host: µHTTP one
worker, Mongoose one event loop, libmicrohttpd one internal thread, server pinned
to CPU 0 and load generator to CPU 1. The 4-worker µHTTP row is unpinned. Values
are loopback medians on the host shown and are not a universal ranking.

### Reproducing / recording your own

```bash
./benchmark/run.sh              # benchmark current working tree, append + update README
./benchmark/run.sh --print-version                # show the version taken from the branch
./benchmark/run.sh --rev v0.1.0 --version 0.1.0   # benchmark an older revision
./benchmark/versions.sh         # rebuild the latest three releases and compare them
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

1. **Boot** - `_start` hands off to `http_init`, which maps a process-shared
   control page, forks `WORKER_CORES` workers and pins each one to a CPU. The
   parent stays as a lightweight supervisor waiting for every worker.
2. **Serve** - every worker opens its own listening socket with
   `SO_REUSEADDR | SO_REUSEPORT`, brings up its own `io_uring` instance
   (`io_uring_setup` plus three `mmap`s for the submission ring, completion ring
   and SQE array), sets `TCP_NODELAY` and `SO_SNDTIMEO` on the listener, and
   primes the ring with an accept SQE and a periodic idle-reap timer. The worker
   then blocks in `io_uring_enter` until a completion is posted; accepted
   connections inherit both socket options without extra `setsockopt` calls.
3. **Parse** - bytes are appended to a per-connection 2 KB buffer, reassembled
   across TCP segments, and decoded into a 128-byte `uhttp_request` struct,
   zeroing its 64-byte handler scratchpad. 64-bit flag bitmasks record method,
   version, header presence and protocol/security violations.
4. **Dispatch** - when a route table is configured, matching handlers run in
   order as an unbreakable chain sharing the request scratchpad. Handlers stage
   status line, headers and body into the per-slot 2 KB response buffer; the
   engine sends the staged bytes asynchronously, or synchronously if the
   handler calls `uhttp_flush`. If the chain stages no response, the engine
   sends `404`. With no route table, the built-in demo file server first checks
   the worker's cache of the last whole small file; a hit rebuilds the response
   headers and copies the body from the cache until the validation interval
   elapses, skipping the ring file work. A miss submits
   `openat` as a ring SQE, runs `fstat` and `pread64` into the per-slot response
   buffer, sends the reply, closes the file through `IORING_OP_CLOSE`, and
   caches the path, body and metadata when the whole file fits. HTTP/1.1
   connections stay alive,
   pipelined requests are served back-to-back, and idle sockets are reaped
   after 30 s. A lone response
   uses the async ring `send`; when the next request is already buffered,
   adjacent pipelined responses are corked with `MSG_MORE` (up to 16 at a time)
   and sent with a synchronous non-blocking `sendto` fast path, so the kernel
   coalesces them into fewer segments. The final response of a batch, and any
   partial write or `EAGAIN`, falls back to a normal send that flushes the
   batch.
5. **Govern & control** - after each dispatched request a worker updates its
   local stats and calls the optional governor at the configured interval. At
   every safe loop boundary it checks the lifecycle control block: pause parks,
   graceful stop drains active responses and closes clients, and immediate stop
   leaves after the current handler step. The supervisor exits `0` once all
   workers have exited.

The ring layer carries the event loop: there is no `epoll` descriptor and no
readiness query, just `user_data`-tagged completions (`op | slot << 8`) handed
back from the kernel and dispatched to a fixed jump table. Accept, receive,
file open/close and the idle-reap timer run on the ring; `fstat` and `pread64`
stay synchronous because the files come from the page cache and an extra ring
round trip costs more than the copy. The `MSG_MORE` batching keeps pipelined
responses on one connection from turning into one small TCP segment per
request, which is where most of the pipeline throughput comes from.

The parser and response builders are unit-tested against the real assembly via
a `socketpair`-fed harness, so protocol regressions are caught without a
network.

### Deferred handler continuations

A handler can park a request without blocking the worker and resume it on a
later event-loop pass. This is for waiting on work outside the worker (a
database call, a helper process, a timer) without holding a call stack open.

The public contract is one call and one predicate:

```c
typedef int (*uhttp_ready)(const uhttp_request *req);
uhttp_action uhttp_async(uhttp_handler next, uhttp_ready ready);
```

`uhttp_async` registers `next` as the continuation for the request whose
handler is running now and returns `UHTTP_CONTINUE`. There is no context
pointer and no request or response argument: the engine owns `req` and `res`
per connection slot, and handler state lives in the 64-byte scratchpad. The
predicate takes only `req`, must not block, and should only observe state.

A worker is one forked process running `worker_event_loop`. Its scheduler is
the io_uring completion queue. `ring_process_cqes` reads
`user_data = op | slot << 8`, dispatches by op, and a `recv` completion enters
`process_pipeline` for exactly one slot. A slot is one connection: its
`uhttp_request`, its `wire` buffer and its response buffer. Each worker has its
own slots and its own ring; there is no cross-worker handoff.

A handler is a plain function pointer. `dispatch_routes` scans the static
route table in order and calls every matching handler; `NULL`-path middleware
always runs. Deferred work uses one continuation entry and one 64-byte request
record per slot:

| state | size | meaning |
|:------|:-----|:--------|
| `slot_handlers[slot]` | 8 bytes | `uhttp_handler` continuation to call when ready |
| `slot_req[slot].req` | 8 bytes | raw `uhttp_request *` for the slot |
| `slot_req[slot].res` | 32 bytes | persistent `uhttp_response` staged by handlers |
| `slot_req[slot].ready` | 8 bytes | `uhttp_ready` predicate |
| `slot_req[slot].consumed` | 2 bytes | request bytes owned by the parked request |
| `slot_req[slot].resume` | 2 bytes | route index to resume at, plus one |
| `slot_req[slot].idx` | 4 bytes | this slot index |
| `slot_req[slot]` tail | 8 bytes | alignment padding to the 64-byte line |

The request pointer, staged response and resume data stay together in the same
cache line instead of living in separate per-slot arrays. A response needs no
snapshot when the request parks because the handler wrote directly into
`slot_req[slot].res`.

Each worker also has three scheduler globals: `slot_background`, a bitmask of
parked slots; `slot_hidx`, the slot whose handler is running now; and
`slot_bidx`, the round-robin background cursor. Before route dispatch
`process_pipeline` stores `req` and `idx` in `slot_req[slot]`, resets `res`,
and sets `slot_hidx`. `uhttp_async` writes `slot_handlers[slot]` and
`slot_req[slot].ready`, then returns `UHTTP_CONTINUE`.

After a handler returns `UHTTP_CONTINUE`, the dispatcher checks the slot's
pending continuation:

- No pending continuation: scan the next matching route.
- Pending continuation, predicate false: save the next route index in
  `slot_req[slot].resume`, set the slot's bit in `slot_background`, and return
  "parked".
- Pending continuation, predicate true: call the continuation immediately.
  If it returns `UHTTP_HANDLED`, clear pending state and finish the request.
  If it returns `UHTTP_CONTINUE`, check for a newly registered continuation,
  otherwise continue the route scan from `slot_req[slot].resume`.

`UHTTP_HANDLED` always clears pending continuation state for the slot.

Parking is a return, not a jump. `dispatch_routes` returns `2` to
`process_pipeline`, which saves the consumed byte count in
`slot_req[slot].consumed` and returns `4` to the `recv` completion path. That
path does not re-arm `RECV` for the slot. The connection stays active with its
buffered bytes and response buffer, but has no SQE in flight. There is no stack
switch and no saved `rsp`; the handler function is simply gone.

The worker loop stays non-blocking while any slot is parked:

1. Run the lifecycle gate and submit queued SQEs without waiting.
2. Drain every ready CQE with `ring_process_cqes`.
3. If any CQE was processed, loop immediately.
4. If the completion queue had no update and `slot_background` is nonzero, run
   `check_one_background`. Starting at `slot_bidx`, it finds one parked slot,
   advances the cursor, and passes that index to `resume_background_slot`.
   The resume path loads `slot_req[idx]` directly. A false predicate returns
   to the loop; the next idle pass checks the next parked slot.
5. Only when no slot is parked does the worker call `ring_submit_wait` and
   block in `io_uring_enter` for at least one completion.

When a predicate turns true, `resume_background_slot` reloads the request and
its persistent response from `slot_req[idx]` and re-enters dispatch at the
pending continuation. A continuation returning `UHTTP_CONTINUE` resumes the
normal route scan after the parking handler; `UHTTP_HANDLED` ends the chain.
The response then follows the normal staged, flushed, or 404 path. For a staged
response, `slot_req[idx].consumed` lets the send-completion path compact any
pipelined requests and run the next one; a continuation can also register a
new continuation and park the same slot again.

Closing a slot clears `slot_handlers[slot]`, the `slot_req[slot]` continuation
fields and the slot's `slot_background` bit. A parked slot counts as active
work for pause and graceful stop, and when draining it is closed directly
because it has no in-flight `RECV` completion.

There is no eventfd or timer notifier in this stage. The idle loop polls the
parked predicates one per pass, so a predicate must be cheap and non-blocking.
An eventfd wake or backoff timer can be added later as an optimization without
changing the handler API.

## Roadmap

- [x] **Asynchronous epoll loop** - level-triggered, non-blocking event loop with connection buffering per worker.
- [x] **Keep-alive & pipelining** - persistent HTTP/1.1 connections with back-to-back pipelined requests.
- [x] **io_uring completion ring** - `accept`, `recv`, static-file `open`/`send`/`close` and the idle-reap timer run as ring SQEs; the event loop is a completion queue, not a poll.
- [x] **Static-file response cache** - each worker keeps the last whole small file (up to 1536 bytes) and reuses it until a TSC-based validation interval expires, so repeat requests skip the ring `open`/`fstat`/`pread`/`close` work.
- [ ] **Kernel-polled and batched I/O** - `IORING_SETUP_SQPOLL` for zero-syscall submission, multishot `accept`/`recv`, linked operations, and registered buffers/files.
- [ ] **AF_XDP datapath** - NIC DMA straight into a userspace UMEM. Needs a userspace TCP stack and a NIC with native XDP support, so it is a separate track from the ring work above.
- [ ] **Handcrafted ELF header** - replace GNU `ld` output to reach the absolute minimum binary size.
- [ ] **Developer DSL** - assembly macros for routes, middleware and status returns.
- [x] **Per-version benchmarks** - versioned data, per-version history and README report.
- [x] **C library API** - public `uhttp.h` ABI 3, runtime config (`uhttp_serve`), static route tables and handler chains, exact and segment-boundary URI helpers, request validity fast path and granular error codes, per-request 64-byte scratchpad, request header lookup, staged `uhttp_reply` responses with explicit `uhttp_flush`, checked custom response headers, per-worker governors and stats, deferred handler continuations, lifecycle pause/resume/stop, static archive and example.
- [ ] **Safe static root** - serve a configured document root with normalized paths, MIME types and HEAD/range support instead of the demo's absolute-path reader.
- [x] **Non-blocking handler responses** - handler replies are staged into per-slot buffers and sent asynchronously on the ring by default, with `uhttp_flush` for explicit synchronous sends.
- [x] **Deferred continuations** - `uhttp_async(next, ready)` parks a request without a stack switch; the dispatcher checks `ready(req)` immediately, runs `next` now if true, otherwise saves the route position and keeps the request context and response in one `slot_req[slot]` record. While any slot is parked the non-blocking worker loop checks one background predicate per idle pass, round-robin via `slot_background` and `slot_bidx`, and only blocks in io_uring when none remain. An eventfd wake or backoff timer for parked predicates is not implemented yet.
- [ ] **Runtime-tunable limits** - `MAX_CONN`, `UHTTP_MAX_CONN`, `MAX_ROUTES`, worker count, header/body caps and the response buffer size are compiled in today. Expose them through `uhttp_config` (with a fixed ceiling plus startup sizing) so deployments can resize without reassembling.
- [ ] **Runtime route registration and compiled matching** - register handlers at runtime from outside the server. Workers are separate processes, so this needs a shared route table with a generation counter or a single-process mode, plus a startup-built prefix trie so large route tables do not scan linearly. `NULL`-path middleware must still run for every request.
- [x] **Graceful lifecycle** - per-worker and coordinated pause/resume/stop with graceful and immediate modes, active-response draining, supervisor return and process-shared control. Signals for external reload, bind/init error reporting and structured logging remain future work.
- [ ] **Protocol hardening** - chunked request bodies, precise 413/431/505 errors, and more adversarial/fuzz coverage. Framing validation, `Host` enforcement, and control-character checks are already in place; unsupported `Transfer-Encoding` requests are rejected.

## License

MIT License. Developed independently by [tralsesec](https://github.com/tralsesec)
under [µSystems](https://github.com/u-systems).
