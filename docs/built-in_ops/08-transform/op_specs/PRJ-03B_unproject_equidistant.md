---
spec_schema_version: 1
id: PRJ-03B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: PRJ-03
function: unproject_equidistant
execution: tile
proposed_operation_keys:
  - transform.unproject_equidistant
---

# PRJ-03B: unproject_equidistant

Unproject pixels into unit directions with the equidistant camera.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ_projection_contract](PRJ_projection_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `coordinates` | Float32/64 | `[N,2]` | Pixel coordinates under K or face_canvas, in x,y order. |
| `K` | Float64 | `[5]` | Finite [fx,fy,cx,cy,skew]; fx,fy>0, dimensionless skew. |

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

Use the equidistant radial law and K convention in the projection contract. Invert K, compute the model radius and unique angle, then return the unit direction. The theta_max boundary is included.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

The output has N rows of 3 direction components. Points outside the model domain give zero and valid=0. Front optical-axis points use the explicit center branch. The back optical axis is outside the domain.

## Acceptance

Check the optical axis, a non-axis direction, exact theta_max and an excluded direction. Project/unproject round trips compare normalized directions under the shared tolerance. Equal input directions at different positive scales project to equal coordinates.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
