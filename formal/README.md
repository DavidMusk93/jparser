# Bounded Formal Verification

This directory contains executable TLA+ models, their selected TLC configs,
source action mappings, deliberately failing guard mutations and real-C replay
tests. The claim is **finite model verification with source alignment**, not an
unbounded proof of all C behavior or production readiness.

## What Is Checked

| Model                       | Finite scope                                                                             | Named properties                                                                                                                                                                     |
| --------------------------- | ---------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `projection/Projection.tla` | Two query keys, up to three field events, capacities 0/1/2, valid/invalid trailing input | Input validity before OK/FULL, no authorized output on failure, exact ordered duplicate occurrences, exact missing set, capacity/error priority                                      |
| `buddy/Buddy.tla`           | One serialized pool, two arenas, 4/8-unit arenas, 12-unit budget, two fresh generations  | Partition/alignment, no overlapping owners, live storage retained, stale-release rejection, live-byte accounting, capacity, gradual shrink, fitting-cache retention, no busy destroy |

Every selected property appears in the corresponding `.cfg`, not just in
`scope.json`. The scopes name assumptions, exclusions, source files and the
action-to-function mapping. A field event abstracts the byte scanner; this does
not prove UTF-8/SIMD equivalence or the entire JSON grammar. Buddy free lists are
modeled as sets rather than byte-level intrusive links.

The buddy replay uses a 16 KiB model unit. Model arena IDs are C arena IDs plus
one; model offsets scale to C leaf indices by 256, and model orders scale to C
orders by adding eight. This is a bounded slice of the C allocator's size range,
not a claim that its minimum block is 16 KiB.

Allocator calls are externally serialized. The trim model separates its target
update, internal reclamation and completion; other public operations cannot
interleave those private steps. No fairness, lock-free behavior or liveness
property is claimed.

## Mutation And C Replay

The proof must detect a broken transition:

| Guard removed                                    | Expected TLC failure          | Real C observation                                                                                                                          |
| ------------------------------------------------ | ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------- |
| Complete input validation after finding all keys | `ValidationBeforePublication` | `{"a":1,"b":2} false`, capacity zero: correct code returns INVALID_JSON, early-return mutant returns OUTPUT_FULL                            |
| Lease generation check                           | `NoStaleRelease`              | Release/reuse one coordinate, then retry old lease: correct code rejects it; mutant frees the new owner                                     |
| Live-arena reclamation guard                     | `LiveStorageExists`           | Live 16/64 KiB leases pin 64/128 KiB arenas: trim retains both; mutant reclaims live storage                                                |
| Fitting-cache retention guard                    | `FittingCacheRetained`        | Release the 64 KiB lease above: correct code retains the fitting 128 KiB arena; mutant discards it and undershoots the recent-demand target |

A fifth C-only regression recreates an arena at the same size and coordinate.
Correct code rejects the old lease; resetting the pool generation on arena
discard makes the stale lease resolve to, and release, the replacement owner.
This additional regression is not a TLC-generated trace.

These are synthetic fault insertions, not bugs observed in the submitted
implementation. `tests/test_formal_replay.c` executes the corresponding traces
through public C APIs. `replay_mutations.py` copies current sources into fresh
external directories, changes exactly one unique guard anchor, compiles each
copy and checks the specific observed result plus exit status. A crash, failed
compile or arbitrary nonzero exit is not accepted as a successful mutation
check. The original checkout is not changed.

`make test` executes the unmutated replay. A recorded Fil-C or Zig/LLVM replay
also keeps the original/mutant binary hashes, exact commands, source hashes and
mutation patches, so a receipt can be checked against the tree it names.

## Reproduce

Prerequisites: Java 17+, Graphviz `dot`, and Python 3.10+. TLC is the reference
checker (v1.7.4, SHA-256
`936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88`). Do not
replace the checker with a custom enumerator, and do not reinterpret an
incomplete or failed run as a pass.

Each model directory holds the model, its selected `.cfg` files and a `scope.json`
naming the assumptions, exclusions, source files and action-to-function mapping.
Run one config into a fresh output directory:

```sh
java -jar tla2tools.jar -config formal/projection/Projection.cfg \
  -deadlock -workers 1 formal/projection/Projection.tla -dump dot,json states
```

A **correct** config must exit 0 with an empty pending-state queue and a complete
matching state dump. Then run each mutation config the same way and expect exit 1
with the named invariant violation:

| Config                           | Expected failure              |
| -------------------------------- | ----------------------------- |
| `Projection-mutation.cfg`        | `ValidationBeforePublication` |
| `buddy/Buddy-stale-mutation.cfg` | `NoStaleRelease`              |
| `buddy/Buddy-trim-mutation.cfg`  | `LiveStorageExists`           |
| `buddy/Buddy-cache-mutation.cfg` | `FittingCacheRetained`        |

Rerun the correct configs after checking the mutations, so the failure is
attributed to the guard and not to the run.

The real-C half is self-contained and needs no JVM:

```sh
python3 formal/replay_mutations.py --cc /opt/fil/bin/filcc \
  --cflag=--filc-resource-dir=/opt/fil --out .tmp/replay-fil

python3 formal/replay_mutations.py --cc zig \
  --cflag=cc --cflag=-target --cflag=x86_64-linux-gnu --cflag=-mcpu=x86_64 \
  --cflag=-fsanitize=undefined --cflag=-fno-sanitize-recover=all \
  --out .tmp/replay-zig
```

## Evidence And Maintenance

A completed run leaves a bundle: model/config/scope snapshots, checker receipts,
raw logs, complete DOT/JSON graphs for passing runs, and partial graphs plus raw
counterexamples for failing mutations. Graphs exceeding 500 states are kept in
full; the [ASCII projections](statecharts.md) are explicit summaries of those
graphs, with stated grouping rules, omitted variables and full-state references.
They are a reading aid, never a substitute for the state valuations.

The models here are a **bounded** claim: finite scopes, named properties, and a
source mapping that a human can check. They do not prove all C behaviour, and the
buddy model abstracts free lists as sets rather than byte-level intrusive links.

Source hashes identify what was checked even when the recorded Git context
contains staged changes. A later commit binding must compare those hashes; never
relabel a historical receipt as a new run. Compiler instrumentation (Fil-C) and
the large-corpus exact-span oracle supply complementary evidence, and neither
extends the TLA claim to excluded behaviour.

When the implementation changes, compare every modeled action with its source
anchor and record whether it is in-sync, updated, a reproduced bug or blocked.
Update the model, bounds, mappings, mutations and C replay together when semantics
change, and retain a fresh evidence set. Never edit an old receipt to claim
new-source acceptance.
