------------------------------ MODULE Buddy ------------------------------
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS ArenaCount, CapacityLimit, MaxTokens, CheckGeneration, ProtectLive, PreserveCache
ArenaIds == 1..ArenaCount
Orders == 0..3
BaseArena == 4
ArenaSizes == {4, 8}
Pow2(order) == 2^order
Min(S) == CHOOSE x \in S: \A y \in S: x <= y
Largest(S) == CHOOSE x \in S: \A y \in S: x >= y
Max(a, b) == IF a >= b THEN a ELSE b
Block(a, offset, order) == [arena |-> a, offset |-> offset, order |-> order]
WithoutToken(b) == Block(b.arena, b.offset, b.order)
Atoms(b) == {[arena |-> b.arena, unit |-> u]:
             u \in b.offset..(b.offset + Pow2(b.order) - 1)}
BuddyOf(b) == Block(b.arena,
                   IF (b.offset \div Pow2(b.order)) % 2 = 0
                   THEN b.offset + Pow2(b.order) ELSE b.offset - Pow2(b.order),
                   b.order)
ParentOf(b) == Block(b.arena, b.offset - (b.offset % Pow2(b.order + 1)), b.order + 1)
Remainder(b, order) == {Block(b.arena, b.offset + Pow2(k), k):
                        k \in order..(b.order - 1)}

RECURSIVE Coalesce(_, _)
Coalesce(free_set, b) ==
    IF BuddyOf(b) \in free_set
    THEN Coalesce((free_set \ {b, BuddyOf(b)}) \cup {ParentOf(b)}, ParentOf(b))
    ELSE free_set

VARIABLES arena_capacity, free, live, issued, token, used, target, epoch_peak,
          previous_target, last, stale_freed, alive, next_size, reclaiming, fitting_cache_lost
vars == <<arena_capacity, free, live, issued, token, used, target, epoch_peak,
          previous_target, last, stale_freed, alive, next_size, reclaiming, fitting_cache_lost>>

ReservedAtoms == UNION {{[arena |-> a, unit |-> u]: u \in 0..(arena_capacity[a] - 1)}:
                         a \in ArenaIds}
FreeAtoms == UNION {Atoms(b): b \in free}
LiveAtoms == UNION {Atoms(b): b \in live}
Reserved == Cardinality(ReservedAtoms)
Empty(a) == ~\E b \in live: b.arena = a
Candidates(order) == {b \in free: b.order >= order}
ReclaimEligible(a) ==
    /\ arena_capacity[a] > 0
    /\ (~ProtectLive \/ Empty(a))
    /\ (~PreserveCache \/ arena_capacity[a] > target \/ Reserved - arena_capacity[a] >= target)

Init ==
    /\ arena_capacity = [a \in ArenaIds |-> 0]
    /\ free = {} /\ live = {} /\ issued = {}
    /\ token = 0 /\ used = 0
    /\ target = BaseArena /\ epoch_peak = 0 /\ previous_target = BaseArena
    /\ last = "init" /\ stale_freed = FALSE /\ alive = TRUE
    /\ next_size = BaseArena /\ reclaiming = FALSE
    /\ fitting_cache_lost = FALSE

Take(b, order) ==
    LET lease == [arena |-> b.arena, offset |-> b.offset, order |-> order, token |-> token + 1]
    IN /\ free' = (free \ {b}) \cup Remainder(b, order)
       /\ live' = live \cup {lease}
       /\ issued' = issued \cup {lease}
       /\ token' = token + 1
       /\ used' = used + Pow2(order)
       /\ epoch_peak' = Max(epoch_peak, used')
       /\ last' = "allocate"
       /\ UNCHANGED <<arena_capacity, target, previous_target, stale_freed, alive,
                      next_size, reclaiming, fitting_cache_lost>>

AllocateExisting ==
    /\ alive /\ ~reclaiming /\ token < MaxTokens
    /\ \E order \in Orders:
        \E b \in Candidates(order):
          /\ b.arena = Min({x.arena: x \in Candidates(order)})
          /\ b.order = Min({x.order: x \in {y \in Candidates(order): y.arena = b.arena}})
          /\ Take(b, order)

GrowAllocate ==
    /\ alive /\ ~reclaiming /\ token < MaxTokens
    /\ \E order \in Orders, a \in ArenaIds, capacity \in ArenaSizes:
        /\ Candidates(order) = {}
        /\ arena_capacity[a] = 0
        /\ a = Min({id \in ArenaIds: arena_capacity[id] = 0})
        /\ capacity >= Pow2(order)
        /\ Reserved + capacity <= CapacityLimit
        /\ capacity = Largest({c \in ArenaSizes:
                               c <= CapacityLimit - Reserved /\ c <= Max(next_size, Pow2(order))})
        /\ LET root_order == IF capacity = 4 THEN 2 ELSE 3
               root == Block(a, 0, root_order)
               lease == [arena |-> a, offset |-> 0, order |-> order, token |-> token + 1]
           IN /\ arena_capacity' = [arena_capacity EXCEPT ![a] = capacity]
              /\ free' = free \cup Remainder(root, order)
              /\ live' = live \cup {lease}
              /\ issued' = issued \cup {lease}
              /\ token' = token + 1
              /\ used' = used + Pow2(order)
              /\ epoch_peak' = Max(epoch_peak, used')
              /\ next_size' = capacity * 2
              /\ last' = "grow-allocate"
              /\ UNCHANGED <<target, previous_target, stale_freed, alive, reclaiming,
                             fitting_cache_lost>>

