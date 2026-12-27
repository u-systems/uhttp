#!/usr/bin/env python3
"""
report.py - turn benchmark rows into README tables and charts.

Reads benchmark/data/results.csv (one row per run). Rows recorded by the C
epoll load generator carry the full metric set (p50..p99.9, CPU, RSS, size);
older python-asyncio rows are kept for provenance but excluded from the
version/history tables.

It writes:
  - the minor-version table + chart in README.md
  - the compact cross-engine summary + chart in README.md
  - the per-version history and the full cross-engine table + chart in
    benchmark/README.md
  - committed SVGs under benchmark/charts/

Usage:
    python3 benchmark/report.py
    python3 benchmark/report.py --batch 20261215T100000Z
    python3 benchmark/report.py --limit 12 --history-limit 50
"""

import argparse
import csv
import datetime as _dt
import math
import os
import re
import statistics
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CSV_PATH = os.path.join(ROOT, "benchmark", "data", "results.csv")
CHART_DIR = os.path.join(ROOT, "benchmark", "charts")
VERSIONS_CHART = "versions.svg"
VERSIONS_ALL_CHART = "versions-all.svg"
VERSIONCMP_CHART = "versions-compare.svg"
COMPARE_CHART = "compare.svg"
COMPARE_ALL_CHART = "compare-all.svg"
LATENCY_CHART = "latency.svg"
FOOTPRINT_CHART = "footprint.svg"
HEY_CHART = "hey.svg"
CHART_SUBDIR = ""


def readme_chart(name):
    base = "benchmark/charts"
    return f"{base}/{CHART_SUBDIR}/{name}" if CHART_SUBDIR else f"{base}/{name}"


def bench_chart(name):
    base = "charts"
    return f"{base}/{CHART_SUBDIR}/{name}" if CHART_SUBDIR else f"{base}/{name}"
README_PATH = os.path.join(ROOT, "README.md")
BENCH_README_PATH = os.path.join(ROOT, "benchmark", "README.md")
VERSION_PATH = os.path.join(ROOT, "VERSION")

START = "<!-- BENCHMARK_START -->"
END = "<!-- BENCHMARK_END -->"
HISTORY_START = "<!-- BENCHMARK_HISTORY_START -->"
HISTORY_END = "<!-- BENCHMARK_HISTORY_END -->"
VERSIONCMP_START = "<!-- VERSIONCOMPARE_START -->"
VERSIONCMP_END = "<!-- VERSIONCOMPARE_END -->"
VERSIONCMP_FULL_START = "<!-- VERSIONCOMPARE_FULL_START -->"
VERSIONCMP_FULL_END = "<!-- VERSIONCOMPARE_FULL_END -->"
COMPARE_START = "<!-- COMPARE_SUMMARY_START -->"
COMPARE_END = "<!-- COMPARE_SUMMARY_END -->"
COMPARISON_START = "<!-- COMPARISON_START -->"
COMPARISON_END = "<!-- COMPARISON_END -->"
HEY_START = "<!-- HEY_START -->"
HEY_END = "<!-- HEY_END -->"
VERSION_START = "<!-- VERSION_START -->"
VERSION_END = "<!-- VERSION_END -->"

DEFAULT_TOOL = "loadgen-c-epoll"
ENGINE_ORDER = {"uhttp": 0, "mongoose": 1, "libmicrohttpd": 2}
ENGINE_NAME = {
    "uhttp": "µHTTP",
    "mongoose": "Mongoose",
    "libmicrohttpd": "libmicrohttpd",
}

# Palette for the committed SVGs (dark, µSystems orange accent)
C_BG = "#0c0e13"
C_TEXT = "#e6edf3"
C_MUTED = "#7d8590"
C_FAINT = "#4b5261"
C_GRID = "#1c2230"
C_ACCENT = "#ff5a1f"
C_ACCENT2 = "#ff9a5c"
C_DIM = "#2a3040"
C_CUR_TP = C_ACCENT
C_OLD_TP = C_DIM
C_CUR_LAT = C_ACCENT2
C_OLD_LAT = C_DIM
ENGINE_COLOR = {
    "uhttp": "#ff5a1f",
    "mongoose": "#7a8290",
    "libmicrohttpd": "#3f5a78",
}
CASE_LABEL = {
    "keepalive-c1-p1": "keep-alive\n1 connection",
    "keepalive-c32-p1": "keep-alive\n32 connections",
    "keepalive-c32-p16": "keep-alive\n32 conns, pipeline 16",
    "close-c32-p1": "close\n32 connections",
}
CASES = ["keepalive-c1-p1", "keepalive-c32-p1", "keepalive-c32-p16",
         "close-c32-p1"]


# ---------------------------------------------------------------------------
# Loading / formatting
# ---------------------------------------------------------------------------
def read_current_version():
    try:
        with open(VERSION_PATH) as fh:
            return fh.read().strip()
    except FileNotFoundError:
        return ""


def norm_ver(v):
    return (v or "").strip().lstrip("vV")


def semver_key(v):
    m = re.match(r"^(\d+)\.(\d+)\.(\d+)(?:[-+].*)?$", norm_ver(v))
    return tuple(int(x) for x in m.groups()) if m else None


def fnum(v):
    if v is None:
        return None
    v = str(v).strip()
    if not v:
        return None
    try:
        return float(v)
    except ValueError:
        return None


def inum(v):
    f = fnum(v)
    return int(f) if f is not None else None


def median(vals):
    vals = [v for v in vals if v is not None]
    return statistics.median(vals) if vals else None


def fmt_int(v):
    return "-" if v is None else f"{v:,.0f}"


def fmt_rps(v):
    if v is None:
        return "-"
    if v < 10:
        return f"{v:.2f}"
    if v < 100:
        return f"{v:.1f}"
    return f"{v:,.0f}"


def fmt_ms(v):
    return "-" if v is None else f"{v:.2f}"


def fmt_cpu(v):
    return "-" if v is None else f"{v:.2f}"


def fmt_kb(v):
    if v is None:
        return "-"
    if v >= 1024:
        return f"{v / 1024:,.1f} MB"
    return f"{v:,.0f} kB"


def fmt_size(v):
    if v is None:
        return "-"
    if v >= 1024 * 1024:
        return f"{v / (1024 * 1024):,.1f} MB"
    return f"{v / 1024:,.1f} kB"


def fmt_delta(prev, cur):
    if prev is None or cur is None or prev <= 0:
        return "-"
    ratio = cur / prev
    pct = (ratio - 1.0) * 100.0
    if abs(pct) >= 1000.0:
        return f"×{ratio:,.0f}"
    return f"{pct:+.1f}%"


def fmt_pct(x):
    if x is None:
        return "-"
    if abs(x) < 10:
        return f"{x:+.1f}%"
    return f"{x:+.0f}%"


def short_commit(c):
    if not c:
        return ""
    if "+" in c:
        base, _, _flags = c.partition("+")
        return base[:7] + "*"
    return c[:7]


def esc(s):
    return (
        str(s)
        .replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
        .replace('"', "&quot;")
    )


def load_rows(csv_path):
    rows = []
    if not os.path.exists(csv_path):
        return rows
    with open(csv_path, newline="") as fh:
        for raw in csv.DictReader(fh):
            row = {
                "timestamp": raw.get("timestamp", ""),
                "batch": raw.get("batch", ""),
                "target": raw.get("target", "uhttp"),
                "version": norm_ver(raw.get("version", "")),
                "commit": raw.get("commit", ""),
                "label": raw.get("label", ""),
                "mode": raw.get("mode", ""),
                "workers": inum(raw.get("workers")),
                "threads": inum(raw.get("threads")),
                "procs": inum(raw.get("procs")),
                "connections": inum(raw.get("connections")),
                "pipeline": inum(raw.get("pipeline")),
                "duration": fnum(raw.get("duration_s")),
                "requests": fnum(raw.get("requests")),
                "rps": fnum(raw.get("requests_per_sec")),
                "bytes": fnum(raw.get("bytes")),
                "errors": inum(raw.get("errors")),
                "avg": fnum(raw.get("latency_avg_ms")),
                "lat_min": fnum(raw.get("latency_min_ms")),
                "p50": fnum(raw.get("latency_p50_ms")),
                "p90": fnum(raw.get("latency_p90_ms")),
                "p95": fnum(raw.get("latency_p95_ms")),
                "p99": fnum(raw.get("latency_p99_ms")),
                "p999": fnum(raw.get("latency_p999_ms")),
                "lat_max": fnum(raw.get("latency_max_ms")),
                "stddev": fnum(raw.get("latency_stddev_ms")),
                "cpu_user": fnum(raw.get("server_cpu_user_s")),
                "cpu_sys": fnum(raw.get("server_cpu_sys_s")),
                "cpu": fnum(raw.get("server_cpu_total_s")),
                "client_cpu": fnum(raw.get("client_cpu_s")),
                "rss_idle": fnum(raw.get("rss_idle_kb")),
                "rss_peak": fnum(raw.get("rss_peak_kb")),
                "binary_bytes": fnum(raw.get("binary_bytes")),
                "lib_bytes": fnum(raw.get("lib_bytes")),
                "tool": (raw.get("tool") or "").strip(),
                "payload_bytes": fnum(raw.get("payload_bytes")),
                "host_cpus": inum(raw.get("host_cpus")),
                "host_model": (raw.get("host_model") or "").strip(),
            }
            if row["rps"] is None:
                continue
            rows.append(row)
    return rows


