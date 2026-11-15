---
spec_schema_version: 1
id: PRJ-07E
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: PRJ-07
function: project_dual_stereographic
execution: tile
proposed_operation_keys:
  - transform.project_dual_stereographic
---

# PRJ-07E: project_dual_stereographic

Project nonzero directions into chart coordinates and discrete face IDs.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ_projection_contract](PRJ_projection_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `directions` | Float32/64 | `[N,3]` | Finite nonzero directions on input; unit directions on valid output. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `coordinates` | MapD | `[N,2]` | Pixel coordinates under K or face_canvas, in x,y order. |
| `face` | Int64 | `[N]` | Discrete chart face index; invalid project outputs use -1. |
| `valid` | UInt8 | `[N]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `face_canvas` | Canvas; one face, matching the associated chart tensor | Required |
| `map_dtype` | Float32 or Float64 | Float64 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use the full dual_stereographic formulas, basis conventions and boundary rules in the projection contract. Return the selected face with each coordinate.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Faces are 0,1; front includes the equator, and the normalized disk is closed. Rectangular face canvases are allowed. Invalid coordinates/directions are zero; invalid project face=-1. Face inputs lie in the declared chart range as a caller precondition.

## Acceptance

Check both poles, front selection on the equator, disk boundary and the reversed back-face U axis. Project/unproject round trips compare the represented direction, not an alternate face label at a shared boundary.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
