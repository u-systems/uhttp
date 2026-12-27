# Benchmarking µHTTP

Three benchmark tracks share one C load generator and one CSV format:

- **Version over version** (`run.sh`) - the same engine at different commits and
  minor versions, so the deltas are meaningful.
- **Release over release** (`versions.sh`) - the latest three versions (current
  plus the previous two releases) rebuilt from their commits and driven through
  all four comparison workloads with the same client, so a change in loadgen
  behaviour cannot make an old version look better.
- **Cross-engine** (`compare.sh`) - µHTTP against Mongoose 7.24 and GNU
  libmicrohttpd 1.0.1 on the same host, with one event loop / one worker each.

The load generator is a single self-contained C program
(`benchmark/loadgen.c`, epoll + non-blocking sockets). It is used for every
engine, so numbers are comparable across projects rather than across tools.
Version runs need only `as`, `ld`, `git`, `gcc` and `python3`; the comparison
also fetches the two libraries with `benchmark/third_party/fetch.sh`.

## What is measured

Each run drives HTTP/1.1 traffic against a static file and records:

- **Throughput** - successful requests per second
- **Latency** - average, min, p50, p90, p95, p99, p99.9, max, standard deviation
  (in milliseconds, one sample per completed request)
- **Server CPU** - user, system and total seconds for the server process group,
  sampled from `/proc/<pgid>/stat`
- **Footprint** - idle and peak resident set size from `/proc/<pgid>/statm`,
  plus the server binary and shared-library sizes
- **Errors** - failed/refused/reset connections and malformed responses

`--mode keepalive` reuses connections and can pipeline requests; `--mode close`
opens and closes a connection per request. The default workload is keep-alive
with 32 connections and pipeline 1.

Results are appended per run to `data/results.csv`. `report.py` groups the
standard version runs by **minor version** (median) for the table in the
top-level `README.md`, and by **commit** for the history below. Comparison
batches are reported separately and never mixed into the version table.

## Results

<!-- BENCHMARK_HISTORY_START -->
### Results by version

<p align="center"><img src="charts/0.5.0/versions-all.svg" alt="µHTTP throughput and p99 latency by version" width="880"></p>

| Commit | Version | Throughput | Δ | p50 | p95 | p99 | RSS peak | Errors | Runs | Date |
|:-------|:--------|-----------:|--:|----:|----:|----:|--------:|-------:|-----:|:-----|
| `*` | v0.5.0 | 173,067 req/s | +23.8% | 0.18 ms | 0.32 ms | 1.19 ms | 360 kB | 0 | 3 | 2026-12-27 |
| `0a00d12` | v0.4.0 | 139,832 req/s | -2.3% | 0.20 ms | 0.49 ms | 0.75 ms | 440 kB | 0 | 7 | 2026-12-25 |
| `62e3a10` | v0.3.0 | 143,166 req/s | +50.5% | 0.19 ms | 0.48 ms | 0.66 ms | 424 kB | 0 | 3 | 2026-12-25 |
| `6d5467d` | v0.2.0 | 95,105 req/s | +33.3% | 0.33 ms | 0.71 ms | 0.97 ms | 176 kB | 0 | 3 | 2026-12-20 |
| `031a22f` | v0.1.0 | 71,349 req/s | - | 0.42 ms | 0.68 ms | 1.54 ms | 176 kB | 0 | 3 | 2026-12-15 |

<sub>Median per version, standard runs only. Δ compares each row with the previous version. Throughput: higher is better; p50, p95, p99, RSS: lower is better. A `*` marks the current, unreleased version (measured from the working tree). CPU and RSS are server-only; the client's CPU is recorded in the CSV.</sub>
<!-- BENCHMARK_HISTORY_END -->

Exact-version history: every recorded run for a version, median of the standard
keep-alive workload. The current unreleased version shows `*` because it was
measured from the working tree, not a committed release.


<!-- VERSIONCOMPARE_FULL_START -->
### Version over version

<p align="center"><img src="charts/0.5.0/versions-compare.svg" alt="µHTTP throughput and p99 by release" width="960"></p>

Batch `versions-20261227T132702Z` · 2 vCPU · QEMU Virtual CPU version 2.5+ · 1024 B static file · medians of the repeats.