def baseline_host(rows, target, tool):
    counts = {}
    for r in rows:
        if r["target"] != target or (tool and r["tool"] != tool):
            continue
        if r["label"].startswith("uhttp-compare"):
            continue
        host = r["host_model"] or "unknown"
        counts[host] = counts.get(host, 0) + 1
    if not counts:
        return None
    return max(counts, key=lambda k: counts[k])


def version_rows(rows, target, tool):
    """Rows used for the version/history tables.

    Comparison batches mix several workloads and engines, so they never belong
    in a version-over-version table. Keep the standard keep-alive, 32-connection,
    pipeline-1 workload and the standard uhttp-version labels. If a user records
    with a custom --label, fall back to all non-comparison standard rows.
    Rows recorded on a different host are dropped so a noisy CI runner cannot
    skew the series.
    """
    comparison_batches = {r["batch"] for r in rows if r["target"] != target}
    host = baseline_host(rows, target, tool)
    base = [
        r
        for r in rows
        if r["target"] == target
        and (not tool or r["tool"] == tool)
        and r["batch"] not in comparison_batches
        and r["mode"] == "keepalive"
        and r["connections"] == 32
        and r["pipeline"] == 1
        and not r["label"].startswith(VERSIONCMP_PREFIX)
        and (host is None or (r["host_model"] or "unknown") == host)
    ]
    preferred = [r for r in base if r["label"].startswith("uhttp-version")]
    picked = preferred or base
    # Keep each version's most recent standard worker configuration so a
    # default-workload change (for example 4 -> 2 workers) does not blend two
    # different setups into one median.
    latest_ts = {}
    latest_workers = {}
    for r in picked:
        ver = r["version"]
        t = r["timestamp"]
        if ver not in latest_ts or t > latest_ts[ver]:
            latest_ts[ver] = t
            latest_workers[ver] = r["workers"]
    return [
        r
        for r in picked
        if r["workers"] == latest_workers.get(r["version"], r["workers"])
    ]


# ---------------------------------------------------------------------------
# Aggregation
# ---------------------------------------------------------------------------
def aggregate_versions(rows, target, tool):
    rows = version_rows(rows, target, tool)
    groups = {}
    for r in rows:
        groups.setdefault(r["version"], []).append(r)

    out = []
    for ver, grp in groups.items():
        dates = [r["timestamp"] for r in grp if r["timestamp"]]
        latest = max(grp, key=lambda r: r["timestamp"]) if dates else grp[0]
        out.append(
            {
                "version": ver,
                "commit": latest["commit"],
                "rps": median([r["rps"] for r in grp]),
                "p50": median([r["p50"] for r in grp]),
                "p95": median([r["p95"] for r in grp]),
                "p99": median([r["p99"] for r in grp]),
                "rss_peak": median([r["rss_peak"] for r in grp]),
                "cpu": median([r["cpu"] for r in grp]),
                "errors": median([r["errors"] for r in grp]),
                "runs": len(grp),
                "workers": median([r["workers"] for r in grp]),
                "connections": median([r["connections"] for r in grp]),
                "tool": ",".join(sorted({r["tool"] for r in grp})),
                "first_seen": min(dates) if dates else "",
                "last_seen": max(dates) if dates else "",
            }
        )

    keys = [semver_key(v["version"]) for v in out]
    if out and all(k is not None for k in keys):
        out.sort(key=lambda v: semver_key(v["version"]) or (0, 0, 0))
    else:
        out.sort(key=lambda v: v["first_seen"])
    return out


def series_key(value):
    k = semver_key(value)
    if k is None:
        return ("other", norm_ver(value))
    return ("semver", k[0], k[1])


def series_label(key):
    return f"{key[1]}.{key[2]}" if key[0] == "semver" else str(key[1])


def series_order(key):
    if key[0] == "semver":
        return (0, key[1], key[2], "")
    return (1, 0, 0, str(key[1]))


def aggregate_series(rows, target, tool):
    rows = version_rows(rows, target, tool)
    groups = {}
    for r in rows:
        groups.setdefault(series_key(r["version"]), []).append(r)

    out = []
    for key, grp in groups.items():
        dates = [r["timestamp"] for r in grp if r["timestamp"]]
        latest = max(grp, key=lambda r: r["timestamp"]) if dates else grp[0]
        out.append(
            {
                "series": key,
                "label": series_label(key),
                "version": latest["version"],
                "commit": latest["commit"],
                "rps": median([r["rps"] for r in grp]) or 0.0,
                "p50": median([r["p50"] for r in grp]) or 0.0,
                "p95": median([r["p95"] for r in grp]) or 0.0,
                "p99": median([r["p99"] for r in grp]) or 0.0,
                "rss_peak": median([r["rss_peak"] for r in grp]),
                "workers": median([r["workers"] for r in grp]),
                "connections": median([r["connections"] for r in grp]),
                "tool": ",".join(sorted({r["tool"] for r in grp})),
                "runs": len(grp),
                "first_seen": min(dates) if dates else "",
            }
        )
    out.sort(key=lambda v: series_order(v["series"]))
    return out


def aggregate_commits(rows, target, tool):
    rows = version_rows(rows, target, tool)
    groups = {}
    for r in rows:
        groups.setdefault(r["version"], []).append(r)

    out = []
    for ver, grp in groups.items():
        dates = [r["timestamp"] for r in grp if r["timestamp"]]
        latest = max(grp, key=lambda r: r["timestamp"]) if dates else grp[0]
        out.append(
            {
                "version": ver,
                "label": f"v{ver}",
                "commit": latest["commit"],
                "rps": median([r["rps"] for r in grp]) or 0.0,
                "p99": median([r["p99"] for r in grp]) or 0.0,
                "rss_peak": median([r["rss_peak"] for r in grp]),
                "runs": len(grp),
                "first_seen": min(dates) if dates else "",
            }
        )
    out.sort(key=lambda v: (semver_key(v["version"]) or (0, 0, 0), v["first_seen"]))
    return out


def pretty_case(row):
    label = row["label"]
    for prefix in ("uhttp-compare-", "uhttp-version-", "mongoose-", "mhd-"):
        if label.startswith(prefix):
            label = label[len(prefix) :]
            break
    parts = []
    workers = row.get("workers")
    if row["target"] == "uhttp":
        parts.append(f"{workers or '?'} worker" + ("s" if (workers or 1) != 1 else ""))
    elif row["target"] == "mongoose":
        parts.append("1 event loop")
    else:
        parts.append("internal thread")
    if row["mode"]:
        parts.append("close" if row["mode"] == "close" else "keep-alive")
    if row["connections"] is not None:
        parts.append(f"{row['connections']} conn" + ("s" if row["connections"] != 1 else ""))
    if row["pipeline"] is not None:
        parts.append(f"p{row['pipeline']}")
    return ", ".join(parts)


# ---------------------------------------------------------------------------
# Comparison data
# ---------------------------------------------------------------------------
def comparison_batch(rows, batch):
    candidates = {}
    for r in rows:
        if not r["batch"] or r["batch"] == "legacy":
            continue
        if r["tool"] == "hey":
            continue
        candidates.setdefault(r["batch"], []).append(r)
    if batch:
        return batch, candidates.get(batch, [])
    usable = []
    for name, grp in candidates.items():
        targets = {r["target"] for r in grp}
        if len(targets) >= 2:
            usable.append((max(r["timestamp"] for r in grp), name))
    if not usable:
        return "", []
    usable.sort()
    name = usable[-1][1]
    return name, candidates[name]