Release ==
    /\ alive /\ ~reclaiming
    /\ \E old \in issued, current \in live:
        /\ old.arena = current.arena /\ old.offset = current.offset
        /\ old.order = current.order
        /\ (~CheckGeneration \/ old.token = current.token)
        /\ live' = live \ {current}
        /\ free' = Coalesce(free \cup {WithoutToken(current)}, WithoutToken(current))
        /\ used' = used - Pow2(current.order)
        /\ stale_freed' = (stale_freed \/ (old.token # current.token))
        /\ last' = "release"
        /\ UNCHANGED <<arena_capacity, issued, token, target, epoch_peak, previous_target,
                       alive, next_size, reclaiming, fitting_cache_lost>>

Trim ==
    /\ alive /\ ~reclaiming
    /\ LET rounded == Min({n \in {4, 8, 16}: n >= epoch_peak})
           desired == IF rounded > CapacityLimit THEN CapacityLimit ELSE rounded
       IN target' = Max(desired, target \div 2)
    /\ previous_target' = target
    /\ epoch_peak' = used
    /\ next_size' = Largest({n \in ArenaSizes: n <= target'})
    /\ reclaiming' = TRUE
    /\ last' = "trim"
    /\ UNCHANGED <<arena_capacity, free, live, issued, token, used, stale_freed, alive,
                   fitting_cache_lost>>

Reclaim ==
    /\ alive /\ reclaiming
    /\ \E a \in ArenaIds:
        /\ ReclaimEligible(a)
        /\ Reserved > target
        /\ \A other \in ArenaIds:
             ReclaimEligible(other) => arena_capacity[a] >= arena_capacity[other]
        /\ a = Min({id \in ArenaIds:
                     ReclaimEligible(id) /\ arena_capacity[id] = arena_capacity[a]})
        /\ arena_capacity' = [arena_capacity EXCEPT ![a] = 0]
        /\ free' = {b \in free: b.arena # a}
        /\ fitting_cache_lost' = (fitting_cache_lost \/
             (arena_capacity[a] <= target /\ Reserved - arena_capacity[a] < target))
        /\ last' = "reclaim"
        /\ UNCHANGED <<live, issued, token, used, target, epoch_peak, previous_target,
                       stale_freed, alive, next_size, reclaiming>>

FinishTrim ==
    /\ alive /\ reclaiming
    /\ Reserved <= target \/ ~\E a \in ArenaIds: ReclaimEligible(a)
    /\ reclaiming' = FALSE
    /\ last' = "finish-trim"
    /\ UNCHANGED <<arena_capacity, free, live, issued, token, used, target, epoch_peak,
                   previous_target, stale_freed, alive, next_size, fitting_cache_lost>>

Destroy ==
    /\ alive /\ ~reclaiming /\ live = {}
    /\ arena_capacity' = [a \in ArenaIds |-> 0]
    /\ free' = {} /\ alive' = FALSE /\ last' = "destroy"
    /\ UNCHANGED <<live, issued, token, used, target, epoch_peak, previous_target, stale_freed,
                   next_size, reclaiming, fitting_cache_lost>>

Done == ~alive /\ UNCHANGED vars
Next == AllocateExisting \/ GrowAllocate \/ Release \/ Trim \/ Reclaim \/ FinishTrim \/ Destroy \/ Done
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ arena_capacity \in [ArenaIds -> ({0} \cup ArenaSizes)]
    /\ free \subseteq [arena: ArenaIds, offset: 0..7, order: Orders]
    /\ live \subseteq issued
    /\ issued \subseteq [arena: ArenaIds, offset: 0..7, order: Orders, token: 1..MaxTokens]
    /\ token \in 0..MaxTokens /\ used \in 0..CapacityLimit
    /\ epoch_peak \in 0..CapacityLimit
    /\ target \in BaseArena..CapacityLimit /\ previous_target \in BaseArena..CapacityLimit
    /\ stale_freed \in BOOLEAN /\ alive \in BOOLEAN
    /\ next_size \in {4, 8, 16} /\ reclaiming \in BOOLEAN
    /\ fitting_cache_lost \in BOOLEAN

LiveStorageExists == \A b \in live: Atoms(b) \subseteq ReservedAtoms
NoStaleRelease == ~stale_freed
NoOverlap ==
    /\ \A a, b \in live: a # b => Atoms(a) \cap Atoms(b) = {}
    /\ \A a, b \in free: a # b => Atoms(a) \cap Atoms(b) = {}
    /\ FreeAtoms \cap LiveAtoms = {}
ExactPartition == FreeAtoms \cup LiveAtoms = ReservedAtoms
AlignedBlocks == \A b \in free \cup live: b.offset % Pow2(b.order) = 0
LiveAccounting == used = Cardinality(LiveAtoms)
CapacityBounded == Reserved <= CapacityLimit
UniqueTokens == \A a, b \in issued: a.token = b.token => a = b
PeakCoversLive == epoch_peak >= used
GradualShrink == last = "trim" => target >= previous_target \div 2
NoBusyDestroy == ~alive => live = {}
FittingCacheRetained == ~fitting_cache_lost
=============================================================================
