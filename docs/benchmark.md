# Comparison: TPC-H lineitem

One question, one corpus, one contract: with **complete validation** and
**top-level raw-span projection**, what does each library cost per payload byte
on a flat analytical table.

```text
+--------------------------+          +--------------------------+
| jparser                  |          | simdjson 3.9.3           |
| full validation, no DOM  |          | full DOM validation      |
| root-depth key match     |          | then one On-Demand pass  |
| borrowed spans           |          | borrowed spans           |
+-------------+------------+          +-------------+------------+
              |                                     |
              +------------------+------------------+
                                 |
                                 v
                    +-----------------------------+
                    | identical spans required    |
                    | 6,001,215 rows, every field |
                    +--------------+--------------+
                                   |
                                   v
                    +-----------------------------+
                    | AB, BA, AB, BA, AB          |
                    | decode CPU, paired ratios   |
                    +-----------------------------+
```

Both arms pay for complete validation, because the contract this library offers
is "validated spans". The simdjson arm additionally builds a DOM — that is the
cost of getting exact original spans from it, not a strawman: unchecked On-Demand
would not produce validated spans at all.

## Corpus

| Field         | Value                                                                                                          |
| ------------- | -------------------------------------------------------------------------------------------------------------- |
| Source        | official TPC-H `dbgen`, `-s 1 -T L`                                                                            |
| Generator     | `tpch-dbgen` public source, archive SHA-256 `43fc179e039a019f60fe9a9b0fc731e49372ec59cb47d144c405e6ac49891172` |
| Rows          | 6,001,215                                                                                                      |
| Columns       | 16 (`l_orderkey` … `l_comment`), first eight numeric                                                           |
| Payload bytes | 2,176,150,027 excluding record separators (2,075.3 MiB)                                                        |
| JSONL SHA-256 | `c32dd2a75ff4978536212fd39be5a0c74d2d15cd73f84a73d2e426f4cfd1648d`                                             |
| Max record    | 389 bytes                                                                                                      |
| Batches       | 5,861 (row-limited at 1024 rows; max 372,777 bytes)                                                            |

Generation, conversion and the paired runner are in
[`../bench/tpch/README.md`](../bench/tpch/README.md). The corpus is never
committed; the two digests above are what makes a later run comparable.

## Host and identity

| Field    | Value                                                                                  |
| -------- | -------------------------------------------------------------------------------------- |
| CPU      | Intel Xeon Platinum 8457C, 64 logical CPUs                                             |
| OS / cc  | Linux, `gcc 8.3.0`, `-O2 -g -std=c11` for jparser, `-O2 -g -std=c++17` for the harness |
| simdjson | 3.9.3, active implementation **`icelake`** (AVX-512)                                   |
| jparser  | `sse2` in the default build, `avx2` in the explicit `-mavx2` build                     |
| Oracle   | execution signature per key set; 6,001,215 rows verified span-exact                    |

`make bench` records the executable digest in every receipt under
[`reports/`](reports/). A number without that digest is a story, not a
measurement.

## Results

`ratio` is `jparser decode CPU / simdjson decode CPU`; below 1.0 means jparser
used less CPU. Throughput is payload MiB per second of decode CPU, which includes
validation, projection, the execution checksum and per-batch parser teardown.

| Key set               | jparser build | jparser MiB/s | simdjson MiB/s | median ratio | paired ratios                         |
| --------------------- | ------------- | ------------: | -------------: | -----------: | ------------------------------------- |
| narrow (6 columns)    | `sse2`        | 663.7         | 352.0          | 0.5326       | 0.540 / 0.487 / 0.533 / 0.537 / 0.512 |
| narrow (6 columns)    | `avx2`        | 712.5         | 354.5          | 0.4919       | 0.509 / 0.514 / 0.489 / 0.472 / 0.492 |
| wide (all 16 columns) | `sse2`        | 561.3         | 295.5          | 0.5369       | 0.549 / 0.559 / 0.507 / 0.516 / 0.537 |
| wide (all 16 columns) | `avx2`        | 635.9         | 297.1          | 0.4597       | 0.460 / 0.433 / 0.461 / 0.456 / 0.469 |

Reading the table:

- **The ordering is stable, the magnitude is not.** Every pair across every key
  set and both builds put jparser between 0.43 and 0.56 of simdjson's decode CPU.
  The reported number is the median of the paired ratios, and the spread is
  published rather than averaged away.
- **Key count moves both arms.** Going from 6 to all 16 keys cost jparser 15 % and
  simdjson 16 % of throughput: with more selected keys the simdjson On-Demand
  pass does more work per document, and jparser fills more hit slots.
- **Vector width is a separate variable.** The default build is `sse2`; an
  explicit `-mavx2` build lifts jparser throughput by 7.4 % at 6 keys and 13.3 %
  at 16 keys. simdjson ran its AVX-512 implementation in both cases, so the
  comparison is not "same-width vectors on both sides" and must not be read that
  way.
- **Nothing here is a claim about typed decoding.** Both arms return bytes. A
  decoder that unescapes strings, lowercases keys and builds typed columns pays
  costs this harness does not measure, and this library deliberately does not
  claim them.

## What is not claimed

| Not claimed                                           | Why                                                                                                             |
| ----------------------------------------------------- | --------------------------------------------------------------------------------------------------------------- |
| A win under a different simdjson contract             | The reference validates a DOM and then scans it; unchecked On-Demand is cheaper and produces no validated spans |
| Production QPS or CPU reduction                       | One host, one corpus shape, no queueing, no sink, no columnar output                                            |
| Representativeness for nested or skewed rows          | `lineitem` is flat and uniform; per-row key names repeat, which a columnar format would not                     |
| A stable ratio across machines                        | The paired spread shows the ratio moves with machine state; a different CPU is a different measurement          |
| That the historical ingestion corpus behaves the same | That corpus is not distributable with this repository, so no number from it is repeated here                    |

## Reproducing

```bash
make bench                                    # fetch pinned simdjson, build harness
make tpch-corpus TPCH_TBL=/path/lineitem.tbl  # -> .tmp/tpch/lineitem-sf1.jsonl
make tpch-bench                               # baseline build, both key sets
make tpch-bench TPCH_BENCH=build/jparser_bench_avx2 TPCH_LABEL_TAG=-avx2
```

Receipts land in `docs/reports/` with the corpus digest, harness digest, host,
every pair and the median. Re-measuring on a different machine is expected to
produce a different median and the same ordering — if the ordering flips, the
corpus or the contract changed and the note needs a new entry, not an edit.
