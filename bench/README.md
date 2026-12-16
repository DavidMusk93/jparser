# Validated raw-span comparison

A library-level comparison of complete JSON validation plus ordered top-level
raw-value projection. It is **not** a typed decoder: it excludes BIGINT casts,
decoded string output, lowercase fallback, first-successful-write, columnar
vectors, queueing and sink work.

The reference is pinned simdjson 3.9.3 doing a complete DOM validation pass
followed by one sequential On-Demand object traversal to obtain exact original
spans. It is not DOM-only projection and not unchecked On-Demand, so a win
against this adapter must not be described as a win against every simdjson
workload. simdjson's number range checking also differs from jparser's
grammar-only numbers; the measured corpus must pass both implementations without
dropping records.

## Production-informed controls

- The hard row limit is 1024 and the payload-byte limit is 16 MiB, matching the
  saved row option and deployed default of the ingestion job this harness was
  modelled on. JSONL separators do not consume the payload budget. An oversized
  first record may form a singleton batch.
- Query configuration lives across batches, while simdjson document buffers are
  released after every batch inside the timed window. Reuse within a batch stays
  enabled. jparser's per-row parser context is stack-local.
- Both arms borrow the same immutable input owner, retained until the process
  finishes. The input owner has an 8 GiB admission ceiling including separators
  and padding. This is not a claim to reproduce production queue pressure or the
  exact lifetime of downstream raw-log references.
- The common hit scratch buffer comes from a 32 MiB-capacity buddy pool.
  jparser's query plan uses that pool too; simdjson owns its internal memory.
  This small scratch pool is **not** an RSS bound. Actual reserved
  payload/system bytes are reported separately.
- Batches use views; there is no extra batch payload copy. One complete
  selected-arm warmup precedes one complete measured traversal.
- The harness reconstructs batches from limits. Persisted rows do not preserve
  arrival order, coalesce boundaries or the production batch distribution. Name
  that limitation in every production-facing result.

## Build

```bash
make bench            # fetch pinned simdjson by digest, build the harness
make test-bench       # reference, batch and admission contract tests
```

The simdjson archive is fetched into `vendor/` and verified against a pinned
SHA-256 before extraction; `https_proxy` is honoured if egress needs one. A
release build should record compiler, flags, CPU features and the executable
hash, because none of those are implied by a source revision.

## Commands

```text
jparser_bench contract
jparser_bench verify INPUT KEY...
jparser_bench measure jparser|simdjson INPUT ORACLE_SHA SIGNATURE KEY...
```

Both `verify` and `measure` require at least 524,288,000 actual payload bytes in
the file, not multiplied by warmups, loops or repetitions. `verify` compares every
row's count, missing mask, order diagnostic and every key/kind/offset/length, then
verifies both batched execution signatures.

`ORACLE_SHA` is a caller-provided digest of a frozen correctness receipt; it is
echoed for runner correlation, not authenticated by the native executable. The
signature is a non-cryptographic execution checksum, not a corpus hash. The
external controller must pin and recheck the input, executable, source, oracle,
query keys and contract, and must reject a failed verification, identity drift,
partial journal, mismatched metadata or an insufficient corpus.

## Metrics

`metadata.decode_cpu_ns` and `decode_wall_ns` include complete validation,
projection, execution checksum and per-batch document-buffer destruction. Batch
clock setup/end overhead is small but not zero. `native_cpu_ns` and
`native_wall_ns` additionally include batch scheduling and the clock calls.
`debug_task_ms` is decode wall time; it is not process wall time.

Process-level CPU/RSS/I/O belongs to an external runner, not to this executable.
Process metrics include input loading, setup, selected-arm warmup, measurement and
teardown; do not mix them with the decode clocks. Report every pair, compute the
median of paired ratios, and preserve failures and CPU noise observations. This is
a bounded comparison, not production CPU/QPS acceptance.

## Corpora

| Corpus                 | Generator                     | Report              |
| ---------------------- | ----------------------------- | ------------------- |
| TPC-H `lineitem` SF1   | official `dbgen`, see `tpch/` | `docs/benchmark.md` |
| Production-shaped rows | captured ingestion payload    | `docs/benchmark.md` |

`tpch/` documents the conversion contract and the paired runner; it never commits
generated data.
