# Adaptive Buddy Allocation

`jparser_alloc.h` provides an explicitly owned, reusable buddy pool. It is
separate from the allocation-free projection operation: use it for query plans
and caller-owned input/work buffers without inserting allocation into parsing.
The streaming test transport uses it for its plan and every input record.

## Mechanism

```text
+-----------------------------------------------+
| allocator request: size -> buddy order        |
+-----------------------------------------------+
                        |
                        v
+-----------------------------------------------+
| free-list lookup by buddy order               |
| (availability bitmap per order)               |
+-----------------------------------------------+
                        |
                        v
+-----------------------------------------------+
| placement: split a larger free block, or grow |
| a backing arena first and then split          |
+-----------------------------------------------+
                        |
                        v
+-----------------------------------------------+
| generation-tagged lease returned to caller    |
+-----------------------------------------------+
                        |
                        v
+-----------------------------------------------+
| release: merge free buddies only; trim empty  |
| arenas at batch-boundary checkpoints          |
+-----------------------------------------------+
```

Allocation uses per-order free lists and a 64-bit arena-availability index.
Splitting always keeps the left block and puts each right buddy on its free
list. Release merges only a free buddy of the same order. Free-list links use
released block storage; live data has no intrusive header.

On a miss, backing arenas grow geometrically from 64 KiB, with a larger first
arena when a request requires it. At `jparser_allocator_trim`, the cache target
tracks the previous interval's peak live capacity, rounded to a power of two
and limited by the pool budget. A falling target changes by at most one half
per checkpoint. The target is soft: trim selects the largest eligible empty
arena whose removal leaves reserved capacity at least equal to the target,
or whose own capacity exceeds the target. If neither holds, trim retains the
fitting arena as cache slack. Live arenas never move or disappear. There is no
timer: call the checkpoint at an application batch/idle boundary.

For example, a small retained plan can pin a 64 KiB arena while repeated
64 KiB input batches use a second, 128 KiB arena. The 128 KiB target retains
both arenas (192 KiB reserved), avoiding backing-allocation churn at every
checkpoint. A later idle interval lowers the target to 64 KiB and reclaims
the now-oversized 128 KiB arena. With eligible idle arenas exhausted, any
above-target cache slack is smaller than a retained fitting arena; pinned
live arenas can keep reserved capacity above the target independently.

This is demand-driven growth and hysteretic cache shrinkage, not a claim of
optimal prediction or compaction. A small live block can pin a larger arena.
Growth may evict cached empty arenas under capacity/slot pressure. Exhaustion
does not invalidate existing live leases. The payload capacity budget remains
hard even when trim retains cache slack. If backing allocation fails after
idle eviction, reserved counters reflect that eviction, existing live leases
remain intact, and the failed acquire or plan creation publishes no output.

## Ownership

One pool has one serialized owner, normally one ingestion worker. There is no
global pool, mutex or reference count. Sharing an allocator concurrently needs
external serialization. Immutable completed plans can still be projected from
other threads while their lifetime is retained.

`JparserBlock` is a lease, not another owning pointer. Copying it does not create
a second allocation. Its owner, arena, leaf, capacity and monotonically
increasing generation are checked before data access/release. Retrying an old
lease while the pool lives cannot free a newer allocation at the same position.
The pool-wide generation survives arena reclamation and recreation, including
equal-capacity reuse of the same arena/leaf. Generation exhaustion refuses
another acquire instead of wrapping.

Successful release clears the supplied lease. Returned data pointers become
invalid at release; do not use them afterward. This is a logical suballocation
contract: Fil-C can check backing-allocation bounds, but cannot automatically
detect every use of a released sub-block retained in the pool.

Plans created with `jparser_plan_create_in` hold a lease until
`jparser_plan_destroy`. Allocator destruction returns `JP_BUSY` without freeing
anything while a lease remains live. After successful destruction, the pool
pointer and all old leases are invalid.

## Example

```c
JparserAllocator *pool = NULL;
JparserPlan *plan = NULL;
JparserBlock input_block = {0};
const JparserKey keys[] = {{(const unsigned char *)"time", 4}};

if (jparser_allocator_create(32u * 1024 * 1024, &pool) != JP_OK)
    return 1;
if (jparser_plan_create_in(pool, keys, 1, &plan) != JP_OK)
    return 1;
if (jparser_allocator_acquire(pool, payload_length, &input_block) != JP_OK)
    return 1;
unsigned char *input = jparser_allocator_data(pool, &input_block);
memcpy(input, payload, payload_length);
JparserHit hits[8];
JparserResult result = jparser_project(plan, input, payload_length, hits, 8);
/* Consume successful borrowed spans before releasing input_block. */
jparser_allocator_release(pool, &input_block);
jparser_allocator_trim(pool);
jparser_plan_destroy(plan);
return jparser_allocator_destroy(pool) == JP_OK ? 0 : 1;
```

The example omits full application cleanup and OUTPUT_FULL retry policy.
The ordinary `jparser_plan_create` remains a standalone single-allocation API;
it does not implicitly create a shared allocator.

## Bounds And Counters

- Minimum block: 64 bytes; returned storage is 64-byte aligned.
- Minimum backing arena: 64 KiB; maximum individual block: 16 MiB.
- At most 64 arenas and at most 1 GiB configured payload capacity.
- The explicit `capacity_limit` bounds payload capacity, not total process RSS.
- Metadata uses one generation and one tag per 64-byte leaf, plus pool control
  data. `reserved_system_bytes` records requested backing and pool-control
  bytes; libc overhead and Fil-C instrumentation are not included.
- `live_bytes` counts rounded block capacity, not requested content bytes.
- `backing_allocations` counts successful arena `aligned_alloc` calls, not the
  pool's initial allocation and not kernel syscalls.
- `backing_releases`, `reused_allocations`, `splits`, `merges` and peak live
  capacity make reuse and reclamation observable without claiming throughput.

## Verification Boundaries

`tests/test_allocator.c` exercises split/coalesce, nonadjacent fragmentation,
stale and foreign leases, live-safe shrinkage, slot reclamation, pool-backed
plans, limits and 12,000 deterministic mixed lifetimes with retained-data checks.
Focused regressions cover steady input batches with a retained plan, largest
eligible trim selection, equal-capacity arena recreation, in-range interior
leaves, and non-power-of-two budget clamping/regrowth. The separate CMake
`jparser_allocator_oom` test recompiles the same sources with a test-only
`aligned_alloc` override, forcing backing failure after idle eviction for
both buffer acquisition and plan creation while another plan and buffer live.
It checks cleared outputs, live data/projection, accounting, busy destruction
and recovery. No allocator failure hooks enter the production library.
The two model directories under `formal/` cover projection publication and
buddy ownership/partition invariants. Their `scope.json` files state the finite
bounds, source action mappings and exclusions. Buddy models the soft trim target
and checks `FittingCacheRetained`; its guard mutation rejects the old policy.
OOM and growth-time eviction remain outside the finite model. Full 64-arena
bitmap/slot exhaustion is not covered by these bounded tests or the two-arena
model; a production-size stress case can require roughly 1 GiB of payload plus
metadata and instrumentation.

Allocator mechanism tests do not establish a speedup over libc, simdjson, or
the production decoder. A paired throughput comparison must use the same
input-buffer lifetime, copy policy, concurrency and validation work.
