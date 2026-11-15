---
spec_schema_version: 1
id: GEO-13C
kind: workflow
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-13
function: make_lens_map
execution: workflow
proposed_operation_keys: []
---

# GEO-13C: make_lens_map

Construct an image lens map by composing explicit camera and distortion stages.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-13_lens_contract](GEO-13_lens_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `K_source` | Float64 | `[5]` | Source intrinsics [fx,fy,cx,cy,skew]; fx,fy>0. |
| `K_target` | Float64 | `[5]` | Target intrinsics [fx,fy,cx,cy,skew]; fx,fy>0. |
| `coefficients` | Float64 | `[K]` | Finite coefficients in the member/model order; K=5,8,4 as applicable. |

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
| `model` | brown5, opencv_rational8, opencv_theta4_v1 | Required |
| `domain_rectangle` | Finite Float64[4], [xmin,xmax,ymin,ymax], increasing axis bounds | Required for Brown |
| `theta_max_degree` | Finite Float64 off-axis angle; model-specific range | Required for radial cameras |
| `orientation` | positive or any_nonzero | positive |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Direction is undistort_image or distort_image. Follow the two direction-specific chains in the lens contract. Models are brown5, opencv_rational8 or opencv_theta4_v1; coefficient lengths are 5,8,4. K_source and K_target each use [fx,fy,cx,cy,skew]. Publish geometric stage tensors in Float64, then output MapD.

## Behavior

Mathematical support: **E**. Execution classification: **workflow**. Output regions use the same global definition as the whole result.

Brown binds domain_rectangle and orientation; theta4 instead binds theta_max_degree. The other model-specific fields are absent. The output is an inverse sampling map, with invalid stages producing zero and valid=0. A numerical failure is not converted to a masked hole.

## Acceptance

Zero Brown coefficients and equal K give identity. For theta4 zero coefficients, compare perspective-to-equidistant reprojection rather than asserting identity. Forward undistortion uses the forward distortion formula, not the inverse solver.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
