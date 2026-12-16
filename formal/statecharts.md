# Checked Graph ASCII Projections

Generated from complete good-model graph.json files. This is an existential
quotient, not a full statechart or proof that grouped paths compose.
Projection groups by status only; all other variables are omitted.
Buddy groups by alive, reclaiming and used > 0; all other variables and the
exact used count are omitted. IDs below reference full valuations in the
corresponding evidence-20261127/*-good/graph.json.gz, which preserves every
state ID, fingerprint, initial marker and action edge. Edge counts below
count exported graph edges, not independent executions or action coverage.

## Projection

Graph SHA-256: `c2ef43d8ea2d93fdab38c066a150ec4fb737e0879e39844abef8aeb85db98b0e`

3576 full states; 3576 exported edges.

```text
[Full] states=114, initial=0, example=S1879
[Invalid] states=681, initial=0, example=S936
[OK] states=141, initial=0, example=S937
[Scanning] states=2640, initial=936, example=S0

[Full] --Done (114)--> [Full]
[Invalid] --Done (681)--> [Invalid]
[OK] --Done (141)--> [OK]
[Scanning] --Finish (114)--> [Full]
[Scanning] --Finish (255)--> [Invalid]
[Scanning] --Finish (141)--> [OK]
[Scanning] --RejectField (426)--> [Invalid]
[Scanning] --Scan (1704)--> [Scanning]
```

## Buddy

Graph SHA-256: `9d0a95af1fde68a5a3ea73b291ac0603745a27bac84a70a7cb44ddd8d9f15634`

1648 full states; 2667 exported edges.

```text
[Destroyed] states=335, initial=0, example=S6
[ReadyEmpty] states=420, initial=1, example=S0
[ReadyLive] states=425, initial=0, example=S1
[TrimmingEmpty] states=217, initial=0, example=S5
[TrimmingLive] states=251, initial=0, example=S12

[Destroyed] --Done (335)--> [Destroyed]
[ReadyEmpty] --AllocateExisting (47)--> [ReadyLive]
[ReadyEmpty] --Destroy (420)--> [Destroyed]
[ReadyEmpty] --GrowAllocate (25)--> [ReadyLive]
[ReadyEmpty] --Trim (420)--> [TrimmingEmpty]
[ReadyLive] --AllocateExisting (8)--> [ReadyLive]
[ReadyLive] --GrowAllocate (25)--> [ReadyLive]
[ReadyLive] --Release (356)--> [ReadyEmpty]
[ReadyLive] --Release (138)--> [ReadyLive]
[ReadyLive] --Trim (425)--> [TrimmingLive]
[TrimmingEmpty] --FinishTrim (158)--> [ReadyEmpty]
[TrimmingEmpty] --Reclaim (59)--> [TrimmingEmpty]
[TrimmingLive] --FinishTrim (211)--> [ReadyLive]
[TrimmingLive] --Reclaim (40)--> [TrimmingLive]
```
