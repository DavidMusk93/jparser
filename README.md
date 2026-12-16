# jparser

Validated raw-span JSON projection — pure C11, zero dependencies, no DOM.

`jparser` reads a complete JSON document, validates all of it (including the
parts nobody asked for), and returns the **original bytes** of selected top-level
members as borrowed spans. It does not build a tree, does not copy payload, and
does not allocate while parsing. What a caller gets back is where the data
already is.

```text
+-----------------------------+
| complete JSON document      |
| (borrowed, unmodified)      |
+--------------+--------------+
               |
               v
+-----------------------------+        +-----------------------------+
| bounded string / UTF-8 scan |        | query plan (immutable)      |
| + number / literal grammar  |<------>| anchored shared-prefix trie |
| + full unselected-value     |        | up to 64 names              |
|   validation                |        +-----------------------------+
+--------------+--------------+
               |
               v
+-----------------------------+
| root-depth key lookup only  |
| (never nested keys, never   |
|  inside string values)      |
+--------------+--------------+
               |
               v
+-----------------------------+
| borrowed spans + missing    |
| mask + order diagnostic     |
+-----------------------------+
```

Highlights:

- **Validation is not optional.** Malformed input anywhere, including inside
  unselected values and after the last selected member, fails the call. There is
  no "skip the rest" mode, because a producer that trusts an unchecked tail is
  the classic way malformed data reaches storage.
- **Exact spans, not decoded values.** Numbers are syntax-checked, not converted
  and not range-limited. A caller with an integer column decides what `1e9999`
  means; this layer does not invent an answer.
- **Duplicate keys survive.** Every matching top-level occurrence is returned in
  input order, so first-successful-write policies stay the caller's decision.
- **Zero allocation while parsing** and no required padding or NUL terminator.
  SIMD loads are bounded by the supplied length, so an exact-size buffer is a
  supported input, not a crash waiting to happen.
- **Vector scanning with a scalar control.** AVX2 when compiled for it, SSE2 on
  baseline x86-64, scalar elsewhere, selected at compile time with no runtime
  dispatch. `-DJP_FORCE_SCALAR` builds the control so a number can be split from
  the vector path instead of assumed.
- **A buddy allocator for reuse.** `jparser_plan_create_in` takes its storage
  from a leased pool that reuses input and work buffers across calls; see
  [ALLOCATOR.md](ALLOCATOR.md).

The full behavioural contract — keys, hits, buffers, failure precedence, and what
this layer deliberately refuses to do — is in [docs/contract.md](docs/contract.md).

## Quick start

```c
#include "jparser.h"
#include <stdio.h>
#include <string.h>

int main(void) {
    const JparserKey keys[] = {
        {(const unsigned char *)"time", 4},
        {(const unsigned char *)"event_key", 9}
    };
    JparserPlan *plan = NULL;
    if (jparser_plan_create(keys, 2, &plan) != JP_OK) return 1;
    const char input[] = "{\"time\":123,\"nested\":{\"event_key\":\"ignore\"}}";
    JparserHit hits[2];
    JparserResult result = jparser_project(plan, input, strlen(input), hits, 2);
    if (result.status == JP_OK) {
        for (size_t i = 0; i < result.match_count; ++i)
            fwrite(input + hits[i].offset, 1, hits[i].length, stdout);
    }
    jparser_plan_destroy(plan);
    return result.status == JP_OK ? 0 : 1;
}
```

```bash
make                      # static + shared library, tests, stream transport
make test                 # contract, matcher, allocator, oracles, differential
make test-scalar          # the same suite against the scalar control build
make test-asan            # leaks and out-of-bounds on error paths
make test-filc            # the same suite under Fil-C
make test-bench           # the comparison harness' own contract tests
```

The library itself has no dependency beyond libc and C11. The comparison harness
in `bench/` needs a C++17 compiler because the reference implementation is C++;
it is built on demand and never touches the library's critical path.

## Mechanism

```text
query names --> length filter + anchored shared-prefix trie (one owned slab)
                                      |
JSON --> bounded string/UTF-8 scan --> key lookup at root depth only
         + number/literal/container grammar      |
         + full unselected-value validation     v
                                         borrowed value spans
                                      + final missing-key mask
```

