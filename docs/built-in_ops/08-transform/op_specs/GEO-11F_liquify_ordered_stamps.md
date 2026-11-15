---
spec_schema_version: 1
id: GEO-11F
kind: workflow
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-11
function: liquify_ordered_stamps
execution: workflow
proposed_operation_keys: []
---

# GEO-11F: liquify_ordered_stamps

Apply a finite ordered sequence of liquify stamps.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `initial_map` | D | `[H,W,2]` | Initial inverse map in D; domain is map_canvas. |
| `initial_valid` | UInt8 | `[H,W]` | Validity of initial_map. |
| `freeze` | Float32/64 | `[H,W]` | Finite value in [0,1] per target cell. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `final_map` | D | `[H,W,2]` | Map after all ordered stamps, in D. |
| `valid` | UInt8 | `[H,W]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `map_canvas` | Canvas; domain of the edited map | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

### Authoring bindings

`stamps` describe the static workflow expansion stated below; they are not runtime Result ports.

## Mathematics

The authoring list stamps expands, in order, into GEO-11A through GEO-11E with their explicitly bound controls. Each stage publishes a map in D and feeds the next stage. The initial map is stage zero; an empty list returns it unchanged. freeze is shared unless the authoring expansion explicitly supplies another binding to an individual stamp.

## Behavior

Mathematical support: **S, R**. Execution classification: **workflow**. Output regions use the same global definition as the whole result.

The list is an authoring structure, not a heterogeneous runtime array. Reference maps for reconstruct stamps are explicit bindings. Final image sampling is a separate raw sampler. Different stamp order generally changes the resulting map.

## Acceptance

The empty list is a bit-preserving identity. Two noncommuting stamps agree with the same two explicit nodes in the same order, and may differ when reversed.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
