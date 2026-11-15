---
spec_schema_version: 1
id: GEO-11E
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-11
function: liquify_reconstruct
execution: tile
proposed_operation_keys:
  - transform.liquify_reconstruct
---

# GEO-11E: liquify_reconstruct

Move an inverse map toward an explicit reference map within a brush.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `old_map` | D | `[H,W,2]` | Existing inverse map in D; domain is map_canvas. |
| `old_valid` | UInt8 | `[H,W]` | Validity of old_map. |
| `freeze` | Float32/64 | `[H,W]` | Finite value in [0,1] per target cell. |
| `center` | Float64 | `[2]` | Finite global x,y center, in pixels of the declared domain. |
| `radius` | Float64 | `[1]` | Finite positive brush radius, in target pixels. |
| `strength` | Float64 | `[1]` | Finite brush strength in [0,1]. |
| `reference_map` | D | `[H,W,2]` | Explicit reference map with the same frame, shape and D. |
| `reference_valid` | UInt8 | `[H,W]` | Validity of reference_map. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | D | `[H,W,2]` | Absolute source pixel coordinates in x,y order. |
| `valid` | UInt8 | `[H,W]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `map_canvas` | Canvas; domain of the edited map | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

At the same global point p, use the shared quartic g and output `(1-g)*old_map(p)+g*reference_map(p)`. This member does not move the sampling position.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

At g=0, copy old map and mask; at g=1, copy reference map and mask. For 0<g<1, both slots must be valid. An invalid selected result is zero. No implicit original-map or undo state is available.

## Acceptance

With old=(2,4), reference=(0,0) and g=0.25, the output is (1.5,3). Check both endpoint-copy branches and an invalid unselected branch.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
