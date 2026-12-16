#!/usr/bin/env python3
"""Run the TPC-H comparison: jparser against the pinned simdjson reference.

The measured object is the repository's own `jparser_bench`, so this script
contains no parser and no timer of its own. It drives the two commands the
harness defines:

    jparser_bench verify  CORPUS KEY...                    -> exact-span oracle
    jparser_bench measure jparser|simdjson CORPUS SHA SIG KEY...

`verify` compares every selected span, kind, order and missing mask between the
two implementations and refuses the corpus if they disagree, so a number is only
produced after the oracle passes on the same bytes.

Pairs are executed AB, BA, AB, BA, ... so a monotone drift in the machine
(turbo state, thermal, co-tenant) does not favour one arm. Each pair yields one
ratio; the reported result is the median of the paired ratios plus every
individual observation, which is what makes a `median` auditable.

Usage:
    run_tpch_bench.py --bench build/jparser_bench --corpus lineitem.jsonl \
        --label narrow --keys l_orderkey,l_partkey,l_extendedprice,l_discount \
        --pairs 5 --out docs/reports/tpch-lineitem-narrow.json

Exit status is 0 only when the oracle passed and every pair produced a
comparable ratio.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import statistics
import subprocess
import sys
import time
from pathlib import Path


def sha256File(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def runBench(bench: Path, arguments: list[str]) -> dict:
    """Run one bench invocation and return its single JSON line."""
    started = time.monotonic()
    completed = subprocess.run(
        [str(bench)] + arguments, capture_output=True, text=True, check=False
    )
    elapsed = time.monotonic() - started
    if completed.returncode != 0:
        print(
            "run_tpch_bench: %s failed (exit %d)\n%s%s"
            % (
                " ".join(arguments),
                completed.returncode,
                completed.stdout,
                completed.stderr,
            ),
            file=sys.stderr,
        )
        raise SystemExit(1)
    lines = [line for line in completed.stdout.splitlines() if line.strip()]
    if len(lines) != 1:
        print(
            "run_tpch_bench: expected exactly one JSON line, got %d" % len(lines),
            file=sys.stderr,
        )
        raise SystemExit(1)
    record = json.loads(lines[0])
    record["process_wall_s"] = round(elapsed, 3)
    return record


def cpuModel() -> str:
    try:
        with open("/proc/cpuinfo", encoding="utf-8") as handle:
            for line in handle:
                if line.startswith("model name"):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or "unknown"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", required=True, type=Path)
    parser.add_argument("--corpus", required=True, type=Path)
    parser.add_argument(
        "--keys",
        required=True,
        help="comma-separated top-level keys to project (at most 64)",
    )
    parser.add_argument(
        "--label", required=True, help="name of this key set in the receipt"
    )
    parser.add_argument("--pairs", type=int, default=5)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()

    keys = [key for key in args.keys.split(",") if key]
    if not keys or len(keys) > 64:
        print("run_tpch_bench: 1..64 keys are required", file=sys.stderr)
        return 1
    if args.pairs < 1:
        print("run_tpch_bench: at least one pair is required", file=sys.stderr)
        return 1

    corpus_sha = sha256File(args.corpus)
    bench_bytes = args.bench.stat().st_size
    bench_sha = sha256File(args.bench)

    print("run_tpch_bench: oracle pass over %s" % args.corpus.name, file=sys.stderr)
    oracle = runBench(args.bench, ["verify", str(args.corpus)] + keys)
    signature = oracle["signature"]
    print(
        "run_tpch_bench: oracle passed rows=%d payload_bytes=%d signature=%s"
        % (oracle["rows"], oracle["payload_bytes"], signature),
        file=sys.stderr,
    )

    observations = []
    for index in range(args.pairs):
        order = ["jparser", "simdjson"] if index % 2 == 0 else ["simdjson", "jparser"]
        pair = {}
        for backend in order:
            pair[backend] = runBench(
                args.bench,
                ["measure", backend, str(args.corpus), corpus_sha, signature] + keys,
            )
            metadata = pair[backend]["metadata"]
            print(
                "run_tpch_bench: pair %d %-8s decode_cpu=%8.3f ms native_cpu=%8.3f ms"
                % (
                    index + 1,
                    backend,
                    metadata["decode_cpu_ns"] / 1e6,
                    metadata["native_cpu_ns"] / 1e6,
                ),
                file=sys.stderr,
            )
        decode_ratio = (
            pair["jparser"]["metadata"]["decode_cpu_ns"]
            / pair["simdjson"]["metadata"]["decode_cpu_ns"]
        )
        native_ratio = (
            pair["jparser"]["metadata"]["native_cpu_ns"]
            / pair["simdjson"]["metadata"]["native_cpu_ns"]
        )
        observations.append(
            {
                "pair": index + 1,
                "order": order,
                "jparser": pair["jparser"],
                "simdjson": pair["simdjson"],
                "jparser_over_simdjson_decode_cpu": decode_ratio,
                "jparser_over_simdjson_native_cpu": native_ratio,
            }
        )

    decode_ratios = [item["jparser_over_simdjson_decode_cpu"] for item in observations]
    native_ratios = [item["jparser_over_simdjson_native_cpu"] for item in observations]
    payload = int(oracle["payload_bytes"])
    decode_cpu = statistics.median(
        item["jparser"]["metadata"]["decode_cpu_ns"] for item in observations
    )
    reference_cpu = statistics.median(
        item["simdjson"]["metadata"]["decode_cpu_ns"] for item in observations
    )
    receipt = {
        "schema_version": 1,
        "label": args.label,
        "keys": keys,
        "pairs": args.pairs,
        "corpus": {
            # File name only: the digest is the corpus identity, and a receipt
            # must not carry the operator's directory layout.
            "file": args.corpus.name,
            "sha256": corpus_sha,
            "rows": int(oracle["rows"]),
            "payload_bytes": payload,
            "mib": round(payload / (1 << 20), 3),
        },
        "harness": {
            "file": args.bench.name,
            "sha256": bench_sha,
            "bytes": bench_bytes,
        },
        "host": {
            "cpu": cpuModel(),
            "logical_cpus": os.cpu_count(),
            "platform": platform.platform(),
        },
        "oracle": oracle,
        "observations": observations,
        "summary": {
            "median_jparser_over_simdjson_decode_cpu": statistics.median(decode_ratios),
            "median_jparser_over_simdjson_native_cpu": statistics.median(native_ratios),
            "decode_ratios": decode_ratios,
            "native_ratios": native_ratios,
            "median_jparser_decode_cpu_ns": decode_cpu,
            "median_simdjson_decode_cpu_ns": reference_cpu,
            "median_jparser_mib_per_s": round(payload / (1 << 20) / (decode_cpu / 1e9), 3),
            "median_simdjson_mib_per_s": round(
                payload / (1 << 20) / (reference_cpu / 1e9), 3
            ),
        },
    }
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    summary = receipt["summary"]
    print(
        "run_tpch_bench: %s keys=%d median decode CPU jparser/simdjson = %.4f "
        "(%.1f MiB/s vs %.1f MiB/s)"
        % (
            args.label,
            len(keys),
            summary["median_jparser_over_simdjson_decode_cpu"],
            summary["median_jparser_mib_per_s"],
            summary["median_simdjson_mib_per_s"],
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
