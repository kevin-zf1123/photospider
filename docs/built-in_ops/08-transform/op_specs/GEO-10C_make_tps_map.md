---
spec_schema_version: 1
id: GEO-10C
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-10
function: make_tps_map
execution: tile
proposed_operation_keys:
  - transform.make_tps_map
---

# GEO-10C: make_tps_map

Fit a thin-plate spline from paired target and source handles.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `target_handles` | Float64 | `[N,2]` | Finite distinct noncollinear target points; N>=3. |
| `source_handles` | Float64 | `[N,2]` | Finite source points paired row-for-row with target_handles. |
| `lambda` | Float64 | `[1]` | Finite nonnegative TPS smoothing parameter in squared pixels. |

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

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use the TPS block system and kernel U(r)=r^2*ln(r/1 pixel) in the warp contract. target_handles and source_handles each have N>=3 rows. Output the fitted target-to-source function at each target_canvas center.

## Behavior

Mathematical support: **W**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Target handles are finite, distinct and noncollinear; lambda is finite and nonnegative. Each output point depends on all handles. A finite successful model has valid=1 everywhere on target_canvas; numerical failure is not a fabricated invalid region. The fit need not be invertible.

## Acceptance

At lambda=0 the map hits every paired handle. An affine set of correspondences reproduces that affine map. Positive lambda smooths and is not required to interpolate non-affine correspondences.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
