# FlowSim Routing Policies

FlowSim routing is selected with `FLOWSIM_ROUTING_POLICY`.

| Policy | Granularity | Behavior |
| --- | --- | --- |
| `legacy` | endpoint pair | Keeps the original fixed route behavior. |
| `candidate` | flow | Enumerates a bounded pool of equal-cost shortest paths and hashes each flow to one path. |
| `ns3_per_hop` | flow | Replays the existing NS-3-style tuple hash at every hop. |
| `ecmp` | flow | Uses per-hop highest-random-weight (HRW) selection over the complete equal-cost next-hop set. |
| `spray` | logical flow | Splits bytes over several distinct equal-cost paths and completes after every path fragment arrives. |

## Recommended Settings

Stable per-flow ECMP:

```bash
FLOWSIM_ROUTING_POLICY=ecmp
```

Four-way spray selected from an eight-path pool:

```bash
FLOWSIM_ROUTING_POLICY=spray \
FLOWSIM_SPRAY_WIDTH=4 \
FLOWSIM_ECMP_PATH_COUNT=8
```

`FLOWSIM_SPRAY_WIDTH` accepts `1` to `16` and defaults to `4`.
`FLOWSIM_ECMP_PATH_COUNT` accepts `1` to `16`, defaults to `4`, and controls
the candidate pool for `candidate` and `spray`.

## Model Semantics

The new `ecmp` and `spray` policies use a FlowSim-specific shortest-path DAG.
It excludes host transit and prefers NVSwitch for GPUs in the same chassis.
This avoids the legacy next-hop table ambiguity that can collapse multi-stage
topologies onto topology-file-order BFS paths.

`ecmp` uses the next node ID as the HRW member identity. Removing a link keeps
an unaffected flow on its old path when its selected next hops are still
available, while flows using the failed component are reselected.

FlowSim has no packet-level queue or packet reordering model. `spray` therefore
approximates packet spraying by dividing a logical flow into equal-byte path
fragments. Each fragment carries its byte fraction into max-min allocation, so
all fragments sharing an access link consume one logical flow's aggregate fair
share rather than receiving one share per path. The upper-layer completion
callback fires once, after all fragments complete.

PXN remains orthogonal to routing. A direct network transfer or each PXN
network leg can use `ecmp` or `spray`; a local NVSwitch-only path remains local
and has no fabric paths to spray across.

## Verification

Routing tests cover path stability, four-path ECMP coverage, failed-link
avoidance, and HRW's minimal-remapping property. The FlowSim integration test
runs a two-path sprayed flow against a one-path flow on a shared bottleneck and
checks both logical flows receive the same fair share and each callback fires
once.