| Version | Case | req/s | p50 | p90 | p95 | p99 | p99.9 | CPU s | RSS peak | Bin | Errors |
|:--------|:-----|------:|----:|----:|----:|----:|------:|------:|--------:|----:|-------:|
| v0.5.0 | keep-alive 1 connection | 42,238 | 0.02 | 0.02 | 0.02 | 0.03 | 0.47 | 1.84 | 132 kB | 16.4 kB | 0 |
| v0.5.0 | keep-alive 32 connections | 246,391 | 0.11 | 0.18 | 0.22 | 0.32 | 1.22 | 4.68 | 268 kB | 16.4 kB | 0 |
| v0.5.0 | keep-alive 32 conns, pipeline 16 | 689,389 | 0.34 | 0.68 | 1.20 | 4.87 | 15.37 | 4.89 | 284 kB | 16.4 kB | 0 |
| v0.5.0 | close 32 connections | 38,926 | 0.37 | 0.58 | 0.62 | 1.10 | 1.86 | 2.46 | 264 kB | 16.4 kB | 0 |
| v0.4.0 | keep-alive 1 connection | 35,074 | 0.02 | 0.03 | 0.03 | 0.04 | 0.52 | 2.32 | 80 kB | 9.4 kB | 0 |
| v0.4.0 | keep-alive 32 connections | 194,473 | 0.15 | 0.17 | 0.19 | 0.50 | 1.22 | 4.80 | 212 kB | 9.4 kB | 0 |
| v0.4.0 | keep-alive 32 conns, pipeline 16 | 336,686 | 1.27 | 1.50 | 1.58 | 2.09 | 2.69 | 4.96 | 216 kB | 9.4 kB | 0 |
| v0.4.0 | close 32 connections | 39,266 | 0.42 | 0.57 | 0.64 | 1.16 | 1.81 | 3.07 | 212 kB | 9.4 kB | 0 |
| v0.3.0 | keep-alive 1 connection | 36,242 | 0.02 | 0.03 | 0.03 | 0.04 | 0.53 | 2.31 | 80 kB | 8.8 kB | 0 |
| v0.3.0 | keep-alive 32 connections | 195,353 | 0.15 | 0.17 | 0.20 | 0.58 | 1.30 | 4.75 | 208 kB | 8.8 kB | 0 |
| v0.3.0 | keep-alive 32 conns, pipeline 16 | 175,087 | 1.57 | 2.76 | 2.92 | 3.13 | 3.80 | 4.98 | 212 kB | 8.8 kB | 0 |
| v0.3.0 | close 32 connections | 40,003 | 0.41 | 0.55 | 0.62 | 1.17 | 1.89 | 3.05 | 208 kB | 8.8 kB | 0 |

<sub>Every release is rebuilt from its own commit and driven by the same C load generator on the same host, one worker, server pinned to CPU 0 and client to CPU 1. The standard p1 numbers used for the minor-version table are recorded separately by run.sh.</sub>
<!-- VERSIONCOMPARE_FULL_END -->

Per-case release comparison: every release is rebuilt from its own commit and
measured in one batch on the same host, one worker pinned to CPU 0 and the load
generator to CPU 1, medians of the repeats. It shows code-to-code differences
for each workload, not a history of the project.


<!-- COMPARISON_START -->
### Cross-engine comparison

<p align="center"><img src="charts/0.5.0/compare-all.svg" alt="µHTTP vs Mongoose vs libmicrohttpd throughput and p99" width="960"></p>

Batch `20261227T133057Z` · 2 vCPU · QEMU Virtual CPU version 2.5+ · 1024 B static file · medians of the repeats.

