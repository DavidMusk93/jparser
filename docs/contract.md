# jparser contract

`jparser` validates a complete JSON document whose root is an object and returns
the **original bytes** of selected top-level members. It builds no DOM, allocates
nothing during projection, and never modifies or owns the input.

```text
+-----------------------------+
| input bytes (borrowed)      |
| complete document, no NUL   |
+--------------+--------------+
               |
               v
+-----------------------------+
| full validation             |
| grammar + string Unicode    |
| every unselected value too  |
+--------------+--------------+
               |
               v
+-----------------------------+
| root-depth key match        |
| anchored trie, no scan of   |
| nested keys or string data  |
+--------------+--------------+
               |
               v
+-----------------------------+
| hits: key_id, kind,         |
| offset, length  (borrowed)  |
| + missing_mask, monotone    |
+-----------------------------+
```

## Keys

| Rule                | Contract                                       |
| ------------------- | ---------------------------------------------- |
| Comparison          | Case sensitive, on decoded UTF-8 query keys    |
| Count               | Up to 64 distinct query names                  |
| Total name bytes    | 4096 across the plan                           |
| Duplicates          | Rejected at plan creation                      |
| Embedded NUL, empty | Supported                                      |
| Depth               | 128 container levels including the root object |

## Hits

| Rule            | Contract                                                                      |
| --------------- | ----------------------------------------------------------------------------- |
| Order           | Every matching top-level occurrence, in input order                           |
| Duplicate keys  | Preserved: an input object may repeat a key and both are returned             |
| Non-matches     | Nested same-name keys and key-like string content are not matches             |
| Span content    | Includes quotes or container delimiters, excludes surrounding whitespace      |
| Missing vs null | Distinct: `missing_mask`, `JP_NULL` and `JP_STRING` (empty) are three answers |
| Numbers         | Syntax-checked only, never converted or range-limited                         |
| Encoding        | Byte offsets into the original input                                          |

The last two are the ones a caller most often gets wrong. `1e9999` is accepted
here and rejected by a machine-number parser; neither is wrong, they are
different contracts. A caller that needs a typed column value converts the span
itself and decides what overflow means.

## Buffers and ownership

| Rule           | Contract                                                                          |
| -------------- | --------------------------------------------------------------------------------- |
| Padding        | None required; input is never read past `length`                                  |
| NUL terminator | Not required                                                                      |
| Input mutation | Never                                                                             |
| Aliasing       | Input and hit storage must be valid, non-overlapping spans                        |
| Lifetime       | Input must stay alive while returned offsets are used                             |
| `NULL`         | Allowed only as `NULL` input with zero length, and `NULL` hits with zero capacity |
| Plan reuse     | Plans are immutable after creation and shareable across calls and threads         |

## Failure semantics

| Rule             | Contract                                                                   |
| ---------------- | -------------------------------------------------------------------------- |
| Success          | Only `JP_OK` makes hits, `missing_mask` and `monotone` valid               |
| Output exhausted | `JP_OUTPUT_FULL` reports `required_capacity` **after** complete validation |
| Partial results  | Every failure has `match_count == 0`; discard any partial hits             |
| Error precedence | A syntax error outranks output exhaustion                                  |
| Error offsets    | Zero-based bytes into the input, and may equal the input length            |

`required_capacity` after a complete validation is a deliberate choice: a caller
that retries does not have to re-detect a syntax error on the retry, and a
malformed document never causes a retry loop.

## Diagnostics

`monotone` is true when this document's matched query IDs were nondecreasing. It
is a diagnostic about the input, **not** permission to skip a later field or stop
validating: a producer that emits keys in plan order is a hint, not a guarantee,
and a parser that trusts it will silently drop the late duplicate.

## What is deliberately absent

| Not done                   | Why                                                                        |
| -------------------------- | -------------------------------------------------------------------------- |
| DOM construction           | The caller wants spans, not a tree; a tree would copy and re-encode        |
| Unescaping selected values | The span is the bytes; decoding is the caller's policy                     |
| Type coercion              | A typed conversion needs domain rules (overflow, precision) this layer has |
| Name lowercasing           | Not every JSON producer is case-insensitive; guessing loses data           |
| First-successful-write     | Duplicates carry information; silently collapsing them does not            |
| Input ownership            | Zero-copy is the point; the caller decides the lifetime                    |
