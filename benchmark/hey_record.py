#!/usr/bin/env python3
"""Parse one `hey` output file and append a row to results.csv (tool=hey)."""

import csv
import datetime as dt
import os
import re
import sys


def fnum(pattern, text, group=1):
    m = re.search(pattern, text)
    return float(m.group(group)) if m else None


def main():
    (csv_path, heyout, batch, target, version, commit, label, mode, conns,
     binary, lib_bytes, payload_bytes, host_cpus, host_model, duration) = sys.argv[1:17]
    text = open(heyout, errors="replace").read()

    rps = fnum(r"Requests/sec:\s*([0-9.]+)", text)
    dur = fnum(r"Total:\s*([0-9.]+)\s*secs", text)
    avg = fnum(r"Average:\s*([0-9.]+)\s*secs", text)
    fastest = fnum(r"Fastest:\s*([0-9.]+)\s*secs", text)
    slowest = fnum(r"Slowest:\s*([0-9.]+)\s*secs", text)
    p50 = fnum(r"50%+\s*in\s*([0-9.]+)\s*secs", text)
    p90 = fnum(r"90%+\s*in\s*([0-9.]+)\s*secs", text)
    p95 = fnum(r"95%+\s*in\s*([0-9.]+)\s*secs", text)
    p99 = fnum(r"99%+\s*in\s*([0-9.]+)\s*secs", text)
    total_bytes = fnum(r"Total data:\s*([0-9]+)\s*bytes", text)

    requests = 0
    errors = 0
    for code, count in re.findall(r"\[(\d+)\]\s*(\d+)\s*responses", text):
        n = int(count)
        requests += n
        if not code.startswith("2"):
            errors += n
    if requests == 0:
        print(f"hey_record: no successful responses in {heyout}", file=sys.stderr)
        sys.exit(3)

    ms = lambda s: "" if s is None else round(s * 1000.0, 3)
    row = {
        "timestamp": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "batch": batch, "target": target, "version": version, "commit": commit,
        "label": label, "mode": mode, "workers": 1, "threads": "", "procs": "",
        "connections": conns, "pipeline": 1,
        "duration_s": round(dur, 3) if dur else float(duration),
        "requests": requests, "requests_per_sec": round(rps, 2) if rps else 0.0,
        "bytes": int(total_bytes) if total_bytes else "",
        "errors": errors,
        "latency_avg_ms": ms(avg), "latency_min_ms": ms(fastest),
        "latency_p50_ms": ms(p50), "latency_p90_ms": ms(p90),
        "latency_p95_ms": ms(p95), "latency_p99_ms": ms(p99),
        "latency_p999_ms": "", "latency_max_ms": ms(slowest),
        "latency_stddev_ms": "", "server_cpu_user_s": "", "server_cpu_sys_s": "",
        "server_cpu_total_s": "", "client_cpu_s": "", "rss_idle_kb": "",
        "rss_peak_kb": "", "binary_bytes": os.path.getsize(binary),
        "lib_bytes": lib_bytes, "tool": "hey", "payload_bytes": payload_bytes,
        "host_cpus": host_cpus, "host_model": host_model,
    }
    exists = os.path.exists(csv_path) and os.path.getsize(csv_path) > 0
    with open(csv_path, newline="") as fh:
        fieldnames = next(csv.reader(fh))
    with open(csv_path, "a", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=fieldnames)
        w.writerow({k: row.get(k, "") for k in fieldnames})
    print(f"==> {label}: {row['requests_per_sec']} req/s · "
          f"p99 {row['latency_p99_ms']} ms · {errors} errors (hey)")


if __name__ == "__main__":
    main()