| Engine | Case | req/s | p50 | p90 | p95 | p99 | p99.9 | CPU s | RSS peak | Bin | Lib | Errors |
|:-------|:-----|------:|----:|----:|----:|----:|------:|------:|--------:|----:|----:|-------:|
| µHTTP | 1 worker, keep-alive, 1 conn, p1 | 41,993 | 0.02 | 0.02 | 0.02 | 0.03 | 0.50 | 1.85 | 136 kB | 16.4 kB | - | 0 |
| µHTTP | 4 workers, keep-alive, 32 conns, p1 | 160,424 | 0.18 | 0.28 | 0.39 | 1.00 | 3.41 | 3.93 | 552 kB | 16.4 kB | - | 0 |
| µHTTP | 1 worker, keep-alive, 32 conns, p1 | 244,867 | 0.11 | 0.18 | 0.22 | 0.33 | 1.31 | 4.64 | 268 kB | 16.4 kB | - | 0 |
| µHTTP | 1 worker, keep-alive, 32 conns, p16 | 687,763 | 0.34 | 0.69 | 1.15 | 4.61 | 14.76 | 4.87 | 276 kB | 16.4 kB | - | 0 |
| µHTTP | 1 worker, close, 32 conns, p1 | 38,460 | 0.38 | 0.58 | 0.65 | 1.10 | 1.86 | 2.48 | 268 kB | 16.4 kB | - | 0 |
| Mongoose | 1 event loop, keep-alive, 1 conn, p1 | 29,909 | 0.03 | 0.03 | 0.04 | 0.04 | 0.51 | 2.83 | 1.8 MB | 180.6 kB | - | 0 |
| Mongoose | 1 event loop, keep-alive, 32 conns, p1 | 98,166 | 0.30 | 0.34 | 0.42 | 0.88 | 1.41 | 4.83 | 2.7 MB | 180.6 kB | - | 0 |
| Mongoose | 1 event loop, keep-alive, 32 conns, p16 | 47,303 | 2.94 | 5.11 | 5.41 | 5.82 | 7.54 | 2.54 | 2.8 MB | 180.6 kB | - | 0 |
| Mongoose | 1 event loop, close, 32 conns, p1 | 25,468 | 1.20 | 1.32 | 1.51 | 1.97 | 2.63 | 4.90 | 2.9 MB | 180.6 kB | - | 0 |
| libmicrohttpd | internal thread, keep-alive, 1 conn, p1 | 29,116 | 0.03 | 0.03 | 0.04 | 0.05 | 0.66 | 3.02 | 4.4 MB | 16.2 kB | 229.9 kB | 0 |
| libmicrohttpd | internal thread, keep-alive, 32 conns, p1 | 75,372 | 0.40 | 0.46 | 0.50 | 1.08 | 1.60 | 4.85 | 5.3 MB | 16.2 kB | 229.9 kB | 0 |
| libmicrohttpd | internal thread, keep-alive, 32 conns, p16 | 75,376 | 3.65 | 6.35 | 6.71 | 7.23 | 8.39 | 4.99 | 5.5 MB | 16.2 kB | 229.9 kB | 0 |
| libmicrohttpd | internal thread, close, 32 conns, p1 | 40,595 | 0.41 | 0.61 | 0.70 | 1.24 | 1.89 | 4.38 | 5.1 MB | 16.2 kB | 229.9 kB | 0 |

<sub>Server CPU seconds during the measured window (can exceed the wall-clock duration with multiple workers). RSS is the summed resident set of the server process group from /proc. Bin/Lib are file sizes; libc is not counted. `-` means the engine is statically linked or the field was not recorded. req/s: higher is better; p50..p99.9, CPU, RSS and size: lower is better.</sub>

#### Footprint

<p align="center"><img src="charts/0.5.0/footprint.svg" alt="µHTTP vs Mongoose vs libmicrohttpd footprint" width="960"></p>

| Engine | Version | Binary | Shared lib | RSS idle | RSS peak |
|:-------|:--------|-------:|-----------:|---------:|---------:|
| µHTTP | 0.5.0 | 16.4 kB | - | 116 kB | 136 kB |
| Mongoose | 7.24 | 180.6 kB | - | 1.7 MB | 1.8 MB |
| libmicrohttpd | 1.0.1 | 16.2 kB | 229.9 kB | 4.2 MB | 4.4 MB |

<sub>Lower is better for all three. µHTTP is a freestanding static ELF; Mongoose and libmicrohttpd link a C runtime, and the latter a shared library.</sub>

#### Feature comparison (not a ranking)

