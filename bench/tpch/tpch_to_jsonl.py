#!/usr/bin/env python3
"""Convert TPC-H `lineitem.tbl` into the JSONL corpus the comparison consumes.

One database row becomes one JSON document with all sixteen TPC-H `lineitem`
columns. The mapping is fixed so a corpus is reproducible from the official
generator alone:

| TPC-H column      | JSON type | Notes                                       |
| ----------------- | --------- | ------------------------------------------- |
| l_orderkey        | number    | integer                                     |
| l_partkey         | number    | integer                                     |
| l_suppkey         | number    | integer                                     |
| l_linenumber      | number    | integer                                     |
| l_quantity        | number    | decimal, e.g. `17` or `17.00`               |
| l_extendedprice   | number    | decimal                                     |
| l_discount        | number    | decimal; dbgen prints `.04`, written `0.04` |
| l_tax             | number    | decimal; same leading-dot normalisation     |
| l_returnflag      | string    | single character                            |
| l_linestatus      | string    | single character                            |
| l_shipdate        | string    | `YYYY-MM-DD`                                |
| l_commitdate      | string    | `YYYY-MM-DD`                                |
| l_receiptdate     | string    | `YYYY-MM-DD`                                |
| l_shipinstruct    | string    | e.g. `DELIVER IN PERSON`                    |
| l_shipmode        | string    | e.g. `AIR`, `TRUCK`                         |
| l_comment         | string    | free text, may contain quotes or backslashes |

Output is compact (no spaces, one document per line) because the measured
quantity is parse work, not pretty printing. Strings are escaped with the
standard JSON escapes; the corpus therefore stays valid even when a comment
carries a quote character.

The converter is a corpus builder, not a benchmark: it never allocates the whole
input, writes records as it reads them, and reports a heartbeat every ten
seconds so a long run stays observable.

Usage:
    tpch_to_jsonl.py --input lineitem.tbl --output lineitem.jsonl
    tpch_to_jsonl.py --input lineitem.tbl --output sample.jsonl --rows 100000

Exit status is 0 only when every input line produced one document and the
payload accounting agrees with the file actually written.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import time

COLUMNS = (
    "l_orderkey",
    "l_partkey",
    "l_suppkey",
    "l_linenumber",
    "l_quantity",
    "l_extendedprice",
    "l_discount",
    "l_tax",
    "l_returnflag",
    "l_linestatus",
    "l_shipdate",
    "l_commitdate",
    "l_receiptdate",
    "l_shipinstruct",
    "l_shipmode",
    "l_comment",
)
# Columns emitted as JSON numbers. Everything else is a JSON string.
NUMERIC = frozenset(COLUMNS[:8])

# Characters that need escaping inside a JSON string literal.
ESCAPES = {
    0x08: "\\b",
    0x09: "\\t",
    0x0A: "\\n",
    0x0C: "\\f",
    0x0D: "\\r",
    0x22: "\\\"",
    0x5C: "\\\\",
}


def jsonString(value: str) -> str:
    """Return `value` as a quoted JSON string literal."""
    out = ['"']
    for char in value:
        code = ord(char)
        if code in ESCAPES:
            out.append(ESCAPES[code])
        elif code < 0x20:
            out.append("\\u%04x" % code)
        else:
            out.append(char)
    out.append('"')
    return "".join(out)


def jsonNumber(value: str) -> str:
    """Return a TPC-H numeric field as a JSON number.

    dbgen prints discounts and taxes as `.04`, which is not a JSON number.
    """
    if value.startswith("."):
        return "0" + value
    if value.startswith("-."):
        return "-0" + value[1:]
    return value


def convertRow(fields: list[str]) -> str:
    parts = []
    for name, value in zip(COLUMNS, fields):
        rendered = jsonNumber(value) if name in NUMERIC else jsonString(value)
        parts.append('"' + name + '":' + rendered)
    return "{" + ",".join(parts) + "}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, help="TPC-H lineitem.tbl path")
    parser.add_argument("--output", required=True, help="JSONL corpus to write")
    parser.add_argument(
        "--rows",
        type=int,
        default=0,
        help="stop after N rows (0 = the whole file); used for smoke fixtures",
    )
    parser.add_argument(
        "--heartbeat-seconds", type=float, default=10.0, help="progress period"
    )
    args = parser.parse_args()

    started = time.monotonic()
    last_report = started
    rows = 0
    payload_bytes = 0
    digest = hashlib.sha256()

    with open(args.input, "rb") as source, open(args.output, "wb") as sink:
        for line_number, raw in enumerate(source, start=1):
            text = raw.rstrip(b"\n").decode("utf-8")
            if text.endswith("\r"):
                text = text[:-1]
            fields = text.split("|")
            if fields and fields[-1] == "":
                fields.pop()
            if len(fields) != len(COLUMNS):
                print(
                    "tpch_to_jsonl: line %d has %d fields, expected %d"
                    % (line_number, len(fields), len(COLUMNS)),
                    file=sys.stderr,
                )
                return 1
            document = convertRow(fields)
            encoded = document.encode("utf-8") + b"\n"
            sink.write(encoded)
            digest.update(encoded)
            rows += 1
            payload_bytes += len(encoded) - 1
            if args.rows and rows >= args.rows:
                break
            now = time.monotonic()
            if now - last_report >= args.heartbeat_seconds:
                elapsed = now - started
                print(
                    "tpch_to_jsonl: %d rows, %.1f MiB payload, %.1fs, %.0f rows/s"
                    % (rows, payload_bytes / (1 << 20), elapsed, rows / elapsed),
                    file=sys.stderr,
                )
                last_report = now

    elapsed = time.monotonic() - started
    # Self-check: the accounting has to agree with the file on disk, and both
    # ends of the corpus have to be valid JSON. A converter that silently emits
    # malformed documents would otherwise only be caught by the bench oracle,
    # two tool invocations later.
    written = os.path.getsize(args.output)
    if written - rows != payload_bytes:
        print(
            "tpch_to_jsonl: accounting mismatch: file %d bytes - %d rows != payload %d"
            % (written, rows, payload_bytes),
            file=sys.stderr,
        )
        return 1
    with open(args.output, "rb") as handle:
        first = handle.readline()
        handle.seek(max(0, written - 4096))
        tail = handle.read().split(b"\n")
        last = next((line for line in reversed(tail) if line), b"")
    for label, document in (("first", first), ("last", last)):
        try:
            json.loads(document)
        except ValueError as error:
            print(
                "tpch_to_jsonl: %s record is not valid JSON: %s" % (label, error),
                file=sys.stderr,
            )
            return 1
    print(
        "tpch_to_jsonl: rows=%d payload_bytes=%d sha256=%s seconds=%.3f"
        % (rows, payload_bytes, digest.hexdigest(), elapsed)
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
