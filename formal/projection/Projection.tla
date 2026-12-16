--------------------------- MODULE Projection ---------------------------
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS MaxFields, EarlyReturn
Keys == {1, 2}
Fields == Keys \cup {0, 3, 4}
Inputs == UNION {[1..n -> Fields] : n \in 0..MaxFields}

VARIABLES input, capacity, tailOK, cursor, staged, seen, status, published, missing
vars == <<input, capacity, tailOK, cursor, staged, seen, status, published, missing>>

Expected == SelectSeq([i \in 1..Len(input) |-> i], LAMBDA i: input[i] \in Keys)
ValidInput == tailOK /\ \A i \in 1..Len(input): input[i] # 4
ExpectedKeys == {input[i] : i \in {j \in 1..Len(input): input[j] \in Keys}}

Init ==
    /\ input \in Inputs
    /\ capacity \in 0..2
    /\ tailOK \in BOOLEAN
    /\ cursor = 1
    /\ staged = <<>>
    /\ seen = {}
    /\ status = "Scanning"
    /\ published = <<>>
    /\ missing = {}

Scan ==
    /\ status = "Scanning"
    /\ cursor <= Len(input)
    /\ input[cursor] # 4
    /\ staged' = IF input[cursor] \in Keys THEN Append(staged, cursor) ELSE staged
    /\ seen' = IF input[cursor] \in Keys THEN seen \cup {input[cursor]} ELSE seen
    /\ cursor' = cursor + 1
    /\ UNCHANGED <<input, capacity, tailOK, status, published, missing>>

RejectField ==
    /\ status = "Scanning"
    /\ cursor <= Len(input)
    /\ input[cursor] = 4
    /\ status' = "Invalid"
    /\ UNCHANGED <<input, capacity, tailOK, cursor, staged, seen, published, missing>>

Finish ==
    /\ status = "Scanning"
    /\ cursor = Len(input) + 1
    /\ status' = IF ~tailOK THEN "Invalid"
                  ELSE IF Len(staged) > capacity THEN "Full" ELSE "OK"
    /\ published' = IF tailOK /\ Len(staged) <= capacity THEN staged ELSE <<>>
    /\ missing' = IF tailOK /\ Len(staged) <= capacity THEN Keys \ seen ELSE {}
    /\ UNCHANGED <<input, capacity, tailOK, cursor, staged, seen>>

PrematureReturn ==
    /\ EarlyReturn
    /\ status = "Scanning"
    /\ seen = Keys
    /\ status' = IF Len(staged) > capacity THEN "Full" ELSE "OK"
    /\ published' = IF Len(staged) <= capacity THEN staged ELSE <<>>
    /\ missing' = {}
    /\ UNCHANGED <<input, capacity, tailOK, cursor, staged, seen>>

Done == status # "Scanning" /\ UNCHANGED vars
Next == Scan \/ RejectField \/ Finish \/ PrematureReturn \/ Done
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ input \in Inputs /\ capacity \in 0..2 /\ tailOK \in BOOLEAN
    /\ cursor \in 1..(Len(input) + 1)
    /\ staged \in Seq(1..Len(input)) /\ published \in Seq(1..Len(input))
    /\ seen \subseteq Keys /\ missing \subseteq Keys
    /\ status \in {"Scanning", "Invalid", "Full", "OK"}

ValidationBeforePublication ==
    status \in {"OK", "Full"} => ValidInput
FailurePublishesNothing == status # "OK" => published = <<>>
ExactOrderedOccurrences == status = "OK" => published = Expected
ExactMissingKeys == status = "OK" => missing = Keys \ ExpectedKeys
OutputWithinCapacity == status = "OK" => Len(published) <= capacity
CapacityAfterValidation == status = "Full" => (ValidInput /\ Len(staged) > capacity)
=============================================================================