| Feature | µHTTP | Mongoose 7.24 | libmicrohttpd 1.0.1 |
|:--------|:------|:--------------|:--------------------|
| HTTP/1.1 keep-alive | yes | yes | yes |
| Pipelining (exercised here) | yes | yes | yes |
| Static file serving built in | yes | yes | no (library) |
| Application request handler | yes | yes | yes |
| TLS | no | optional (not built) | optional (not built) |
| WebSocket | no | yes | no |
| HTTP/2 | no | no | no |
| Response compression | no | no | no |
| CGI | no | no | no |
| Worker model | process per CPU | single event loop | internal thread |
| License | MIT | GPL-2.0 / commercial | LGPL-2.1+ |

<sub>Only the core HTTP/1.1 subset is exercised by this benchmark; the feature column is a summary of each project's documented surface, not a test result. "Optional" means the library can be built with it; this comparison builds the plain HTTP servers.</sub>
<!-- COMPARISON_END -->

Cross-engine comparison: one event loop per engine (µHTTP one worker, Mongoose
one event loop, libmicrohttpd one internal thread), server pinned to CPU 0 and
client to CPU 1, same payload and host. Medians of the repeats. The 4-worker
µHTTP row is unpinned.


<!-- HEY_START -->
### Standard-client cross-check (`hey`)

<p align="center"><img src="charts/0.5.0/hey.svg" alt="µHTTP vs Mongoose vs libmicrohttpd measured with hey" width="960"></p>

Batch `hey-20261227T133506Z` · external tool, no pipelining · medians of the repeats.

| Case | µHTTP | Mongoose | libmicrohttpd |
|:-----|------:|---------:|--------------:|
| keep-alive 1 connection | 19,332 req/s | 15,440 req/s | 15,352 req/s |
| keep-alive 32 connections | 45,114 req/s | 46,400 req/s | 43,577 req/s |
| close 32 connections | 14,774 req/s | 14,327 req/s | 13,611 req/s |

| p99 | µHTTP | Mongoose | libmicrohttpd |
|:----|------:|---------:|--------------:|
| keep-alive 1 connection | 0.10 ms | 0.10 ms | 0.10 ms |
| keep-alive 32 connections | 1.50 ms | 1.60 ms | 1.60 ms |
| close 32 connections | 3.90 ms | 4.70 ms | 4.20 ms |

<sub>External sanity check with `hey`; it does not pipeline, so only these cases are comparable. req/s: higher is better; latency: lower is better. Host-specific, like the rest of this file.</sub>
<!-- HEY_END -->

External cross-check with `hey`; it covers keep-alive and close workloads only,
so the bundled C load generator can be sanity-checked against a widely used
tool.


### Where the version comes from

The version label is derived from the **current branch**, so cutting a
`v0.2.0` branch is all it takes to record `v0.2.0` data:

| Branch | Recorded version |
|--------|------------------|
| `v0.2.0`, `0.2.0`, `release/0.2.0` | `0.2.0` |
| `release/0.3.0-rc1` | `0.3.0-rc1` |
| `main`, `develop`, `feature/*` | falls back to the `VERSION` file |

In CI the checkout is detached, so `GITHUB_REF_NAME` / `GITHUB_HEAD_REF` are
used as the branch. `--version` still overrides everything. Print the resolved
label with `./benchmark/run.sh --print-version`.

## Files

| File | Purpose |
|------|---------|
| `loadgen.c` | C epoll load generator; emits JSON with latency percentiles, CPU and RSS. |
| `record.sh` | Start one server, run the load generator, append one CSV row. Shared by both tracks. |
| `run.sh` | Build the current (or an older) revision and record a version-over-version run. |
| `versions.sh` | Rebuild the latest three released commits and record the full release comparison. |
| `versions.tsv` | Released version -> commit map used by `versions.sh`. |
| `compare.sh` | Build and benchmark µHTTP, Mongoose and libmicrohttpd on the same host. |
| `hey.sh` | External cross-check: same engines driven by the standard `hey` tool. |
| `hey_record.py` | Parse a `hey` run into a `results.csv` row (tool=`hey`). |
| `profile.sh` | Build the working tree with symbols, run one worker under load, and sample hot functions with `profile.py`. |
| `profile.py` | Small ptrace RIP sampler; aggregates user samples by text symbol. Does not touch the CSV or READMEs. |
| `report.py` | Aggregate the CSV, write the charts, inject all README blocks. |
| `servers/mongoose_server.c` | Minimal Mongoose static-file server used for the comparison. |
| `servers/mhd_server.c` | Minimal libmicrohttpd static-file server used for the comparison. |
| `third_party/fetch.sh` | Fetch pinned Mongoose/libmicrohttpd build inputs; nothing is vendored. |
| `data/results.csv` | Per-run results (committed). |
| `data/raw/` | Per-run logs + JSON (git-ignored). |
| `charts/` | Committed SVG charts rendered by `report.py` and embedded in the READMEs. |
| `install-hooks.sh` | Optional local `post-commit` hook. |