The key boundary is already known to the JSON scanner, so an anchored trie can
reject a non-matching prefix without Aho-Corasick failure transitions and without
ever scanning a string *value* as a possible key. That is the whole trick, and it
is why the top-level-only restriction is a feature rather than a limitation: a
projection that has to descend is a different product with a different cost model.

Plain string runs use AVX2 when the translation unit is built for it, SSE2 on
baseline x86-64, and scalar elsewhere. This is not a complete SIMD stage-1
structural indexer; the strings are where the vector width pays, not the grammar.

### Why order is not trusted

A producer that emits keys in a stable order is a hint, not a guarantee. In a
131,072-row, 3.7 GB historical ingestion corpus, one row carried `event_key`
before `room_id` while another carried the reverse, so no single global key order
excludes anything. Order-specific acceleration is therefore off, and the
`monotone` diagnostic is reported rather than acted on. A checked speculative path
that can never discard a late occurrence would be acceptable; trusting the hint
would not.

### Allocator

The standalone plan constructor performs one `calloc`. `jparser_plan_create_in`
leases storage from the [adaptive buddy allocator](ALLOCATOR.md), which
splits/coalesces blocks, reuses input and work buffers, grows on demand, and
shrinks empty backing arenas at batch-boundary checkpoints. Parsing itself still
performs zero allocations and uses a depth-bounded recursive stack. Plan bounds
therefore do not scale with document size.

## Comparison with simdjson

`bench/` compares this library against a pinned simdjson 3.9.3 doing **complete
DOM validation followed by one sequential On-Demand pass** for the same raw
spans. That is a deliberately strong reference: it is not DOM-only projection and
not unchecked On-Demand, so a win here is a win against *that* contract, not
against every way simdjson can be used.

Two corpora are measured, and both are reported:

| Corpus                 | Shape                                           | Report                                 |
| ---------------------- | ----------------------------------------------- | -------------------------------------- |
| TPC-H `lineitem`, SF1  | 6,001,215 rows, 2.03 GiB of JSONL, 16 columns   | [docs/benchmark.md](docs/benchmark.md) |
| Production-shaped rows | high-cardinality ingestion records with escapes | [docs/benchmark.md](docs/benchmark.md) |

How to reproduce, including the corpus generator commands and the admission
rules, is in [bench/tpch/README.md](bench/tpch/README.md) and
[bench/README.md](bench/README.md). Admission is a floor, not a courtesy: the
harness refuses a corpus below 500 MiB of actual payload, because a small fixture
measures cache residency rather than parsing.

## Verification gates

| Gate               | Command            | What it proves                                                       |
| ------------------ | ------------------ | -------------------------------------------------------------------- |
| contract           | `make test`        | spans, duplicate order, missing mask, depth/capacity/query bounds    |
| independent oracle | `make test`        | exact spans against CPython `json` with duplicate-preserving objects |
| scalar control     | `make test-scalar` | the vector path changes speed, not output                            |
| sanitizers         | `make test-asan`   | leaks and bounds on damaged input and error paths                    |
| capability safety  | `make test-filc`   | the same suite under Fil-C                                           |
| harness contract   | `make test-bench`  | batch limits, capacity release, refusal of tiny corpora              |
| public tree        | `make lint-public` | no personal or deployment identifier in tracked files                |
| document layout    | `make lint-docs`   | tables and declared ASCII graphs are aligned                         |
| bounded formal     | see `formal/`      | TLA+/TLC models plus real-C replay of the checked mutations          |

Correctness gates are not performance evidence, and a performance result is not a
correctness result. This repository keeps them in separate columns on purpose.

## Family and conventions

Same shape as the other members of the family: one immutable artifact, a reader
with no hot-path allocation, gates that fail loudly, and numbered design notes in
[`feedback/`](feedback/README.md) instead of decision-shaped commit messages.

Development correctness runs under Fil-C; release artifacts are built by Zig's
bundled Clang/LLVM. The host compiler is a fast edit loop, not an oracle. See
[feedback/0001](feedback/0001-single-build-and-feedback.md).

## License

MIT. No code was taken from the projects this design references
([buddy-system](https://github.com/DavidMusk93/buddy-system),
[aho_corasick](https://github.com/DavidMusk93/aho_corasick)); their allocation and
multi-pattern *ideas* informed this implementation, and neither their source nor
their licensing has been reviewed for copying.
