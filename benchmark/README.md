# Benchmarking µHTTP

Three benchmark tracks share one C load generator and one CSV format:

- **Version over version** (`run.sh`) - the same engine at different commits and
  minor versions, so the deltas are meaningful.
- **Release over release** (`versions.sh`) - every released commit rebuilt and
  driven through all four comparison workloads with the same client, so a
  change in loadgen behaviour cannot make an old version look better.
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
### Results by commit

<p align="center"><img src="charts/0.4.0/versions-all.svg" alt="µHTTP throughput and p99 latency by commit" width="880"></p>

| Commit | Version | Throughput | Δ | p50 | p95 | p99 | RSS peak | Errors | Runs | Date |
|:-------|:--------|-----------:|--:|----:|----:|----:|--------:|-------:|-----:|:-----|
| `ff4b922*` | v0.4.0 | 139,832 req/s | -2.3% | 0.20 ms | 0.49 ms | 0.75 ms | 440 kB | 0 | 7 | 2026-12-25 |
| `*` | v0.3.0 | 143,166 req/s | +50.5% | 0.19 ms | 0.48 ms | 0.66 ms | 424 kB | 0 | 3 | 2026-12-25 |
| `6d5467d` | v0.2.0 | 95,105 req/s | +33.3% | 0.33 ms | 0.71 ms | 0.97 ms | 176 kB | 0 | 3 | 2026-12-20 |
| `031a22f` | v0.1.0 | 71,349 req/s | - | 0.42 ms | 0.68 ms | 1.54 ms | 176 kB | 0 | 3 | 2026-12-15 |

<sub>Median per (version, commit), standard runs only. Δ compares each row with the previous version/commit. Throughput: higher is better; p50, p95, p99, RSS: lower is better. A `*` marks an uncommitted working tree. CPU and RSS are server-only; the client's CPU is recorded in the CSV.</sub>
<!-- BENCHMARK_HISTORY_END -->


<!-- VERSIONCOMPARE_FULL_START -->
### Version over version

<p align="center"><img src="charts/0.4.0/versions-compare.svg" alt="µHTTP throughput and p99 by release" width="960"></p>

Batch `versions-20261225T185454Z` · 2 vCPU · QEMU Virtual CPU version 2.5+ · 1024 B static file · medians of the repeats.

| Version | Case | req/s | p50 | p90 | p95 | p99 | p99.9 | CPU s | RSS peak | Bin | Errors |
|:--------|:-----|------:|----:|----:|----:|----:|------:|------:|--------:|----:|-------:|
| v0.1.0 | keep-alive 32 conns, pipeline 16 | 13,826 | 0.50 | 43.96 | 44.04 | 47.92 | 48.13 | 0.26 | 92 kB | 6.2 kB | 0 |
| v0.1.0 | close 32 connections | 36,245 | 0.41 | 0.69 | 0.80 | 1.42 | 2.17 | 3.63 | 92 kB | 6.2 kB | 0 |
| v0.2.0 | keep-alive 1 connection | 29,259 | 0.02 | 0.03 | 0.04 | 0.05 | 0.90 | 2.49 | 28 kB | 6.3 kB | 0 |
| v0.2.0 | keep-alive 32 connections | 94,595 | 0.30 | 0.39 | 0.58 | 1.23 | 1.66 | 4.74 | 92 kB | 6.3 kB | 0 |
| v0.2.0 | keep-alive 32 conns, pipeline 16 | 111,571 | 4.35 | 4.87 | 6.10 | 8.93 | 10.32 | 5.00 | 92 kB | 6.3 kB | 0 |
| v0.2.0 | close 32 connections | 36,974 | 0.41 | 0.68 | 0.80 | 1.40 | 2.01 | 3.68 | 92 kB | 6.3 kB | 0 |
| v0.3.0 | keep-alive 1 connection | 31,732 | 0.02 | 0.03 | 0.03 | 0.04 | 0.81 | 2.31 | 80 kB | 8.8 kB | 0 |
| v0.3.0 | keep-alive 32 connections | 183,542 | 0.16 | 0.18 | 0.20 | 0.75 | 1.39 | 4.72 | 208 kB | 8.8 kB | 0 |
| v0.3.0 | keep-alive 32 conns, pipeline 16 | 163,536 | 1.67 | 2.96 | 3.13 | 3.70 | 5.15 | 4.96 | 212 kB | 8.8 kB | 0 |
| v0.3.0 | close 32 connections | 37,084 | 0.43 | 0.61 | 0.72 | 1.40 | 2.02 | 3.03 | 208 kB | 8.8 kB | 0 |
| v0.4.0 | keep-alive 1 connection | 32,073 | 0.02 | 0.03 | 0.03 | 0.04 | 0.66 | 2.31 | 80 kB | 9.4 kB | 0 |
| v0.4.0 | keep-alive 32 connections | 184,283 | 0.16 | 0.18 | 0.21 | 0.67 | 1.31 | 4.76 | 212 kB | 9.4 kB | 0 |
| v0.4.0 | keep-alive 32 conns, pipeline 16 | 319,701 | 1.31 | 1.59 | 1.83 | 2.39 | 2.97 | 4.94 | 216 kB | 9.4 kB | 0 |
| v0.4.0 | close 32 connections | 37,492 | 0.43 | 0.60 | 0.70 | 1.35 | 2.01 | 3.06 | 212 kB | 9.4 kB | 0 |