## Usage

```bash
# Benchmark the current working tree, record it and update the README
./benchmark/run.sh

# Print the version that would be recorded (from the branch)
./benchmark/run.sh --print-version

# Benchmark an older revision (version read from its VERSION file/tag)
./benchmark/run.sh --rev v0.1.0
./benchmark/run.sh --rev v0.1.0 --version 0.1.0   # force a label

# Record without touching the README
./benchmark/run.sh --no-report

# Compare against Mongoose and libmicrohttpd (fetches them on first run)
./benchmark/compare.sh
./benchmark/compare.sh --quick --no-report        # 2s per case, no README
./benchmark/compare.sh --report                   # regenerate both READMEs

# Rebuild the latest three releases and compare them with the current client
./benchmark/versions.sh
./benchmark/versions.sh --quick --report          # 2s per case, update READMEs

# Standard-client cross-check with the external `hey` tool
./benchmark/hey.sh --duration 6 --repeats 3

# Local function-level profile (ptrace RIP sampling, no perf required)
./benchmark/profile.sh --quick
./benchmark/profile.sh --duration 5 --connections 32 --pipeline 16
./benchmark/run.sh --profile --mode close --duration 5  # same, via run.sh

# Rebuild the chart/READMEs from existing data only
python3 benchmark/report.py
```

### Dependencies

`run.sh` needs `as`, `ld`, `git`, `gcc` and `python3`. `compare.sh` additionally
runs `./benchmark/third_party/fetch.sh`, which:

- downloads the Mongoose 7.24 source tarball (GPL-2.0-only or commercial), and
- installs libmicrohttpd 1.0.1 headers/library from the system (via `pkg-config`)
  or from Debian/Ubuntu packages unpacked into `benchmark/third_party/mhd`
  (LGPL-2.1-or-later) without needing root.

Both libraries are benchmark-only and are never vendored or linked into µHTTP.
Set `MONGOOSE_SRC=/path` to reuse a local Mongoose checkout offline.

`hey.sh` needs the external `hey` load generator
(`go install github.com/rakyll/hey@latest`); it is only used for the
cross-check section.

`profile.sh` additionally needs `nm` and a kernel allowing `ptrace` on the
worker (same UID; `ptrace_scope=0` on this VM). It builds an unstripped profile
binary under `benchmark/build/`, samples one worker's user RIP, and reports
samples by function; `--sites` also lists the hot instruction offsets. Kernel
time spent inside a syscall is attributed to the instruction after that
syscall; it never writes to `results.csv` or the READMEs.
`run.sh --profile` delegates to it for the current working tree only. Profiling
is manual and optional: it is not part of the post-commit hook or the version
recording suite, and it cannot be combined with `--rev`.

### Configuration

Pass flags or set the matching environment variables:

| Flag | Env | Default | Meaning |
|------|-----|---------|---------|
| `--port` | `PORT` | `18080` | Listening port for the benchmark server. |
| `--duration` | `DURATION` | `10` | Measured seconds per run. |
| `--warmup` | `WARMUP` | `2` | Discarded warm-up seconds. |
| `--connections` | `CONNECTIONS` | `32` | Concurrent client connections. |
| `--pipeline` | `PIPELINE` | `1` | Requests written per connection per batch. |
| `--mode` | `MODE` | `keepalive` | `keepalive` or `close`. |
| `--workers` | `WORKERS` | `2` | µHTTP `WORKER_CORES`. |
| `--taskset-server` | `TASKSET_SERVER` | unset | Pin the server with `taskset -c`. |
| `--taskset-client` | `TASKSET_CLIENT` | unset | Pin the load generator with `taskset -c`. |