def aggregate_comparison(rows):
    groups = {}
    for r in rows:
        if r["target"] not in ENGINE_ORDER:
            continue
        groups.setdefault((r["target"], r["label"]), []).append(r)

    out = []
    for (target, label), grp in groups.items():
        latest = max(grp, key=lambda r: r["timestamp"])
        out.append(
            {
                "target": target,
                "label": label,
                "mode": latest["mode"],
                "workers": latest["workers"],
                "connections": latest["connections"],
                "pipeline": latest["pipeline"],
                "rps": median([r["rps"] for r in grp]),
                "p50": median([r["p50"] for r in grp]),
                "p90": median([r["p90"] for r in grp]),
                "p95": median([r["p95"] for r in grp]),
                "p99": median([r["p99"] for r in grp]),
                "p999": median([r["p999"] for r in grp]),
                "max": median([r["lat_max"] for r in grp]),
                "cpu": median([r["cpu"] for r in grp]),
                "rss_idle": median([r["rss_idle"] for r in grp]),
                "rss": median([r["rss_peak"] for r in grp]),
                "binary_bytes": median([r["binary_bytes"] for r in grp]),
                "lib_bytes": median([r["lib_bytes"] for r in grp]),
                "errors": median([r["errors"] for r in grp]),
                "runs": len(grp),
                "version": latest["version"],
                "payload": latest["payload_bytes"],
                "host_cpus": latest["host_cpus"],
                "host_model": latest["host_model"],
            }
        )

    def sort_key(v):
        mode_order = 0 if v["mode"] != "close" else 1
        return (
            ENGINE_ORDER.get(v["target"], 9),
            mode_order,
            v["connections"] or 0,
            v["pipeline"] or 0,
            -(v["workers"] or 0),
        )

    out.sort(key=sort_key)
    return out


def case_suffix(row):
    return f"{row['mode']}-c{row['connections']}-p{row['pipeline']}"


def find_case(agg, target, suffix, workers=None):
    if workers is None and target == "uhttp":
        workers = 1
    matches = [
        r
        for r in agg
        if r["target"] == target and case_suffix(r) == suffix
    ]
    if workers is not None:
        preferred = [r for r in matches if r["workers"] == workers]
        if preferred:
            matches = preferred
    return matches[0] if matches else None


def comparison_meta(agg):
    if not agg:
        return ""
    sample = agg[0]
    bits = []
    if sample["host_cpus"]:
        bits.append(f"{sample['host_cpus']} vCPU")
    if sample["host_model"]:
        bits.append(sample["host_model"])
    if sample["payload"]:
        bits.append(f"{int(sample['payload'])} B static file")
    return " · ".join(bits)


# ---------------------------------------------------------------------------
# Static feature matrix (verified only for the core benchmark subset)
# ---------------------------------------------------------------------------
FEATURES = [
    ("HTTP/1.1 keep-alive", "yes", "yes", "yes"),
    ("Pipelining (exercised here)", "yes", "yes", "yes"),
    ("Static file serving built in", "yes", "yes", "no (library)"),
    ("Application request handler", "yes", "yes", "yes"),
    ("TLS", "no", "optional (not built)", "optional (not built)"),
    ("WebSocket", "no", "yes", "no"),
    ("HTTP/2", "no", "no", "no"),
    ("Response compression", "no", "no", "no"),
    ("CGI", "no", "no", "no"),
    ("Worker model", "process per CPU", "single event loop", "internal thread"),
    ("License", "MIT", "GPL-2.0 / commercial", "LGPL-2.1+"),
]


# ---------------------------------------------------------------------------
# Markdown renderers
# ---------------------------------------------------------------------------
def render_version_table(series, current_version, limit):
    cur = semver_key(current_version)
    cur_key = ("semver", cur[0], cur[1]) if cur else None
    shown = list(reversed(series))[:limit]

    lines = [START, "### Results by minor version", ""]
    lines.append(
        f'<p align="center"><img src="{readme_chart('versions.svg')}" '
        'alt="µHTTP throughput and p99 latency by minor version" width="880">'
        "</p>"
    )
    lines.append("")
    lines.append(
        "| Version | Latest | Throughput | Δ throughput | p95 | p99 | Δ p99 | "
        "RSS peak | Runs |"
    )
    lines.append(
        "|:--------|:-------|-----------:|-------------:|----:|----:|------:|"
        "--------:|-----:|"
    )
    for i, v in enumerate(shown):
        asc = len(series) - 1 - i
        prev = series[asc - 1] if asc > 0 else None
        is_cur = cur_key is not None and v["series"] == cur_key
        name = f"**v{v['label']}**" if is_cur else f"v{v['label']}"
        rps = (
            f"**{fmt_rps(v['rps'])} req/s**"
            if is_cur
            else f"{fmt_rps(v['rps'])} req/s"
        )
        commit = f"`{esc(short_commit(v['commit']))}`" if v["commit"] else "`*`"
        if is_cur:
            commit = "`*`"
        d_rps = fmt_delta(prev["rps"], v["rps"]) if prev else "-"
        d_p99 = fmt_delta(prev["p99"], v["p99"]) if prev else "-"
        lines.append(
            f"| {name} | {commit} | {rps} | {d_rps} | {fmt_ms(v['p95'])} ms | "
            f"{fmt_ms(v['p99'])} ms | {d_p99} | {fmt_kb(v['rss_peak'])} | "
            f"{v['runs']} |"
        )

    conns = median([v["connections"] for v in shown]) if shown else None
    workers = shown[0]["workers"] if shown else None
    tools = ",".join(sorted({v["tool"] for v in shown if v["tool"]}))
    now = _dt.datetime.now(_dt.timezone.utc).strftime("%Y-%m-%d")
    lines.append("")
    lines.append(
        "Patch releases are grouped by minor version; exact-version results and "
        "the Mongoose/libmicrohttpd comparison are in "
        "[`benchmark/README.md`](benchmark/README.md)."
    )
    lines.append("")
    lines.append(
        f"<sub>Median of standard runs per minor version · {esc(tools or DEFAULT_TOOL)} · "
        f"{fmt_int(conns)} connections · {fmt_int(workers)} workers · "
        f"updated {now}. Δ is relative to the previous minor version. Throughput: "
        "higher is better; p95, p99 and RSS: lower is better. This is the "
        "standard keep-alive p1 workload only; the full per-case release matrix "
        "is in the Version over version table. Earlier "
        "python-asyncio rows stay in the CSV but are excluded from this table. "
        "Run `benchmark/run.sh` on your own hardware for comparable numbers."
        "</sub>"
    )
    lines.append(END)
    return "\n".join(lines)


def render_history(rows, target, tool, limit, current_version=None):
    rows = version_rows(rows, target, tool)
    cur = semver_key(current_version)
    cur_key = ("semver", cur[0], cur[1]) if cur else None
    groups = {}
    for r in rows:
        groups.setdefault(r["version"], []).append(r)

    entries = []
    for ver, grp in groups.items():
        dates = [r["timestamp"] for r in grp if r["timestamp"]]
        first = min(dates) if dates else ""
        latest = max(grp, key=lambda r: r["timestamp"]) if dates else grp[0]
        k = semver_key(ver)
        rank = (0, k) if k else (1, (0, 0, 0))
        entries.append(
            {
                "version": ver,
                "commit": latest["commit"],
                "rps": median([r["rps"] for r in grp]),
                "p50": median([r["p50"] for r in grp]),
                "p95": median([r["p95"] for r in grp]),
                "p99": median([r["p99"] for r in grp]),
                "rss": median([r["rss_peak"] for r in grp]),
                "errors": median([r["errors"] for r in grp]),
                "runs": len(grp),
                "first_seen": first,
                "last_seen": max(dates) if dates else "",
                "rank": (rank, first),
            }
        )
    entries.sort(key=lambda e: e["rank"])
    if limit > 0 and len(entries) > limit:
        entries = entries[-limit:]

    lines = [HISTORY_START, "### Results by version", ""]
    lines.append(
        f'<p align="center"><img src="{bench_chart('versions-all.svg')}" '
        'alt="µHTTP throughput and p99 latency by version" width="880"></p>'
    )
    lines.append("")
    lines.append(
        "| Commit | Version | Throughput | Δ | p50 | p95 | p99 | RSS peak | "
        "Errors | Runs | Date |"
    )
    lines.append(
        "|:-------|:--------|-----------:|--:|----:|----:|----:|--------:|"
        "-------:|-----:|:-----|"
    )
    deltas = []
    prev = None
    for e in entries:
        deltas.append(fmt_delta(prev["rps"], e["rps"]) if prev else "-")
        prev = e

    for idx in range(len(entries) - 1, -1, -1):
        e = entries[idx]
        d_rps = deltas[idx]
        k = semver_key(e["version"])
        is_cur = (
            cur_key is not None
            and k is not None
            and norm_ver(e["version"]) == norm_ver(current_version)
        )
        if is_cur:
            commit = "`*`"
        else:
            commit = f"`{esc(short_commit(e['commit']))}`" if e["commit"] else "`*`"
        date = (e["last_seen"] or "")[:10]
        lines.append(
            f"| {commit} | v{esc(e['version'])} | {fmt_rps(e['rps'])} req/s | "
            f"{d_rps} | {fmt_ms(e['p50'])} ms | {fmt_ms(e['p95'])} ms | "
            f"{fmt_ms(e['p99'])} ms | {fmt_kb(e['rss'])} | "
            f"{fmt_int(e['errors'])} | {e['runs']} | {date} |"
        )
    lines.append("")
    lines.append(
        "<sub>Median per version, standard runs only. Δ compares each row "
        "with the previous version. Throughput: higher is better; "
        "p50, p95, p99, RSS: lower is better. A `*` marks the current, "
        "unreleased version (measured from the working tree). CPU and RSS are "
        "server-only; the client's CPU is recorded in the CSV.</sub>"
    )
    lines.append(HISTORY_END)
    return "\n".join(lines)


