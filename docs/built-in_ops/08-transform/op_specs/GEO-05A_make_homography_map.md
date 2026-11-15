---
spec_schema_version: 1
id: GEO-05A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-05
function: make_homography_map
execution: tile
proposed_operation_keys:
  - transform.make_homography_map
---

# GEO-05A: make_homography_map

Generate an inverse sampling map from a homography.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `H` | Float32/64 | `[3,3]` | Finite nonsingular homography with the member direction/scale convention. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | MapD | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `map_dtype` | Float32 or Float64 | Float64 |
| `direction` | Member-specific direction enum; see Mathematics | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

H is a nonsingular 3x3 homography. Direction=inverse applies H; direction=forward applies H inverse. For target center p, compute q=B*[p_x,p_y,1]. If q_z=0, output zero and valid=0; otherwise map=(q_x/q_z,q_y/q_z), valid=1. A negative q_z is valid.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

A homography must be nonsingular in either direction. Multiplying H by a nonzero scalar, including -1, does not change the map. The horizon is a geometric invalid branch. Out-of-source coordinates are still valid.

## Acceptance

Identity H yields identity. H and -H agree. With H rows [1,0,0],[0,1,0],[1,0,-1], target x=1 lies on the horizon; points on either side follow the quotient without rejecting the negative side.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
