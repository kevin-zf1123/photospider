---
spec_schema_version: 1
id: GEO-14A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-14
function: make_reprojection_map
execution: tile
proposed_operation_keys:
  - transform.make_reprojection_map
---

# GEO-14A: make_reprojection_map

Create a target-to-source projection map for a pure camera rotation.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ_projection_contract](PRJ_projection_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `target_camera_K` | Float64 | `[5]` | Present for a radial target_camera model; ordinary required Result port. |
| `target_camera_coefficients` | Float64 | `[4]` | Present only for target_camera model opencv_theta4_v1. Chart models have neither port. |
| `source_camera_K` | Float64 | `[5]` | Present for a radial source_camera model; ordinary required Result port. |
| `source_camera_coefficients` | Float64 | `[4]` | Present only for source_camera model opencv_theta4_v1. Chart models have neither port. |
| `rotation` | Float64 | `[4]` | Finite nonzero quaternion (w,x,y,z), interpreted after normalization, target to source. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | MapD | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `face` | Int64 | `[Ho,Wo]` | Discrete chart face index; invalid project outputs use -1. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_camera` | Static camera descriptor; see projection contract | Required |
| `target_camera` | Static camera descriptor; see projection contract | Required |
| `target_face` | Int64; 0 for radial/equirectangular, 0..5 cube, 0..1 dual | Required |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `map_dtype` | Float32 or Float64 | Float64 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

At each target_canvas center, unproject with target_camera and target_face, rotate using normalized rotation quaternion (w,x,y,z) from target to source, and project with source_camera. Return source coordinates, source face and valid.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Camera-control groups expand statically into ordinary K and coefficient ports as described in the projection contract. A chart needs explicit face_canvas. target_canvas equals the target chart canvas when the target is a chart. Only one target face is produced per call. A successful radial or equirectangular source camera returns face=0; cube and dual sources return their selected face. Invalid map is zero and face=-1.

## Acceptance

Equal cameras with identity rotation round-trip directions and coordinates away from seams. Rotation q and -q produce the same map. Check a nonunit quaternion, all cube target faces, and a target direction excluded by the source camera.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
