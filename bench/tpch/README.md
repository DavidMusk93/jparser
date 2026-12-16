# TPC-H comparison corpus

This directory turns the official TPC-H `lineitem` table into the JSONL corpus the
simdjson comparison consumes, and drives the paired measurement. It contains no
parser: the measured object is `build/jparser_bench`, the same harness the
repository's own bench tests exercise.

```text
+-----------------------+
| TPC-H dbgen, scale 1  |
| dbgen -s 1 -T L       |
+-----------+-----------+
            | lineitem.tbl (pipe separated, 16 columns)
            v
+-----------------------+
| tpch_to_jsonl.py      |
| fixed column mapping  |
+-----------+-----------+
            | compact JSONL, one row per line
            v
+-----------------------+     verify      +---------------------------+
| lineitem-sf1.jsonl    |---------------->| exact-span oracle: both   |
| ~3.2 GiB payload      |                 | arms, every field         |
+-----------+-----------+                 +-------------+-------------+
            |                                           | pass only
            |                                           v
            |                             +---------------------------+
            +---------------------------->| measure jparser           |
                                          | measure simdjson          |
                                          | AB, BA, AB, BA, ...       |
                                          +-------------+-------------+
                                                        |
                                                        v
                                          +---------------------------+
                                          | docs/reports/tpch-*.json  |
                                          | receipt: identities, all  |
                                          | pairs, median ratio       |
                                          +---------------------------+
```

## Getting the data

TPC-H `dbgen` is distributed by the TPC and is not vendored here. Any build of it
that produces the standard `lineitem.tbl` works; the corpus that the recorded
receipt was measured on came from a `dbgen` built from public source:

```bash
tar xzf tpch-dbgen.tar.gz && cd tpch-dbgen-master
make -f makefile.suite MACHINE=LINUX DATABASE=SQLSERVER WORKLOAD=TPCH CC=cc
./dbgen -s 1 -T L -f          # 6,001,215 lineitem rows, ~725 MiB
```

Always record the archive digest of the `dbgen` source you used and the digest of
the `.tbl` you generated. A TPC-H row is stable across generator builds, but the
provenance claim is only as strong as the digest.

## Converting

```bash
make tpch-corpus TPCH_TBL=/path/to/lineitem.tbl
```

`tpch_to_jsonl.py` maps the sixteen columns to sixteen JSON members with the
TPC-H names (`l_orderkey` … `l_comment`), keeps the first eight numeric, and
normalises dbgen's leading-dot decimals (`.04` → `0.04`) so the documents are
valid JSON. Output is compact: the measured quantity is parse work, not
formatting. The converter prints one line of accounting:

```text
tpch_to_jsonl: rows=6001215 payload_bytes=... sha256=... seconds=...
```

`payload_bytes` excludes the per-record newline, which is the same accounting the
bench harness uses for its admission floor. The converter never holds the corpus
in memory and reports a heartbeat every ten seconds.

## Measuring

```bash
make tpch-bench TPCH_PAIRS=5
```

Two key sets are measured on the same corpus:

| Label  | Keys | Intent                                                     |
| ------ | ---: | ---------------------------------------------------------- |
| narrow | 6    | filter and aggregate columns an analytical reader projects |
| wide   | 16   | a full-row projection: every column of the table           |

`run_tpch_bench.py` runs `verify` first. Only after the exact-span oracle agrees
row for row does it run the arms, and it alternates the order (AB, BA, AB, …) so
a monotone machine drift cannot favour one implementation. Every pair is kept in
the receipt; the reported number is the median of the paired ratios.

## Admission and limits

| Rule                  | Value                                                    |
| --------------------- | -------------------------------------------------------- |
| Minimum payload       | 500 MiB of actual payload bytes, counted once            |
| Batch shape           | up to 1024 rows and 16 MiB per batch (harness constants) |
| Input owner budget    | 8 GiB, retained for the whole process                    |
| Hit scratch pool      | 32 MiB buddy pool, shared by plan and hits               |
| Reference parser life | one simdjson DOM+On-Demand parser pair per batch         |

What this is **not**: it is not a TPC-H query benchmark, it does not run any of
the 22 queries, and the JSON key names repeat per row in a way a columnar format
would not. The corpus answers one question — with a complete-validation contract
and raw-span output, what does each library cost per payload byte on a flat
analytical table. Results are recorded in
[`docs/benchmark.md`](../../docs/benchmark.md).