def render_comparison(rows, batch):
    name, batch_rows = comparison_batch(rows, batch)
    agg = aggregate_comparison(batch_rows) if batch_rows else []
    lines = [COMPARISON_START, "### Cross-engine comparison", ""]
    if not agg:
        lines.append(
            "No comparison batch recorded yet. Run `./benchmark/compare.sh`."
        )
        lines.append(COMPARISON_END)
        return "\n".join(lines)

    lines.append(
        f'<p align="center"><img src="{bench_chart('compare-all.svg')}" '
        'alt="µHTTP vs Mongoose vs libmicrohttpd throughput and p99" '
        'width="960"></p>'
    )
    lines.append("")
    meta = comparison_meta(agg)
    if meta:
        lines.append(f"Batch `{esc(name)}` · {esc(meta)} · medians of the repeats.")
        lines.append("")
    lines.append(
        "| Engine | Case | req/s | p50 | p90 | p95 | p99 | p99.9 | CPU s | "
        "RSS peak | Bin | Lib | Errors |"
    )
    lines.append(
        "|:-------|:-----|------:|----:|----:|----:|----:|------:|------:|"
        "--------:|----:|----:|-------:|"
    )
    for r in agg:
        lines.append(
            f"| {ENGINE_NAME.get(r['target'], r['target'])} | "
            f"{esc(pretty_case(r))} | {fmt_rps(r['rps'])} | "
            f"{fmt_ms(r['p50'])} | {fmt_ms(r['p90'])} | {fmt_ms(r['p95'])} | "
            f"{fmt_ms(r['p99'])} | {fmt_ms(r['p999'])} | "
            f"{fmt_cpu(r['cpu'])} | "
            f"{fmt_kb(r['rss'])} | {fmt_size(r['binary_bytes'])} | "
            f"{fmt_size(r['lib_bytes']) if (r['lib_bytes'] or 0) > 0 else '-'} | "
            f"{fmt_int(r['errors'])} |"
        )
    lines.append("")
    lines.append(
        "<sub>Server CPU seconds during the measured window (can exceed the "
        "wall-clock duration with multiple workers). RSS is the summed resident "
        "set of the server process group from /proc. Bin/Lib are file sizes; "
        "libc is not counted. `-` means the engine is statically linked or the "
        "field was not recorded. req/s: higher is better; p50..p99.9, CPU, RSS "
        "and size: lower is better.</sub>"
    )
    lines.append("")
    lines.append("#### Footprint")
    lines.append("")
    lines.append(
        f'<p align="center"><img src="{bench_chart('footprint.svg')}" '
        'alt="µHTTP vs Mongoose vs libmicrohttpd footprint" width="960"></p>'
    )
    lines.append("")
    lines.append("| Engine | Version | Binary | Shared lib | RSS idle | RSS peak |")
    lines.append("|:-------|:--------|-------:|-----------:|---------:|---------:|")
    seen = set()
    for r in agg:
        if r["target"] in seen:
            continue
        seen.add(r["target"])
        same = [x for x in agg if x["target"] == r["target"]]
        lines.append(
            f"| {ENGINE_NAME.get(r['target'], r['target'])} | "
            f"{esc(r['version'])} | {fmt_size(r['binary_bytes'])} | "
            f"{fmt_size(r['lib_bytes']) if (r['lib_bytes'] or 0) > 0 else '-'} | "
            f"{fmt_kb(median([x.get('rss_idle') for x in same]))} | "
            f"{fmt_kb(r['rss'])} |"
        )
    lines.append("")
    lines.append(
        "<sub>Lower is better for all three. µHTTP is a freestanding static "
        "ELF; Mongoose and libmicrohttpd link a C runtime, and the latter a "
        "shared library.</sub>"
    )
    lines.append("")
    lines.append("#### Feature comparison (not a ranking)")
    lines.append("")
    lines.append("| Feature | µHTTP | Mongoose 7.24 | libmicrohttpd 1.0.1 |")
    lines.append("|:--------|:------|:--------------|:--------------------|")
    for feature, a, b, c in FEATURES:
        lines.append(f"| {feature} | {a} | {b} | {c} |")
    lines.append("")
    lines.append(
        "<sub>Only the core HTTP/1.1 subset is exercised by this benchmark; "
        "the feature column is a summary of each project's documented surface, "
        "not a test result. \"Optional\" means the library can be built with it; "
        "this comparison builds the plain HTTP servers.</sub>"
    )
    lines.append(COMPARISON_END)
    return "\n".join(lines)


VERSIONCMP_PREFIX = "uhttp-vcmp-"
VERSIONCMP_CASES = ["keepalive-c1-p1", "keepalive-c32-p1",
                    "keepalive-c32-p16", "close-c32-p1"]


def versioncmp_batch(rows, batch=None):
    candidates = {}
    for r in rows:
        if r["target"] != "uhttp" or not r["batch"]:
            continue
        if not r["label"].startswith(VERSIONCMP_PREFIX):
            continue
        candidates.setdefault(r["batch"], []).append(r)
    if batch and batch in candidates:
        return batch, candidates[batch]
    if not candidates:
        return "", []
    name = max(candidates, key=lambda b: max(r["timestamp"] for r in candidates[b]))
    return name, candidates[name]


def aggregate_versioncmp(rows):
    groups = {}
    for r in rows:
        groups.setdefault((r["version"], case_suffix(r)), []).append(r)
    agg = {}
    for key, grp in groups.items():
        latest = max(grp, key=lambda r: r["timestamp"])
        agg[key] = {
            "version": latest["version"],
            "case": case_suffix(latest),
            "rps": median([r["rps"] for r in grp]),
            "p50": median([r["p50"] for r in grp]),
            "p90": median([r["p90"] for r in grp]),
            "p95": median([r["p95"] for r in grp]),
            "p99": median([r["p99"] for r in grp]),
            "p999": median([r["p999"] for r in grp]),
            "cpu": median([r["cpu"] for r in grp]),
            "rss": median([r["rss_peak"] for r in grp]),
            "binary_bytes": median([r["binary_bytes"] for r in grp]),
            "errors": median([r["errors"] for r in grp]),
            "runs": len(grp),
            "host_cpus": latest["host_cpus"],
            "host_model": latest["host_model"],
            "payload": latest["payload_bytes"],
        }
    return agg


def versioncmp_versions(agg):
    return sorted({v["version"] for v in agg.values()},
                  key=lambda v: semver_key(v) or (0, 0, 0))


def versioncmp_legend(vers):
    palette = [
        "#4b5261", "#7a8290", "#8f7a68", "#c78b5c",
        "#ff9a5c", "#ff7a3d", "#ff5a1f",
    ]
    n = len(vers)
    out = []
    for i, v in enumerate(vers):
        color = C_ACCENT if i == n - 1 else palette[i % len(palette)]
        out.append((f"v{v}", color))
    return out


def build_versioncmp_groups(agg, vers, metric):
    groups = []
    for case in VERSIONCMP_CASES:
        vals = []
        for v in vers:
            d = agg.get((v, case))
            vals.append(d[metric] if d else 0.0)
        groups.append((CASE_LABEL.get(case, case), vals))
    return groups


def versioncmp_meta(agg):
    if not agg:
        return ""
    sample = next(iter(agg.values()))
    bits = []
    if sample["host_cpus"]:
        bits.append(f"{sample['host_cpus']} vCPU")
    if sample["host_model"]:
        bits.append(sample["host_model"])
    if sample["payload"]:
        bits.append(f"{int(sample['payload'])} B static file")
    return " · ".join(bits)