The payload is a generated 1 KiB file (`PAYLOAD_BYTES`) at
`/tmp/uhttp-bench-payload-<size>.txt`, so the measurement is dominated by
request handling rather than disk I/O.

`compare.sh` uses one event loop / one worker for every engine, pins the server
to CPU 0 and the load generator to CPU 1 (µHTTP pins its own workers, so the
server must start at CPU 0), and repeats each case `--repeats` times (default 3,
median reported). A final row runs µHTTP with 4 workers unpinned.

| Flag | Default | Meaning |
|------|---------|---------|
| `--quick` | off | 2s measured, 1s warmup. |
| `--duration` / `--warmup` | 5 / 1 | Per-case timing. |
| `--repeats` | 3 | Repetitions per engine/case. |
| `--base-port` | 18200 | First port; each case uses the next one. |
| `--no-pin` | off | Do not pin server/client to separate CPUs. |
| `--report` | off | Regenerate the README tables after the run. |

### Notes on fairness

- Run comparisons on the **same machine** when it matters; CI runners are noisy
  and often shared. All comparison rows record the host CPU count/model.
- Keep `--connections`, `--workers`, `--mode`, `--pipeline` and the payload
  identical between engines and versions.
- Compare **one worker to one event loop**: µHTTP gets one pinned process,
  Mongoose one event loop, libmicrohttpd one internal thread.
- µHTTP's error column stays 0 in the recorded runs; a non-zero value means the
  load generator saw a refused/reset connection or a malformed response.
- In `close` mode the load generator reads the full response and then resets the
  socket (`SO_LINGER=0`), so back-to-back runs do not accumulate `TIME_WAIT`
  entries and exhaust the ephemeral port range.
- A run where the server produces almost no responses over the measured window
  (a startup/OS scheduling stall, not a real result) is refused and retried up
  to five times; only completed runs reach `results.csv`.
- Old revisions that hard-code port 80 are patched only for the port so they can
  be benchmarked unprivileged; no performance-relevant code is changed.

### TCP_NODELAY / keep-alive

Keep-alive numbers depend on Nagle: without `TCP_NODELAY` on the accepted
socket, a plain client stalls ~40 ms per request (Nagle waits for the ACK of
the header segment while the client sits on its delayed-ACK timer). µHTTP sets
`TCP_NODELAY` once on the listening socket; Linux inherits it on every accepted
connection, so the header and body writes leave back-to-back without a
per-connection `setsockopt` syscall. `SO_SNDTIMEO` is inherited the same way.

A standard client cross-check with `hey` (`-z 6s`) shows the fix directly:

| engine | before | after |
|:-------|-------:|------:|
| µHTTP keep-alive, 1 conn | 22 req/s | 15,928 req/s |
| µHTTP keep-alive, 32 conns | 721 req/s | 39,564 req/s |

The load generator deliberately does **not** use `TCP_QUICKACK`; it behaves
like a normal client, so the numbers do not depend on a client-side ACK hack.

## Recording results

Benchmarks are recorded on a **known host**. Shared CI runners have different
(and often faster) CPUs, so their numbers are not comparable and are not written
to `results.csv`; `report.py` also ignores rows from a different host than the
baseline. CI (`.github/workflows/ci.yml`) only builds and runs the test suite.

### Local post-commit hook (optional)

To record a data point after every local commit:

```bash
./benchmark/install-hooks.sh          # install
./benchmark/install-hooks.sh --uninstall
```

The hook runs with a short duration (`UHTTP_BENCH_DURATION`, default 5s,
`UHTTP_BENCH_CONNECTIONS`, default 32) in a detached session so it survives the
commit, and skips commits that contain `[skip benchmark]`. Set
`UHTTP_SKIP_BENCHMARK=1` for a single commit. If another run is already in
progress it waits (up to `UHTTP_BENCH_LOCK_WAIT`, default 600s) so every commit
still gets a data point. It appends to the CSV and updates the working tree;
commit those changes yourself when convenient.

### Manual

```bash
./benchmark/run.sh --report        # record current tree, refresh tables + charts
./benchmark/compare.sh --report    # refresh the cross-engine comparison
git add benchmark/data/results.csv benchmark/charts README.md benchmark/README.md
git commit -m "Record benchmark"
```
