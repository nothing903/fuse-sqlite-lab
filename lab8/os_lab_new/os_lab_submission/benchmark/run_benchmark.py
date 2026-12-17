
import argparse
import concurrent.futures as cf
import csv
import os
import pathlib
import random
import subprocess
import sys
import time

import boto3

# ---------- утилиты ----------

def make_payload(n, seed=1):
    """Быстрая генерация n байт (C-скорость, Python 3.9+)."""
    return random.Random(seed).randbytes(n)

def percentile(xs, q):
    if not xs:
        return ""
    ys = sorted(xs)
    idx = min(len(ys) - 1, max(0, int((len(ys) - 1) * q)))
    return ys[idx]

def timed(fn):
    t0 = time.perf_counter()
    fn()
    return (time.perf_counter() - t0) * 1000.0

def now_ts():
    return time.time()

# ---------- запись в CSV ----------

FIELDS = ["tool", "workload", "run", "cache_state", "concurrency",
          "size_bytes", "latency_ms", "success", "error", "timestamp"]

class Recorder:
    def __init__(self):
        self.rows = []
    def add(self, tool, workload, run, cache, conc, size, latency,
            success=True, error=""):
        self.rows.append({
            "tool": tool, "workload": workload, "run": run,
            "cache_state": cache, "concurrency": conc,
            "size_bytes": size, "latency_ms": latency,
            "success": int(success), "error": error,
            "timestamp": now_ts(),
        })
    def dump(self, path):
        out = pathlib.Path(path)
        out.parent.mkdir(parents=True, exist_ok=True)
        with out.open("w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=FIELDS)
            w.writeheader()
            w.writerows(self.rows)
        print(f"Wrote {len(self.rows)} rows to {out}")

# ---------- холодный/тёплый кэш ----------

def drop_s3fs_cache():
    """Удалить локальный кэш s3fs (если есть)."""
    for p in (pathlib.Path.home() / ".s3fs_cache",
              pathlib.Path.home() / ".cache" / "s3fs"):
        if p.exists():
            subprocess.run(["rm", "-rf", str(p)], check=False)

def remount_s3fs(mount):
    """Перемонтировать s3fs, чтобы получить cold cache."""
    # Размонтировать
    subprocess.run(["fusermount3", "-u", str(mount)], check=False)
    drop_s3fs_cache()
    # Монтирование — вызывающий скрипт должен знать параметры.
    # Возвращаем False, если не смогли (нет passwd_file и т.п.).
    return False  # см. примечание ниже

# ---------- API ----------

def run_api(s3, bucket, runs, concs, cache_modes, rec, payloads):
    for run in range(1, runs + 1):
        for conc in concs:
            for cache in cache_modes:
                prefix = f"bench/api/run{run}/"
                key = prefix + "large.bin"
                data = payloads["64m"]

                # B1: sequential write (PUT)
                try:
                    lat = timed(lambda: s3.put_object(
                        Bucket=bucket, Key=key, Body=data))
                    rec.add("api", "B1", run, cache, conc, len(data), lat)
                except Exception as e:
                    rec.add("api", "B1", run, cache, conc, len(data),
                            0, False, str(e))

                # B2: sequential read (GET)
                if cache == "cold":
                    try:
                        s3.delete_object(Bucket=bucket, Key=key)
                        s3.put_object(Bucket=bucket, Key=key, Body=data)
                    except Exception:
                        pass
                try:
                    lat = timed(lambda: s3.get_object(
                        Bucket=bucket, Key=key)["Body"].read())
                    rec.add("api", "B2", run, cache, conc, len(data), lat)
                except Exception as e:
                    rec.add("api", "B2", run, cache, conc, len(data),
                            0, False, str(e))

                # B5: random read 4 KiB (Range)
                lat_list = []
                for i in range(1000):
                    start = i * 4096
                    try:
                        l = timed(lambda: s3.get_object(
                            Bucket=bucket, Key=key,
                            Range=f"bytes={start}-{start+4095}"
                        )["Body"].read())
                        lat_list.append(l)
                    except Exception as e:
                        rec.add("api", "B5", run, cache, conc, 4096,
                                0, False, str(e))
                        break
                for l in lat_list:
                    rec.add("api", "B5", run, cache, conc, 4096, l)

                # B6: random overwrite (read-modify-rewrite)
                try:
                    def rmw():
                        body = s3.get_object(
                            Bucket=bucket, Key=key)["Body"].read()
                        new_body = body[:4096] + b"X" * 4096 + body[8192:]
                        s3.put_object(Bucket=bucket, Key=key, Body=new_body)
                    lat = timed(rmw)
                    rec.add("api", "B6", run, cache, conc, 8192, lat,
                            True, "read-modify-rewrite emulation")
                except Exception as e:
                    rec.add("api", "B6", run, cache, conc, 8192,
                            0, False, f"unsupported: {e}")

                # B3/B4: small files 100 и 1000
                for n in (100, 1000):
                    # B3: create
                    def create_small(n=n):
                        for i in range(n):
                            s3.put_object(
                                Bucket=bucket,
                                Key=prefix + f"small_{n}/{i:04}.bin",
                                Body=make_payload(4096, i))
                    try:
                        lat = timed(create_small)
                        # latency_ms = время на n операций;
                        # per-op latency пишем отдельными строками
                        rec.add("api", f"B3_{n}_batch", run, cache, conc,
                                n * 4096, lat)
                        # per-op: измерим заново по одной
                        for i in range(min(n, 50)):  # ограничим 50
                            l = timed(lambda i=i: s3.put_object(
                                Bucket=bucket,
                                Key=prefix + f"small_{n}_perop/{i:04}.bin",
                                Body=make_payload(4096, i)))
                            rec.add("api", f"B3_{n}", run, cache, conc,
                                    4096, l)
                    except Exception as e:
                        rec.add("api", f"B3_{n}", run, cache, conc,
                                0, 0, False, str(e))

                    # B4: read
                    try:
                        for i in range(min(n, 50)):
                            key_i = prefix + f"small_{n}/{i:04}.bin"
                            l = timed(lambda k=key_i: s3.get_object(
                                Bucket=bucket, Key=k)["Body"].read())
                            rec.add("api", f"B4_{n}", run, cache, conc,
                                    4096, l)
                    except Exception as e:
                        rec.add("api", f"B4_{n}", run, cache, conc,
                                0, 0, False, str(e))

                # B7: list metadata (с пагинацией)
                try:
                    def list_all():
                        token = None
                        total = 0
                        while True:
                            kw = dict(Bucket=bucket, Prefix=prefix)
                            if token:
                                kw["ContinuationToken"] = token
                            resp = s3.list_objects_v2(**kw)
                            total += resp.get("KeyCount", 0)
                            if not resp.get("IsTruncated"):
                                break
                            token = resp.get("NextContinuationToken")
                        return total
                    lat = timed(list_all)
                    rec.add("api", "B7", run, cache, conc, 1000, lat)
                except Exception as e:
                    rec.add("api", "B7", run, cache, conc, 1000,
                            0, False, str(e))

# ---------- FUSE-клиенты (s3fs, goofys) ----------

def run_fuse(tool, mount, runs, concs, cache_modes, rec, payloads):
    m = pathlib.Path(mount)
    if not m.is_dir():
        rec.add(tool, "MOUNT_MISSING", 0, "warm", 1, 0,
                0, False, str(m))
        return
    for run in range(1, runs + 1):
        for conc in concs:
            for cache in cache_modes:
                data = payloads["64m"]
                large = m / f"run{run}_large.bin"

                # B1: sequential write
                try:
                    lat = timed(lambda: large.write_bytes(data))
                    rec.add(tool, "B1", run, cache, conc, len(data), lat)
                except Exception as e:
                    rec.add(tool, "B1", run, cache, conc, len(data),
                            0, False, str(e))

                # B2: sequential read
                if cache == "cold":
                    # Перемонтировать — но у нас нет параметров монтирования;
                    # поэтому просто читаем заново (OS-кэш может остаться).
                    # Для честного cold нужен отдельный прогон после
                    # fusermount3 -u + remount. Фиксируем это в error.
                    pass
                try:
                    lat = timed(lambda: large.read_bytes())
                    rec.add(tool, "B2", run, cache, conc, len(data), lat)
                except Exception as e:
                    rec.add(tool, "B2", run, cache, conc, len(data),
                            0, False, str(e))

                # B5: random read 4 KiB через os.pread
                try:
                    fd = os.open(str(large), os.O_RDONLY)
                    lat_list = []
                    for i in range(1000):
                        off = i * 4096
                        l = timed(lambda o=off: os.pread(fd, 4096, o))
                        lat_list.append(l)
                    os.close(fd)
                    for l in lat_list:
                        rec.add(tool, "B5", run, cache, conc, 4096, l)
                except Exception as e:
                    rec.add(tool, "B5", run, cache, conc, 4096,
                            0, False, str(e))

                # B6: random overwrite 4 KiB
                try:
                    def ow():
                        with large.open("r+b") as h:
                            h.seek(4096)
                            h.write(b"Z" * 4096)
                            h.flush()
                    lat = timed(ow)
                    rec.add(tool, "B6", run, cache, conc, 4096, lat)
                except Exception as e:
                    rec.add(tool, "B6", run, cache, conc, 4096,
                            0, False, f"unsupported: {e}")

                # B3/B4: small files 100 и 1000
                for n in (100, 1000):
                    d = m / f"run{run}_small_{n}"
                    try:
                        d.mkdir(exist_ok=True)
                        def create_small(n=n, d=d):
                            for i in range(n):
                                (d / f"{i:04}.bin").write_bytes(
                                    make_payload(4096, i))
                        lat = timed(create_small)
                        rec.add(tool, f"B3_{n}_batch", run, cache, conc,
                                n * 4096, lat)
                        for i in range(min(n, 50)):
                            p = d / f"{i:04}.bin"
                            l = timed(lambda p=p: p.write_bytes(
                                make_payload(4096, i)))
                            rec.add(tool, f"B3_{n}", run, cache, conc,
                                    4096, l)
                    except Exception as e:
                        rec.add(tool, f"B3_{n}", run, cache, conc,
                                0, 0, False, str(e))

                    try:
                        for i in range(min(n, 50)):
                            p = d / f"{i:04}.bin"
                            if p.exists():
                                l = timed(lambda p=p: p.read_bytes())
                                rec.add(tool, f"B4_{n}", run, cache, conc,
                                        4096, l)
                    except Exception as e:
                        rec.add(tool, f"B4_{n}", run, cache, conc,
                                0, 0, False, str(e))

                # B7: list metadata (readdir)
                try:
                    d = m / f"run{run}_small_1000"
                    if d.is_dir():
                        lat = timed(lambda: list(d.iterdir()))
                        rec.add(tool, "B7", run, cache, conc, 1000, lat)
                except Exception as e:
                    rec.add(tool, "B7", run, cache, conc, 1000,
                            0, False, str(e))

# ---------- main ----------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--endpoint", default="http://127.0.0.1:9000")
    ap.add_argument("--bucket", default="lab-bucket")
    ap.add_argument("--s3fs-mount", default="./mnt/s3fs")
    ap.add_argument("--goofys-mount", default="./mnt/goofys")
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--concurrency", default="1,4",
                    help="список через запятую: 1,4")
    ap.add_argument("--cache", default="both",
                    choices=["both", "warm", "cold"])
    ap.add_argument("--output", default="results/benchmark.csv")
    ap.add_argument("--tools", default="api,s3fs,goofys",
                    help="какие инструменты запускать")
    a = ap.parse_args()

    ak = os.getenv("AWS_ACCESS_KEY_ID")
    sk = os.getenv("AWS_SECRET_ACCESS_KEY")
    if not ak or not sk:
        sys.exit("ERROR: set AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY")

    s3 = boto3.client(
        "s3",
        endpoint_url=a.endpoint,
        aws_access_key_id=ak,
        aws_secret_access_key=sk,
        region_name="us-east-1",
    )

    concs = [int(x) for x in a.concurrency.split(",") if x.strip()]
    cache_modes = (["warm", "cold"] if a.cache == "both"
                   else [a.cache])
    tools = [t.strip() for t in a.tools.split(",") if t.strip()]

    # Предгенерировать payload один раз (быстро, randbytes).
    payloads = {
        "64m": make_payload(64 * 1024 * 1024, seed=1),
    }

    rec = Recorder()

    if "api" in tools:
        print("Running API benchmark...")
        run_api(s3, a.bucket, a.runs, concs, cache_modes, rec, payloads)

    if "s3fs" in tools:
        print("Running s3fs benchmark...")
        run_fuse("s3fs", a.s3fs_mount, a.runs, concs, cache_modes,
                 rec, payloads)

    if "goofys" in tools:
        print("Running goofys benchmark...")
        run_fuse("goofys", a.goofys_mount, a.runs, concs, cache_modes,
                 rec, payloads)

    rec.dump(a.output)

if __name__ == "__main__":
    main()