def render_version_summary(rows, batch):
    name, batch_rows = versioncmp_batch(rows, batch)
    agg = aggregate_versioncmp(batch_rows) if batch_rows else {}
    lines = [VERSIONCMP_START, "### Version over version", ""]
    if not agg:
        lines.append(
            "No version comparison recorded yet. Run `./benchmark/versions.sh`."
        )
        lines.append(VERSIONCMP_END)
        return "\n".join(lines)
    vers = versioncmp_versions(agg)
    lines.append(
        f'<p align="center"><img src="{readme_chart('versions-compare.svg')}" '
        'alt="µHTTP throughput and p99 by release" width="960"></p>'
    )
    lines.append("")
    lines.append(
        f"Batch `{esc(name)}` · same C load generator for every release · "
        "one worker, server pinned to CPU 0 and client to CPU 1 · medians of "
        "the repeats."
    )
    lines.append("")
    lines.append("| Version | keep-alive 1 conn | keep-alive 32 conns | pipeline 16 | close 32 conns |")
    lines.append("|:--------|------------------:|--------------------:|------------:|---------------:|")
    for v in reversed(vers):
        cells = []
        for case in VERSIONCMP_CASES:
            d = agg.get((v, case))
            cells.append(f"{fmt_rps(d['rps'])} req/s" if d else "-")
        lines.append(f"| v{v} | " + " | ".join(cells) + " |")
    lines.append("")
    lines.append("| p99 | keep-alive 1 conn | keep-alive 32 conns | pipeline 16 | close 32 conns |")
    lines.append("|:----|------------------:|--------------------:|------------:|---------------:|")
    for v in reversed(vers):
        cells = []
        for case in VERSIONCMP_CASES:
            d = agg.get((v, case))
            cells.append(f"{fmt_ms(d['p99'])} ms" if d else "-")
        lines.append(f"| v{v} | " + " | ".join(cells) + " |")
    lines.append("")
    lines.append(
        "<sub>This table is a controlled A/B: each release is rebuilt from its "
        "own commit and re-measured in the same batch, on the same host, with "
        "the same client, so the numbers reflect code differences rather than "
        "changes in measurement conditions. It does not cap or normalize any "
        "version. A `-` means the run stalled below the 1000 req/s floor and "
        "was not recorded. The latest three versions are shown here; older "
        "batches stay in the CSV. The minor-version table above uses the "
        "already-recorded standard runs. Full p50/p90/p95/p99/p99.9, "
        "CPU, RSS and per-case detail: "
        "[`benchmark/README.md`](benchmark/README.md).</sub>"
    )
    lines.append(VERSIONCMP_END)
    return "\n".join(lines)


def render_version_comparison(rows, batch):
    name, batch_rows = versioncmp_batch(rows, batch)
    agg = aggregate_versioncmp(batch_rows) if batch_rows else {}
    lines = [VERSIONCMP_FULL_START, "### Version over version", ""]
    if not agg:
        lines.append(
            "No version comparison recorded yet. Run `./benchmark/versions.sh`."
        )
        lines.append(VERSIONCMP_FULL_END)
        return "\n".join(lines)
    vers = versioncmp_versions(agg)
    lines.append(
        f'<p align="center"><img src="{bench_chart('versions-compare.svg')}" '
        'alt="µHTTP throughput and p99 by release" width="960"></p>'
    )
    lines.append("")
    meta = versioncmp_meta(agg)
    if meta:
        lines.append(f"Batch `{esc(name)}` · {esc(meta)} · medians of the repeats.")
        lines.append("")
    lines.append(
        "| Version | Case | req/s | p50 | p90 | p95 | p99 | p99.9 | CPU s | "
        "RSS peak | Bin | Errors |"
    )
    lines.append(
        "|:--------|:-----|------:|----:|----:|----:|----:|------:|------:|"
        "--------:|----:|-------:|"
    )
    for v in reversed(vers):
        for case in VERSIONCMP_CASES:
            d = agg.get((v, case))
            if not d:
                continue
            lines.append(
                f"| v{v} | {CASE_LABEL.get(case, case).replace(chr(10), ' ')} | "
                f"{fmt_rps(d['rps'])} | {fmt_ms(d['p50'])} | {fmt_ms(d['p90'])} | "
                f"{fmt_ms(d['p95'])} | {fmt_ms(d['p99'])} | {fmt_ms(d['p999'])} | "
                f"{fmt_cpu(d['cpu'])} | {fmt_kb(d['rss'])} | "
                f"{fmt_size(d['binary_bytes'])} | {fmt_int(d['errors'])} |"
            )
    lines.append("")
    lines.append(
        "<sub>Every release is rebuilt from its own commit and driven by the "
        "same C load generator on the same host, one worker, server pinned to "
        "CPU 0 and client to CPU 1. The standard p1 numbers used for "
        "the minor-version table are recorded separately by run.sh.</sub>"
    )
    lines.append(VERSIONCMP_FULL_END)
    return "\n".join(lines)


def render_compare_summary(rows, batch):
    name, batch_rows = comparison_batch(rows, batch)
    agg = aggregate_comparison(batch_rows) if batch_rows else []
    lines = [COMPARE_START, "### Comparison with Mongoose and libmicrohttpd", ""]
    if not agg:
        lines.append(
            "No comparison batch recorded yet. Run `./benchmark/compare.sh`."
        )
        lines.append(COMPARE_END)
        return "\n".join(lines)

    lines.append(
        f'<p align="center"><img src="{readme_chart('compare.svg')}" '
        'alt="µHTTP vs Mongoose vs libmicrohttpd throughput" width="960"></p>'
    )
    lines.append("")
    cases = [
        ("keep-alive, 1 connection", "keepalive-c1-p1"),
        ("keep-alive, 32 connections", "keepalive-c32-p1"),
        ("keep-alive, 32 connections, pipeline 16", "keepalive-c32-p16"),
        ("close, 32 connections", "close-c32-p1"),
    ]
    by_case = {}
    for label, suffix in cases:
        by_case[label] = {
            t: find_case(agg, t, suffix) for t in ("uhttp", "mongoose", "libmicrohttpd")
        }

    lines.append(
        "| Case | µHTTP | Mongoose | libmicrohttpd |"
    )
    lines.append("|:-----|------:|---------:|--------------:|")
    for label, _ in cases:
        cells = []
        for t in ("uhttp", "mongoose", "libmicrohttpd"):
            r = by_case[label][t]
            cells.append(f"{fmt_rps(r['rps'])} req/s" if r else "-")
        lines.append(f"| {label} | " + " | ".join(cells) + " |")

    lines.append("")
    lines.append(
        f'<p align="center"><img src="{readme_chart('latency.svg')}" '
        'alt="µHTTP vs Mongoose vs libmicrohttpd p99 latency" width="960"></p>'
    )

    lines.append("")
    lines.append(
        "| p99 | µHTTP | Mongoose | libmicrohttpd |"
    )
    lines.append("|:----|------:|---------:|--------------:|")
    for label, _ in cases:
        cells = []
        for t in ("uhttp", "mongoose", "libmicrohttpd"):
            r = by_case[label][t]
            cells.append(f"{fmt_ms(r['p99'])} ms" if r else "-")
        lines.append(f"| {label} | " + " | ".join(cells) + " |")

    lines.append("")
    lines.append(
        f'<p align="center"><img src="{readme_chart('footprint.svg')}" '
        'alt="µHTTP vs Mongoose vs libmicrohttpd footprint" width="960"></p>'
    )

    lines.append("")
    lines.append(
        "| Footprint | µHTTP | Mongoose | libmicrohttpd |"
    )
    lines.append("|:----------|------:|---------:|--------------:|")
    for label, key in (
        ("Binary", "binary_bytes"),
        ("Shared library", "lib_bytes"),
        ("Peak RSS", "rss"),
    ):
        cells = []
        for t in ("uhttp", "mongoose", "libmicrohttpd"):
            r = find_case(agg, t, "keepalive-c32-p1")
            if not r:
                cells.append("-")
            elif key == "rss":
                cells.append(fmt_kb(r["rss"]))
            elif not r[key]:
                cells.append("-")
            else:
                cells.append(fmt_size(r[key]))
        lines.append(f"| {label} | " + " | ".join(cells) + " |")

    meta = comparison_meta(agg)
    if meta:
        lines.append("")
        lines.append(f"<sub>{esc(meta)}; single event loop/worker for all engines, "
                     "server pinned to CPU 0 and the load generator to CPU 1 "
                     "(the 4-worker µHTTP row is unpinned). Medians of the "
                     "recorded repeats. req/s: higher is better; latency, size "
                     "and RSS: lower is better. Full p50/p90/p95/p99/p99.9, CPU "                     "and per-case details: "
                     "[`benchmark/README.md`](benchmark/README.md).</sub>")

    u1 = find_case(agg, "uhttp", "keepalive-c1-p1")
    m1 = find_case(agg, "mongoose", "keepalive-c1-p1")
    h1 = find_case(agg, "libmicrohttpd", "keepalive-c1-p1")
    u32 = find_case(agg, "uhttp", "keepalive-c32-p1")
    m32 = find_case(agg, "mongoose", "keepalive-c32-p1")
    h32 = find_case(agg, "libmicrohttpd", "keepalive-c32-p1")
    up = find_case(agg, "uhttp", "keepalive-c32-p16")
    mp = find_case(agg, "mongoose", "keepalive-c32-p16")
    hp = find_case(agg, "libmicrohttpd", "keepalive-c32-p16")
    if (
        u1 is not None
        and m1 is not None
        and h1 is not None
        and u32 is not None
        and m32 is not None
        and h32 is not None
        and up is not None
        and mp is not None
        and hp is not None
    ):
        def rel(a, b):
            return (a["rps"] / b["rps"] - 1.0) * 100.0 if b["rps"] else None

        lines.append("")
        lines.append(
            f"At one connection µHTTP is {fmt_pct(rel(u1, m1))} versus Mongoose "
            f"and {fmt_pct(rel(u1, h1))} versus libmicrohttpd. At 32 connections "
            f"it is {fmt_pct(rel(u32, m32))} and {fmt_pct(rel(u32, h32))}. With "
            f"16-deep pipelining it is {fmt_pct(rel(up, mp))} and "
            f"{fmt_pct(rel(up, hp))}. Negative means µHTTP is slower in that "
            "case. These are local loopback numbers on the machine above, not a "
            "universal ranking."
        )
        if u32["rss"] and m32["rss"] and h32["rss"]:
            lines.append("")
            lines.append(
                f"Peak RSS at 32 connections: µHTTP {fmt_kb(u32['rss'])}, "
                f"Mongoose {fmt_kb(m32['rss'])}, libmicrohttpd "
                f"{fmt_kb(h32['rss'])}. µHTTP is a freestanding static ELF; "
                "Mongoose and libmicrohttpd link a C runtime and the latter a "
                "shared library."
            )
    lines.append(COMPARE_END)
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# Local SVG (not committed)
# ---------------------------------------------------------------------------
def bar_panel(title, unit, values, color_cur, color_old, current_idx,
              x0, y0, plot_w, row_h, bar_h, vmax):
    parts = [f'<text x="{x0}" y="{y0}" class="panel">{esc(title)}</text>']
    top = y0 + 20
    steps = 4
    bottom = top + len(values) * row_h - (row_h - bar_h)
    for s in range(steps + 1):
        frac = s / steps
        gx = x0 + frac * plot_w
        parts.append(
            f'<line x1="{gx:.1f}" y1="{top}" x2="{gx:.1f}" y2="{bottom}" '
            f'stroke="{C_GRID}" stroke-width="1"/>'
        )
        val = vmax * frac
        label = fmt_rps(val) if unit == "req/s" else f"{val:.1f}"
        parts.append(
            f'<text x="{gx:.1f}" y="{bottom + 18}" class="tick" '
            f'text-anchor="middle">{esc(label)}</text>'
        )
    for i, (v, label, commit) in enumerate(values):
        y = top + i * row_h
        frac = (v / vmax) if vmax > 0 else 0.0
        w = max(2.0, frac * plot_w)
        fill = color_cur if i == current_idx else color_old
        if i == current_idx:
            parts.append(
                f'<rect x="{x0 - 3}" y="{y - 3}" width="{w + 6:.1f}" '
                f'height="{bar_h + 6}" rx="7" fill="{C_ACCENT}" opacity="0.16"/>'
            )
        parts.append(
            f'<text x="{x0 - 14}" y="{y + bar_h - 4}" class="ver" '
            f'text-anchor="end">{esc(label)}</text>'
        )
        if commit:
            parts.append(
                f'<text x="{x0 - 14}" y="{y + bar_h + 9}" class="commit" '
                f'text-anchor="end">{esc(short_commit(commit))}</text>'
            )
        parts.append(
            f'<rect x="{x0}" y="{y}" width="{w:.1f}" height="{bar_h}" '
            f'rx="4" ry="4" fill="{fill}"/>'
        )
        vlabel = f"{fmt_rps(v)} req/s" if unit == "req/s" else f"{v:.1f} ms"
        parts.append(
            f'<text x="{x0 + w + 9:.1f}" y="{y + bar_h - 5}" '
            f'class="val">{esc(vlabel)}</text>'
        )
    return parts


