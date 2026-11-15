---
spec_schema_version: 1
id: PRJ-06B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: PRJ-06
function: unproject_fisheye_theta4
execution: tile
proposed_operation_keys:
  - transform.unproject_fisheye_theta4
---

# PRJ-06B: unproject_fisheye_theta4

Unproject pixels into unit directions with the opencv_theta4_v1 camera.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ_projection_contract](PRJ_projection_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `coordinates` | Float32/64 | `[N,2]` | Pixel coordinates under K or face_canvas, in x,y order. |
| `K` | Float64 | `[5]` | Finite [fx,fy,cx,cy,skew]; fx,fy>0, dimensionless skew. |
| `coefficients` | Float64 | `[4]` | Finite [k1,k2,k3,k4] multiplying radian powers in the theta4 law. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `directions` | MapD | `[N,3]` | Finite nonzero directions on input; unit directions on valid output. |
| `valid` | UInt8 | `[N]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `map_dtype` | Float32 or Float64 | Float64 |
| `theta_max_degree` | Finite Float64 off-axis angle; model-specific range | Required for radial cameras |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use the opencv_theta4_v1 radial law and K convention in the projection contract. Invert K, compute the model radius and unique angle, then return the unit direction. The theta_max boundary is included.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

The output has N rows of 3 direction components. Points outside the model domain give zero and valid=0. The finite four coefficients use radian powers and require a strictly increasing radial law; an unfinished inverse reports NotConverged. Zero coefficients give equidistant.

## Acceptance

Check the optical axis, a non-axis direction, exact theta_max and an excluded direction. Project/unproject round trips compare normalized directions under the shared tolerance. Zero coefficients agree with PRJ-03 over the shared angular domain.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
