---
id: "0001"
title: "One build, Fil-C development, Zig release"
status: done
priority: P1
area: [build, tooling, policy]
created: 2026-12-16
updated: 2026-12-16
target_gain: "One implementation to reason about, one toolchain to trust per phase, and a durable place for design decisions"
compat: "None carried. The library is pre-1.0 and keeps exactly one build path and one projection implementation."
---

## Summary

`jparser` was extracted from a larger C/C++ monorepo where it was built by the
parent's CMake graph and validated by parent-owned scripts. A library that lives
in two build systems is two products: the CMake target and the Make target drift,
and a consumer can no longer answer which sources and flags produced a given
archive.

This note records the shape the standalone repository keeps:

| Concern          | Decision                                                                            |
| ---------------- | ----------------------------------------------------------------------------------- |
| Build system     | One `Makefile`. No CMake, no generated second graph.                                |
| Implementation   | One projection path. No compile-time alternative kept "for compatibility".          |
| Correctness gate | Fil-C (`make test-filc`): capability-checked memory, so a bad access panics.        |
| Release artifact | Zig's bundled Clang/LLVM (`make release`), `-ffile-prefix-map` strips the work dir. |
| Host compiler    | A fast edit loop only; it is not an acceptance oracle.                              |
| Design record    | `feedback/NNNN-slug.md`, this module, one file per durable decision.                |

The rule behind "one implementation" is not stylistic. A second path that is
kept alive for compatibility is a path nobody measures, and an unmeasured path
is where the next defect hides. A feature that is worth having is worth having
once; a feature that is not worth keeping is deleted, and the measurement that
killed it is recorded in `feedback/`.

## Architecture / Flow

```text
+----------------------+        +----------------------+        +----------------------+
| edit loop            |        | correctness gate     |        | release artifact     |
| host cc, -O2         |        | Fil-C                |        | Zig bundled Clang    |
+----------+-----------+        +----------+-----------+        +----------+-----------+
           |                               |                               |
           | fast, untrusted              | capability-checked            | shipped bytes
           v                               v                               v
+----------------------+        +----------------------+        +----------------------+
| build/jparser_test   |        | build/filc/*         |        | dist/.../libjparser  |
+----------+-----------+        +----------+-----------+        +----------+-----------+
           |                               |                               |
           +---------------+---------------+-------------------------------+
                                           |
                                           v
                              +----------------------------+
                              | feedback/NNNN-slug.md      |
                              | decision + evidence        |
                              +----------------------------+
```

Two properties are load-bearing:

- **The gates do not share a code path with the thing they check.** The oracle
  is CPython's `json` module with duplicate-preserving object pairs and
  syntax-only numbers, not a second C parser written by the same author from the
  same misunderstanding.
- **A gate that cannot run says so.** `lint-docs` exits non-zero when `md-lint`
  is missing instead of skipping silently; a skipped gate that looks like a pass
  is worse than no gate.

## Code targets

| Path                     | Role                                                             |
| ------------------------ | ---------------------------------------------------------------- |
| `Makefile`               | the only build graph: library, tests, bench, release, lint gates |
| `scripts/pgo-profile.sh` | profile-guided layout, valid only for the Clang that built it    |
| `.githooks/pre-commit`   | `scripts/check-public-tree.py`, the public-tree privacy gate     |
| `tests/differential.py`  | the independent CPython oracle                                   |
| `bench/`                 | the pinned simdjson comparison, off the library's critical path  |

## Verification gates

| Gate               | Command            | What it proves                                              |
| ------------------ | ------------------ | ----------------------------------------------------------- |
| contract + oracles | `make test`        | spans, ordering, missing mask against CPython               |
| scalar control     | `make test-scalar` | the compile-time vector path is not load-bearing for output |
| memory safety      | `make test-asan`   | leaks on error paths, out-of-bounds on damaged input        |
| capability safety  | `make test-filc`   | the same suite under Fil-C                                  |
| bench self-tests   | `make test-bench`  | harness contract: batching, capacity release, refusal       |
| public tree        | `make lint-public` | no personal or deployment identifier in tracked files       |
| document layout    | `make lint-docs`   | tables and declared ASCII graphs are aligned                |

## Decision log

| Date       | Decision                                                                                                                                                                                          |
| ---------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 2026-12-16 | Extracted to a standalone public repository; the parent keeps a git submodule pin, not a copy of the tree.                                                                                        |
| 2026-12-16 | Dropped the parent CMake target instead of maintaining both build systems. A passing CMake build would no longer say anything about the shipped archive.                                          |
| 2026-12-16 | Adopted `feedback/` as the durable design record, per the family convention; commit messages describe the change, notes record the reasoning.                                                     |
| 2026-12-16 | The simdjson comparison archive is fetched by digest-pinned URL in `vendor/`, not inherited from a parent tree: a bench that only builds inside one monorepo is not reproducible for anyone else. |