def chart_head(parts, W, H, aria, wordmark="µHTTP", note=""):
    css = (
        "\n  text { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, "
        '"DejaVu Sans Mono", monospace; }\n'
        f"  .mark {{ font-size: 17px; font-weight: 700; fill: {C_ACCENT}; "
        "letter-spacing: 1px; }\n"
        f"  .note {{ font-size: 11px; fill: {C_FAINT}; }}\n"
        f"  .panel {{ font-size: 11px; letter-spacing: 1.6px; fill: {C_MUTED}; "
        "text-transform: uppercase; }\n"
        f"  .ver {{ font-size: 13px; font-weight: 600; fill: {C_TEXT}; }}\n"
        f"  .commit {{ font-size: 10px; fill: {C_FAINT}; }}\n"
        f"  .val {{ font-size: 12px; font-weight: 600; fill: {C_MUTED}; }}\n"
        f"  .tick {{ font-size: 10px; fill: {C_FAINT}; }}\n"
        f"  .case {{ font-size: 11px; fill: {C_MUTED}; }}\n"
        f"  .lg {{ font-size: 12px; fill: {C_MUTED}; }}\n"
    )
    head = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" '
        f'viewBox="0 0 {W} {H}" role="img" aria-label="{esc(aria)}">',
        f"<style>{css}</style>",
        f'<rect width="{W}" height="{H}" fill="{C_BG}"/>',
        f'<text x="40" y="42" class="mark">{esc(wordmark)}</text>',
    ]
    if note:
        head.append(
            f'<text x="{W - 32}" y="42" class="note" text-anchor="end">'
            f"{esc(note)}</text>"
        )
    parts.extend(head)


def render_version_chart(entries, aria, highlight=None, note=""):
    if not entries:
        return (
            '<svg xmlns="http://www.w3.org/2000/svg" width="960" height="200" '
            'viewBox="0 0 960 200">'
            f'<rect width="960" height="200" fill="{C_BG}"/>'
            f'<text x="480" y="104" text-anchor="middle" fill="{C_FAINT}" '
            'font-family="ui-monospace,monospace" font-size="14">'
            "no benchmark data</text></svg>"
        )
    shown = list(reversed(entries))
    if highlight is not None and 0 <= highlight < len(entries):
        hi = len(entries) - 1 - highlight
    else:
        hi = 0
    labels = [(e["disp"], e["commit"]) for e in shown]
    tp = [e["rps"] for e in shown]
    lat = [e["p99"] for e in shown]
    tp_max = max(tp) or 1.0
    lat_max = max(lat) or 1.0
    W = 980
    left, right = 168, 120
    plot_w = W - left - right
    row_h, bar_h, top, gap = 40, 22, 96, 58
    panel_h = 34 + len(shown) * row_h
    H = top + panel_h * 2 + gap + 16
    parts = []
    chart_head(parts, W, H, aria, note=note)
    tp_vals = list(zip(tp, [l[0] for l in labels], [l[1] for l in labels]))
    parts.extend(bar_panel("throughput (higher is better)", "req/s", tp_vals, C_ACCENT, C_DIM,
                           hi, left, top, plot_w, row_h, bar_h, tp_max))
    lat_y = top + panel_h + gap
    lat_vals = list(zip(lat, [l[0] for l in labels], [l[1] for l in labels]))
    parts.extend(bar_panel("p99 latency (lower is better)", "ms", lat_vals, C_ACCENT2, C_DIM,
                           hi, left, lat_y, plot_w, row_h, bar_h, lat_max))
    parts.append("</svg>")
    return "".join(parts)


def nice_max(value):
    if value <= 0:
        return 1.0
    exp = math.floor(math.log10(value))
    base = 10.0 ** exp
    for m in (1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0, 8.0, 10.0):
        if value <= m * base:
            return m * base
    return 10.0 * base


