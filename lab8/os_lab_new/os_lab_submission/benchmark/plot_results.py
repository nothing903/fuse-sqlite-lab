
import argparse
import csv
import pathlib
import statistics

import matplotlib.pyplot as plt

def percentile(xs, q):
    if not xs:
        return float("nan")
    ys = sorted(xs)
    idx = min(len(ys) - 1, max(0, int((len(ys) - 1) * q)))
    return ys[idx]

def load_rows(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))

def valid(rows):
    return [r for r in rows
            if r["success"] == "1" and r["latency_ms"] not in ("", "None")]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", default="results/benchmark.csv")
    ap.add_argument("--outdir", default="results")
    a = ap.parse_args()

    out = pathlib.Path(a.outdir)
    out.mkdir(parents=True, exist_ok=True)
    rows = valid(load_rows(a.input))

    # ---------- 1. Throughput B1 / B2 ----------
    for workload, title, name in [
        ("B1", "Sequential write throughput", "throughput_write.png"),
        ("B2", "Sequential read throughput",  "throughput_read.png"),
    ]:
        agg = {}
        for r in rows:
            if r["workload"] == workload:
                sec = float(r["latency_ms"]) / 1000.0
                if sec > 0:
                    mib = int(r["size_bytes"]) / 1048576.0 / sec
                    key = (r["tool"], r["cache_state"])
                    agg.setdefault(key, []).append(mib)
        if agg:
            keys = list(agg.keys())
            labels = [f"{k[0]}/{k[1]}" for k in keys]
            vals = [statistics.mean(v) for v in agg.values()]
            plt.figure()
            plt.bar(labels, vals)
            plt.ylabel("MiB/s")
            plt.title(title)
            plt.xticks(rotation=30, ha="right")
            plt.tight_layout()
            plt.savefig(out / name)
            plt.close()

    # ---------- 2. p50/p95/p99 для B3/B4 ----------
    for workload in ("B3_100", "B3_1000", "B4_100", "B4_1000"):
        agg = {}
        for r in rows:
            if r["workload"] == workload:
                agg.setdefault(r["tool"], []).append(
                    float(r["latency_ms"]))
        if not agg:
            continue
        labels = list(agg.keys())
        p50 = [percentile(agg[t], 0.50) for t in labels]
        p95 = [percentile(agg[t], 0.95) for t in labels]
        p99 = [percentile(agg[t], 0.99) for t in labels]
        x = range(len(labels))
        w = 0.25
        plt.figure()
        plt.bar([i - w for i in x], p50, width=w, label="p50")
        plt.bar(x,             p95, width=w, label="p95")
        plt.bar([i + w for i in x], p99, width=w, label="p99")
        plt.xticks(list(x), labels, rotation=30, ha="right")
        plt.ylabel("Latency, ms")
        plt.title(f"{workload} latency percentiles")
        plt.legend()
        plt.tight_layout()
        plt.savefig(out / f"{workload}_percentiles.png")
        plt.close()

    # ---------- 3. B5 random read: latency + ops/s ----------
    agg = {}
    for r in rows:
        if r["workload"] == "B5":
            agg.setdefault(r["tool"], []).append(float(r["latency_ms"]))
    if agg:
        labels = list(agg.keys())
        p95 = [percentile(agg[t], 0.95) for t in labels]
        ops = [1000.0 / statistics.median(agg[t])
               if statistics.median(agg[t]) > 0 else 0
               for t in labels]
        fig, ax1 = plt.subplots()
        ax1.bar(labels, p95, color="tab:blue", alpha=0.7,
                label="p95 latency, ms")
        ax1.set_ylabel("p95 latency, ms", color="tab:blue")
        ax2 = ax1.twinx()
        ax2.plot(labels, ops, color="tab:red", marker="o",
                 label="ops/s")
        ax2.set_ylabel("ops/s", color="tab:red")
        plt.title("B5 random read (4 KiB)")
        plt.tight_layout()
        plt.savefig(out / "B5_random_read.png")
        plt.close()

    # ---------- 4. summary.csv ----------
    summary = {}
    for r in rows:
        key = (r["tool"], r["workload"], r["cache_state"])
        summary.setdefault(key, []).append(float(r["latency_ms"]))
    with (out / "summary.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tool", "workload", "cache_state",
                    "count", "p50_ms", "p95_ms", "p99_ms"])
        for (tool, wl, cache), xs in sorted(summary.items()):
            w.writerow([tool, wl, cache, len(xs),
                        percentile(xs, 0.50),
                        percentile(xs, 0.95),
                        percentile(xs, 0.99)])

    # ---------- 5. матрица совместимости B6/B7 ----------
    compat = {}
    for r in rows:
        if r["workload"] in ("B6", "B7"):
            key = (r["tool"], r["workload"])
            compat.setdefault(key, set()).add(int(r["success"]))
    with (out / "compatibility.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tool", "workload", "supported"])
        for (tool, wl), codes in sorted(compat.items()):
            w.writerow([tool, wl, 1 if 1 in codes else 0])

    print(f"Charts and summary written to {out}")

if __name__ == "__main__":
    main()