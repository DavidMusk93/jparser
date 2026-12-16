"""Replay every JSONL record through jparser and an independent full-value oracle."""

import argparse
import hashlib
import json
import struct
import subprocess
from pathlib import Path

from differential import verify


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runner", type=Path)
    parser.add_argument("jsonl", type=Path)
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--keys", nargs="+", required=True)
    args = parser.parse_args()
    if len(args.keys) > 64 or len(set(args.keys)) != len(args.keys):
        parser.error("keys must be distinct; maximum 64")
    source_hash = hashlib.sha256()
    payload_bytes = rows = matches = nonmonotone_rows = 0
    with subprocess.Popen([str(args.runner), *args.keys], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE) as child:
        try:
            with args.jsonl.open("rb") as source:
                for row, raw in enumerate(source, 1):
                    source_hash.update(raw)
                    payload = raw[:-1] if raw.endswith(b"\n") else raw
                    if len(payload) > 16 * 1024 * 1024:
                        raise ValueError(f"row {row} exceeds test transport bound")
                    child.stdin.write(struct.pack("<I", len(payload)))
                    child.stdin.write(payload)
                    child.stdin.flush()
                    actual = json.loads(child.stdout.readline())
                    verify(payload, actual, row, args.keys)
                    if actual["status"] != 0:
                        raise ValueError(f"row {row} is invalid; cannot qualify corpus")
                    payload_bytes += len(payload)
                    rows += 1
                    matches += len(actual["matches"])
                    nonmonotone_rows += not actual["monotone"]
            child.stdin.close()
            if child.stdout.read() or child.wait() != 0:
                raise RuntimeError("test transport did not terminate cleanly")
        except BaseException:
            child.kill()
            child.wait()
            raise
    if source_hash.hexdigest() != args.sha256:
        raise ValueError("consumed input SHA-256 differs from the frozen corpus")
    if payload_bytes < 500 * 1024 * 1024:
        raise ValueError(f"need at least 500 MiB of distinct input, got {payload_bytes} bytes")
    print(json.dumps({
        "status": "passed", "rows": rows, "payload_bytes": payload_bytes,
        "input_sha256": source_hash.hexdigest(), "matches": matches,
        "nonmonotone_rows": nonmonotone_rows, "keys": args.keys,
        "oracle": "CPython JSON, duplicate preserving, every selected complete value",
        "performance_acceptance": False,
    }))


if __name__ == "__main__":
    main()
