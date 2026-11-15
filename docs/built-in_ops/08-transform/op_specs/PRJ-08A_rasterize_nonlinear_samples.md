---
spec_schema_version: 1
id: PRJ-08A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: PRJ-08
function: rasterize_nonlinear_samples
execution: tile
proposed_operation_keys:
  - transform.rasterize_nonlinear_samples
---

# PRJ-08A: rasterize_nonlinear_samples

Produce per-sample raw attributes and geometry for the nearest visible triangle.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ-08_raster_contract](PRJ-08_raster_contract.md), [PRJ_projection_contract](PRJ_projection_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `vertices` | Float64 | `[Nv,3]` | Finite camera-space positions. |
| `triangles` | Int64 | `[Nt,3]` | Vertex index triples; every active index lies in [0,Nv). |
| `attributes` | D | `[Nv,C]` | Raw per-vertex channels; no color or alpha interpretation. |
| `triangle_count` | Int64 | `[1]` | Active triangle prefix length in [0,Nt]. |
| `near_far` | Float64 | `[2]` | Finite radial [near,far], 0<near<far. |
| `camera_K` | Float64 | `[5]` | Present for a radial camera model; ordinary required Result port. |
| `camera_coefficients` | Float64 | `[4]` | Present only for camera model opencv_theta4_v1. Chart models have neither port. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `samples` | D | `[H,W,S,C]` | Raw per-sample channels; shape uses S=sample_grid squared. |
| `depth` | Float64 | `[H,W,S]` | Radial distance; hit depths lie in [near,far]; misses are zero when produced by rasterization. |
| `hit` | UInt8 | `[H,W,S]` | Per-sample mask, 0 or 1. |
| `triangle_id` | Int64 | `[H,W,S]` | Original triangle prefix index; -1 for a miss. |
| `barycentric` | Float64 | `[H,W,S,3]` | Weights for triangle vertices (a,b,c); zero on miss. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `camera` | Static camera descriptor; see projection contract | Required |
| `target_face` | Int64; 0 for radial/equirectangular, 0..5 cube, 0..1 dual | Required |
| `sample_grid` | Int64 in {1,2,4,8}; S=sample_grid squared | Required |
| `cull` | none, back, front | none |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use the regular subpixel grid, camera unprojection, closed ray/triangle intersections, radial near/far interval, culling and nearest-hit tie rule in the raster contract. S=sample_grid squared. Interpolate raw vertex attributes by the selected barycentric weights.

## Behavior

Mathematical support: **W(mesh), E(rays)**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

triangle_count selects the active prefix, including zero. Vertex/triangle indices and finite geometry are caller premises. Each call covers one target face. For a chart camera, target_canvas equals camera.face_canvas, including origin, extent and pixel aspect. Geometry outputs do not depend on attribute values. Miss outputs are exactly the sentinels in the shared contract; a fourth attribute never makes a surface transparent.

## Acceptance

Check a known barycentric sample, two depth-ordered surfaces, equal-depth index tie, shared triangle edges, both culling directions, empty active mesh and nonlinear camera rays. An attribute with fourth component zero still occludes a farther triangle.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