def grouped_panel(parts, x0, y0, plot_w, plot_h, title, unit, groups, legend,
                  value_fmt):
    parts.append(
        f'<text x="{x0}" y="{y0 - 16}" class="panel">{esc(title)}</text>'
    )
    baseline = y0 + plot_h
    values = [v for _label, vals in groups for v in vals]
    vmax = nice_max(max(values) if values else 1.0)
    steps = 4
    for s in range(steps + 1):
        gy = baseline - (s / steps) * plot_h
        parts.append(
            f'<line x1="{x0}" y1="{gy:.1f}" x2="{x0 + plot_w}" y2="{gy:.1f}" '
            f'stroke="{C_GRID}" stroke-width="1"/>'
        )
        parts.append(
            f'<text x="{x0 - 12}" y="{gy + 4:.1f}" class="tick" '
            f'text-anchor="end">{esc(value_fmt(vmax * s / steps))}</text>'
        )
    n = max(1, len(legend))
    group_w = plot_w / max(1, len(groups))
    bar_gap = group_w * 0.10
    bar_w = (group_w * 0.76 - bar_gap * (n - 1)) / n
    for gi, (case, vals) in enumerate(groups):
        cx = x0 + (gi + 0.5) * group_w
        total = n * bar_w + (n - 1) * bar_gap
        sx = cx - total / 2.0
        for j, val in enumerate(vals):
            bx = sx + j * (bar_w + bar_gap)
            h = max(1.0, (val / vmax) * plot_h)
            by = baseline - h
            color = legend[j][1]
            if j == 0:
                parts.append(
                    f'<rect x="{bx - 3:.1f}" y="{by - 3:.1f}" '
                    f'width="{bar_w + 6:.1f}" height="{h + 3:.1f}" rx="6" '
                    f'fill="{C_ACCENT}" opacity="0.14"/>'
                )
            parts.append(
                f'<rect x="{bx:.1f}" y="{by:.1f}" width="{bar_w:.1f}" '
                f'height="{h:.1f}" rx="4" ry="4" fill="{color}"/>'
            )
            parts.append(
                f'<text x="{bx + bar_w / 2:.1f}" y="{by - 6:.1f}" class="val" '
                f'text-anchor="middle">{esc(value_fmt(val))}</text>'
            )
        for k, line in enumerate(case.split("\\n")):
            parts.append(
                f'<text x="{cx:.1f}" y="{baseline + 20 + k * 15}" class="case" '
                f'text-anchor="middle">{esc(line)}</text>'
            )


def render_compare_chart(panels, legend, aria, note=""):
    W = 1100
    left, right = 100, 34
    plot_w = W - left - right
    plot_h = 250
    legend_y = 78
    has_data = any(v for _t, _u, groups in panels for _l, vals in groups for v in vals)
    if not has_data:
        return (
            '<svg xmlns="http://www.w3.org/2000/svg" width="960" height="200" '
            'viewBox="0 0 960 200">'
            f'<rect width="960" height="200" fill="{C_BG}"/>'
            f'<text x="480" y="104" text-anchor="middle" fill="{C_FAINT}" '
            'font-family="ui-monospace,monospace" font-size="14">'
            "no comparison batch</text></svg>"
        )
    panels_top = legend_y + 44
    H = panels_top + len(panels) * (plot_h + 78) + 8
    parts = []
    chart_head(parts, W, H, aria, note=note)
    lx = left
    for name, color in legend:
        parts.append(
            f'<rect x="{lx}" y="{legend_y - 11}" width="11" height="11" rx="3" '
            f'fill="{color}"/>'
        )
        parts.append(
            f'<text x="{lx + 17}" y="{legend_y}" class="lg">{esc(name)}</text>'
        )
        lx += 24 + len(name) * 7.4
    y = panels_top
    for panel_title, unit, groups in panels:
        fmt = (lambda v: fmt_rps(v)) if unit == "req/s" else (
            lambda v: f"{v:.1f}")
        grouped_panel(parts, left, y, plot_w, plot_h, panel_title, unit,
                      groups, legend, fmt)
        y += plot_h + 78
    parts.append("</svg>")
    return "".join(parts)


def build_case_groups(agg, metric):
    groups = []
    for case in CASES:
        vals = []
        for engine in ENGINE_ORDER:
            row = find_case(agg, engine, case)
            vals.append(row[metric] if row and row.get(metric) else 0.0)
        groups.append((CASE_LABEL.get(case, case), vals))
    return groups


def comparison_legend():
    return [(ENGINE_NAME[e], ENGINE_COLOR[e]) for e in ENGINE_ORDER]


HEY_CASES = [("keepalive", 1), ("keepalive", 32), ("close", 32)]


def hey_batch(rows, batch=None):
    batches = {}
    for r in rows:
        if r["tool"] != "hey" or not r["batch"]:
            continue
        batches.setdefault(r["batch"], []).append(r)
    if batch and batch in batches:
        return batch, batches[batch]
    if not batches:
        return "", []
    name = max(batches, key=lambda b: max(r["timestamp"] for r in batches[b]))
    return name, batches[name]


def aggregate_hey(heyrows):
    groups = {}
    for r in heyrows:
        groups.setdefault((r["target"], r["mode"], r["connections"]), []).append(r)
    out = {}
    for key, grp in groups.items():
        out[key] = {
            "rps": median([r["rps"] for r in grp]),
            "p50": median([r["p50"] for r in grp]),
            "p95": median([r["p95"] for r in grp]),
            "p99": median([r["p99"] for r in grp]),
            "runs": len(grp),
        }
    return out


def hey_case_label(mode, conns):
    return CASE_LABEL.get(f"{mode}-c{conns}-p1", f"{mode} c{conns}").replace("\n", " ")


def build_hey_groups(agg, metric):
    groups = []
    for mode, conns in HEY_CASES:
        vals = []
        for e in ENGINE_ORDER:
            d = agg.get((e, mode, conns))
            vals.append(d[metric] if d and d.get(metric) else 0.0)
        groups.append((CASE_LABEL.get(f"{mode}-c{conns}-p1", f"{mode} c{conns}"), vals))
    return groups


def render_hey_section(rows, batch):
    name, heyrows = hey_batch(rows, batch)
    agg = aggregate_hey(heyrows) if heyrows else {}
    lines = [HEY_START, "### Standard-client cross-check (`hey`)", ""]
    if not agg:
        lines.append("No `hey` cross-check recorded yet. Run `./benchmark/hey.sh`.")
        lines.append(HEY_END)
        return "\n".join(lines)
    lines.append(
        f'<p align="center"><img src="{bench_chart('hey.svg')}" '
        'alt="µHTTP vs Mongoose vs libmicrohttpd measured with hey" '
        'width="960"></p>'
    )
    lines.append("")
    lines.append(
        f"Batch `{esc(name)}` · external tool, no pipelining · medians of the "
        "repeats."
    )
    lines.append("")
    lines.append("| Case | µHTTP | Mongoose | libmicrohttpd |")
    lines.append("|:-----|------:|---------:|--------------:|")
    for mode, conns in HEY_CASES:
        cells = []
        for e in ENGINE_ORDER:
            d = agg.get((e, mode, conns))
            cells.append(f"{fmt_rps(d['rps'])} req/s" if d else "-")
        lines.append(f"| {hey_case_label(mode, conns)} | " + " | ".join(cells) + " |")
    lines.append("")
    lines.append("| p99 | µHTTP | Mongoose | libmicrohttpd |")
    lines.append("|:----|------:|---------:|--------------:|")
    for mode, conns in HEY_CASES:
        cells = []
        for e in ENGINE_ORDER:
            d = agg.get((e, mode, conns))
            cells.append(f"{fmt_ms(d['p99'])} ms" if d else "-")
        lines.append(f"| {hey_case_label(mode, conns)} | " + " | ".join(cells) + " |")
    lines.append("")
    lines.append(
        "<sub>External sanity check with `hey`; it does not pipeline, so only "
        "these cases are comparable. req/s: higher is better; latency: lower is "
        "better. Host-specific, like the rest of this file.</sub>"
    )
    lines.append(HEY_END)
    return "\n".join(lines)


def render_footprint_chart(agg, aria, note=""):
    data = {}
    for e in ENGINE_ORDER:
        grp = [r for r in agg if r["target"] == e]
        if not grp:
            continue
        data[e] = {
            "disk": median(
                [(r["binary_bytes"] or 0.0) + (r["lib_bytes"] or 0.0) for r in grp]
            )
            or 0.0,
            "rss": median([r["rss"] for r in grp]) or 0.0,
        }
    if not data:
        return (
            '<svg xmlns="http://www.w3.org/2000/svg" width="960" height="200" '
            'viewBox="0 0 960 200">'
            f'<rect width="960" height="200" fill="{C_BG}"/>'
            f'<text x="480" y="104" text-anchor="middle" fill="{C_FAINT}" '
            'font-family="ui-monospace,monospace" font-size="14">'
            "no footprint data</text></svg>"
        )
    engines = [e for e in ENGINE_ORDER if e in data]
    sections = [
        ("on disk, binary + lib (lower is better)", "disk", fmt_size),
        ("peak rss (lower is better)", "rss", fmt_kb),
    ]
    W = 1100
    left, right = 210, 150
    plot_w = W - left - right
    row_h, bar_h, gap = 36, 22, 58
    top = 96
    H = top + len(sections) * (24 + len(engines) * row_h) + (
        len(sections) - 1
    ) * gap + 20
    parts = []
    chart_head(parts, W, H, aria, note=note)
    y = top
    for stitle, key, fmt in sections:
        parts.append(f'<text x="{left}" y="{y}" class="panel">{esc(stitle)}</text>')
        y += 22
        vmax = nice_max(max(data[e][key] for e in engines) or 1.0)
        bottom = y + len(engines) * row_h - (row_h - bar_h)
        for s in range(5):
            gx = left + (s / 4) * plot_w
            parts.append(
                f'<line x1="{gx:.1f}" y1="{y}" x2="{gx:.1f}" y2="{bottom}" '
                f'stroke="{C_GRID}" stroke-width="1"/>'
            )
            parts.append(
                f'<text x="{gx:.1f}" y="{bottom + 18}" class="tick" '
                f'text-anchor="middle">{esc(fmt(vmax * s / 4))}</text>'
            )
        for i, e in enumerate(engines):
            v = data[e][key]
            by = y + i * row_h
            w = max(2.0, (v / vmax) * plot_w)
            if e == "uhttp":
                parts.append(
                    f'<rect x="{left - 3}" y="{by - 3}" width="{w + 6:.1f}" '
                    f'height="{bar_h + 6}" rx="7" fill="{C_ACCENT}" opacity="0.16"/>'
                )
            parts.append(
                f'<text x="{left - 14}" y="{by + bar_h - 5}" class="ver" '
                f'text-anchor="end">{esc(ENGINE_NAME[e])}</text>'
            )
            parts.append(
                f'<rect x="{left}" y="{by}" width="{w:.1f}" height="{bar_h}" '
                f'rx="4" ry="4" fill="{ENGINE_COLOR[e]}"/>'
            )
            parts.append(
                f'<text x="{left + w + 9:.1f}" y="{by + bar_h - 5}" '
                f'class="val">{esc(fmt(v))}</text>'
            )
        y += len(engines) * row_h + gap
    parts.append("</svg>")
    return "".join(parts)