<sub>Every release is rebuilt from its own commit and driven by the same C load generator on the same host, one worker, server pinned to CPU 0 and client to CPU 1. The standard 4-worker p1 numbers used for the minor-version table are recorded separately by run.sh.</sub>
<!-- VERSIONCOMPARE_FULL_END -->


<!-- COMPARISON_START -->
### Cross-engine comparison

<p align="center"><img src="charts/0.4.0/compare-all.svg" alt="µHTTP vs Mongoose vs libmicrohttpd throughput and p99" width="960"></p>

Batch `20261225T181220Z` · 2 vCPU · QEMU Virtual CPU version 2.5+ · 1024 B static file · medians of the repeats.

| Engine | Case | req/s | p50 | p90 | p95 | p99 | p99.9 | CPU s | RSS peak | Bin | Lib | Errors |
|:-------|:-----|------:|----:|----:|----:|----:|------:|------:|--------:|----:|----:|-------:|
| µHTTP | 1 worker, keep-alive, 1 conn, p1 | 33,759 | 0.02 | 0.03 | 0.03 | 0.04 | 0.52 | 2.33 | 80 kB | 9.4 kB | - | 0 |
| µHTTP | 4 workers, keep-alive, 32 conns, p1 | 136,638 | 0.20 | 0.41 | 0.50 | 0.68 | 1.25 | 4.82 | 436 kB | 9.4 kB | - | 0 |
| µHTTP | 1 worker, keep-alive, 32 conns, p1 | 181,939 | 0.16 | 0.19 | 0.21 | 0.67 | 1.37 | 4.76 | 212 kB | 9.4 kB | - | 0 |
| µHTTP | 1 worker, keep-alive, 32 conns, p16 | 325,434 | 1.30 | 1.57 | 1.74 | 2.26 | 2.92 | 4.95 | 216 kB | 9.4 kB | - | 0 |
| µHTTP | 1 worker, close, 32 conns, p1 | 38,728 | 0.42 | 0.57 | 0.64 | 1.12 | 1.89 | 3.12 | 212 kB | 9.4 kB | - | 0 |
| Mongoose | 1 event loop, keep-alive, 1 conn, p1 | 28,098 | 0.03 | 0.03 | 0.04 | 0.05 | 0.53 | 2.85 | 1.8 MB | 180.6 kB | - | 0 |
| Mongoose | 1 event loop, keep-alive, 32 conns, p1 | 93,259 | 0.32 | 0.36 | 0.43 | 0.88 | 1.51 | 4.82 | 2.8 MB | 180.6 kB | - | 0 |
| Mongoose | 1 event loop, keep-alive, 32 conns, p16 | 88,105 | 3.11 | 5.40 | 5.71 | 6.16 | 7.01 | 5.00 | 2.8 MB | 180.6 kB | - | 0 |
| Mongoose | 1 event loop, close, 32 conns, p1 | 24,554 | 1.24 | 1.39 | 1.54 | 2.02 | 2.52 | 4.90 | 2.8 MB | 180.6 kB | - | 0 |
| libmicrohttpd | internal thread, keep-alive, 1 conn, p1 | 28,566 | 0.03 | 0.03 | 0.04 | 0.05 | 0.60 | 3.05 | 4.3 MB | 16.2 kB | 229.9 kB | 0 |
| libmicrohttpd | internal thread, keep-alive, 32 conns, p1 | 73,448 | 0.41 | 0.48 | 0.51 | 1.07 | 1.51 | 4.86 | 5.3 MB | 16.2 kB | 229.9 kB | 0 |
| libmicrohttpd | internal thread, keep-alive, 32 conns, p16 | 71,838 | 3.83 | 6.70 | 7.05 | 7.64 | 8.86 | 4.99 | 5.5 MB | 16.2 kB | 229.9 kB | 0 |
| libmicrohttpd | internal thread, close, 32 conns, p1 | 40,236 | 0.42 | 0.61 | 0.69 | 1.25 | 1.87 | 4.37 | 5.3 MB | 16.2 kB | 229.9 kB | 0 |