# ---------------------------------------------------------------------------
# README block replacement
# ---------------------------------------------------------------------------
def update_block(path, block, start, end):
    try:
        with open(path) as fh:
            text = fh.read()
    except FileNotFoundError:
        print(f"report: {path} not found", file=sys.stderr)
        return False
    pattern = re.compile(re.escape(start) + r".*?" + re.escape(end), re.DOTALL)
    if pattern.search(text):
        text = pattern.sub(lambda _m: block, text, count=1)
    else:
        text = text.rstrip() + "\n\n" + block + "\n"
    with open(path, "w") as fh:
        fh.write(text)
    return True


def update_version_mark(readme_path, current):
    if not current:
        return
    try:
        with open(readme_path) as fh:
            text = fh.read()
    except FileNotFoundError:
        return
    pattern = re.compile(
        re.escape(VERSION_START) + r".*?" + re.escape(VERSION_END), re.DOTALL
    )
    repl = VERSION_START + f"v{esc(norm_ver(current))}" + VERSION_END
    if pattern.search(text):
        with open(readme_path, "w") as fh:
            fh.write(pattern.sub(lambda _m: repl, text, count=1))


def version_entries(series, current_version):
    cur = norm_ver(current_version)
    entries = []
    hi = 0
    for i, v in enumerate(series):
        entries.append(
            {
                "disp": f"v{v['label']}",
                "version": v["version"],
                "commit": "",
                "rps": v["rps"],
                "p99": v["p99"],
            }
        )
        if cur and cur.startswith(v["label"] + "."):
            hi = i
    if not cur and entries:
        hi = len(entries) - 1
    return entries, hi


def commit_entries(commits):
    return [
        {
            "disp": f"v{c['version']}",
            "version": c["version"],
            "commit": "",
            "rps": c["rps"],
            "p99": c["p99"],
        }
        for c in commits
    ]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--csv", default=CSV_PATH)
    ap.add_argument("--charts-dir", default=CHART_DIR)
    ap.add_argument("--readme", default=README_PATH)
    ap.add_argument("--target", default="uhttp")
    ap.add_argument("--tool", default=DEFAULT_TOOL)
    ap.add_argument("--batch", default=None,
                    help="comparison batch id (default: latest multi-engine batch)")
    ap.add_argument("--limit", type=int, default=10)
    ap.add_argument("--history-limit", type=int, default=200)
    ap.add_argument("--version", default=None)
    args = ap.parse_args()

    current = args.version if args.version is not None else read_current_version()
    global CHART_SUBDIR
    CHART_SUBDIR = norm_ver(current)
    rows = load_rows(args.csv)
    series = aggregate_series(rows, args.target, args.tool)
    commits = aggregate_commits(rows, args.target, args.tool)

    version_table = render_version_table(series, current, args.limit)
    history = render_history(rows, args.target, args.tool, args.history_limit,
                             current)
    comparison = render_comparison(rows, args.batch)
    summary = render_compare_summary(rows, args.batch)
    hey_section = render_hey_section(rows, args.batch)
    version_summary = render_version_summary(rows, args.batch)
    version_full = render_version_comparison(rows, args.batch)

    batch_name, batch_rows = comparison_batch(rows, args.batch)
    agg = aggregate_comparison(batch_rows) if batch_rows else []
    legend = comparison_legend()
    vcmp_name, vcmp_rows = versioncmp_batch(rows, args.batch)
    vcmp_agg = aggregate_versioncmp(vcmp_rows) if vcmp_rows else {}
    vcmp_vers = versioncmp_versions(vcmp_agg)
    vcmp_legend = versioncmp_legend(vcmp_vers)
    v_entries, v_hi = version_entries(series, current)
    c_entries = commit_entries(commits)
    c_hi = len(c_entries) - 1 if c_entries else None

    charts = {
        VERSIONS_CHART: render_version_chart(
            v_entries,
            "µHTTP throughput and p99 latency by minor version",
            v_hi,
        ),
        VERSIONS_ALL_CHART: render_version_chart(
            c_entries,
            "µHTTP throughput and p99 latency by version",
            c_hi,
        ),
        COMPARE_CHART: render_compare_chart(
            [("throughput (higher is better)", "req/s", build_case_groups(agg, "rps"))],
            legend,
            "µHTTP vs Mongoose vs libmicrohttpd throughput",
        ),
        COMPARE_ALL_CHART: render_compare_chart(
            [
                ("throughput (higher is better)", "req/s", build_case_groups(agg, "rps")),
                ("p99 latency (lower is better)", "ms", build_case_groups(agg, "p99")),
            ],
            legend,
            "µHTTP vs Mongoose vs libmicrohttpd throughput and p99",
        ),
        LATENCY_CHART: render_compare_chart(
            [("p99 latency (lower is better)", "ms", build_case_groups(agg, "p99"))],
            legend,
            "µHTTP vs Mongoose vs libmicrohttpd p99 latency",
        ),
        FOOTPRINT_CHART: render_footprint_chart(
            agg, "µHTTP vs Mongoose vs libmicrohttpd footprint"
        ),
    }
    hey_name, heyrows = hey_batch(rows, args.batch)
    hey_agg = aggregate_hey(heyrows) if heyrows else {}
    charts[HEY_CHART] = render_compare_chart(
        [
            ("throughput (higher is better)", "req/s", build_hey_groups(hey_agg, "rps")),
            ("p99 latency (lower is better)", "ms", build_hey_groups(hey_agg, "p99")),
        ],
        legend,
        "µHTTP vs Mongoose vs libmicrohttpd - hey cross-check",
    )
    charts[VERSIONCMP_CHART] = render_compare_chart(
        [
            ("throughput (higher is better)", "req/s",
             build_versioncmp_groups(vcmp_agg, vcmp_vers, "rps")),
            ("p99 latency (lower is better)", "ms",
             build_versioncmp_groups(vcmp_agg, vcmp_vers, "p99")),
        ],
        vcmp_legend,
        "µHTTP throughput and p99 by release",
    )
    out_dir = os.path.join(args.charts_dir, CHART_SUBDIR) if CHART_SUBDIR else args.charts_dir
    os.makedirs(out_dir, exist_ok=True)
    for name, content in charts.items():
        with open(os.path.join(out_dir, name), "w") as fh:
            fh.write(content)

    if update_block(args.readme, version_table, START, END):
        update_version_mark(args.readme, current)
        update_block(args.readme, version_summary, VERSIONCMP_START, VERSIONCMP_END)
        update_block(args.readme, summary, COMPARE_START, COMPARE_END)
        update_block(BENCH_README_PATH, history, HISTORY_START, HISTORY_END)
        update_block(BENCH_README_PATH, version_full, VERSIONCMP_FULL_START, VERSIONCMP_FULL_END)
        update_block(BENCH_README_PATH, comparison, COMPARISON_START, COMPARISON_END)
        update_block(BENCH_README_PATH, hey_section, HEY_START, HEY_END)
        print(
            f"report: wrote {len(charts)} charts to "
            f"{os.path.relpath(args.charts_dir, ROOT)}; updated "
            f"{os.path.relpath(args.readme, ROOT)} and "
            f"{os.path.relpath(BENCH_README_PATH, ROOT)} "
            f"({len(series)} minor version(s), comparison batch "
            f"{batch_name or 'none'})"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