<sub>Server CPU seconds during the measured window (can exceed the wall-clock duration with multiple workers). RSS is the summed resident set of the server process group from /proc. Bin/Lib are file sizes; libc is not counted. `-` means the engine is statically linked or the field was not recorded. req/s: higher is better; p50..p99.9, CPU, RSS and size: lower is better.</sub>

#### Footprint

<p align="center"><img src="charts/0.4.0/footprint.svg" alt="µHTTP vs Mongoose vs libmicrohttpd footprint" width="960"></p>

| Engine | Version | Binary | Shared lib | RSS idle | RSS peak |
|:-------|:--------|-------:|-----------:|---------:|---------:|
| µHTTP | 0.4.0 | 9.4 kB | - | 72 kB | 80 kB |
| Mongoose | 7.24 | 180.6 kB | - | 1.8 MB | 1.8 MB |
| libmicrohttpd | 1.0.1 | 16.2 kB | 229.9 kB | 4.3 MB | 4.3 MB |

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


<!-- HEY_START -->
### Standard-client cross-check (`hey`)

<p align="center"><img src="charts/0.4.0/hey.svg" alt="µHTTP vs Mongoose vs libmicrohttpd measured with hey" width="960"></p>

Batch `hey-20261225T181704Z` · external tool, no pipelining · medians of the repeats.

| Case | µHTTP | Mongoose | libmicrohttpd |
|:-----|------:|---------:|--------------:|
| keep-alive 1 connection | 16,523 req/s | 14,957 req/s | 15,071 req/s |
| keep-alive 32 connections | 43,461 req/s | 44,797 req/s | 40,888 req/s |
| close 32 connections | 13,982 req/s | 14,218 req/s | 13,321 req/s |

| p99 | µHTTP | Mongoose | libmicrohttpd |
|:----|------:|---------:|--------------:|
| keep-alive 1 connection | 0.10 ms | 0.10 ms | 0.10 ms |
| keep-alive 32 connections | 1.60 ms | 1.60 ms | 1.70 ms |
| close 32 connections | 4.20 ms | 4.60 ms | 4.30 ms |

<sub>External sanity check with `hey`; it does not pipeline, so only these cases are comparable. req/s: higher is better; latency: lower is better. Host-specific, like the rest of this file.</sub>
<!-- HEY_END -->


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
| `versions.sh` | Rebuild released commits and record the full release comparison. |
| `versions.tsv` | Released version -> commit map used by `versions.sh`. |
| `compare.sh` | Build and benchmark µHTTP, Mongoose and libmicrohttpd on the same host. |
| `hey.sh` | External cross-check: same engines driven by the standard `hey` tool. |
| `hey_record.py` | Parse a `hey` run into a `results.csv` row (tool=`hey`). |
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

# Rebuild every release and compare it with the current client
./benchmark/versions.sh
./benchmark/versions.sh --quick --report          # 2s per case, update READMEs

# Standard-client cross-check with the external `hey` tool
./benchmark/hey.sh --duration 6 --repeats 3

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
| `--workers` | `WORKERS` | `4` | µHTTP `WORKER_CORES`. |
| `--taskset-server` | `TASKSET_SERVER` | unset | Pin the server with `taskset -c`. |
| `--taskset-client` | `TASKSET_CLIENT` | unset | Pin the load generator with `taskset -c`. |

The payload is a generated 1 KiB file (`PAYLOAD_BYTES`) at
`/tmp/uhttp-bench-payload-<size>.txt`, so the measurement is dominated by
request handling rather than disk I/O.

`compare.sh` uses one event loop / one worker for every engine, pins the server
to CPU 0 and the load generator to CPU 1 (µHTTP pins its own workers, so the
server must start at CPU 0), and repeats each case `--repeats` times (default 3,
median reported). A final row runs µHTTP with its default 4 workers unpinned.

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
`TCP_NODELAY` on every accepted connection, so the header and body writes leave
back-to-back.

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
