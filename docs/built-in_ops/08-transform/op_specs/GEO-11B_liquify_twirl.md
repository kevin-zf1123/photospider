---
spec_schema_version: 1
id: GEO-11B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-11
function: liquify_twirl
execution: tile
proposed_operation_keys:
  - transform.liquify_twirl
---

# GEO-11B: liquify_twirl

Apply one twirl stamp to an inverse map.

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
| `angle_degree` | Float64 | `[1]` | Finite clockwise angle in degrees. |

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

Use the common quartic strength g from the warp contract. `B(p)=center+R_clockwise(-g*angle_degree*pi/180)*(p-center)`. Reconstruct old_map bilinearly at B(p), using the closed map-center domain and outside=invalid.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Output map and validity have the same extent as old_map and map_canvas. Strength 0, freeze 1 or a point outside brush support copies the old slot. Other queries require the old-map reconstruction taps. No image is resampled by this operation.

## Acceptance

A zero-strength stamp is bit-preserving. A fully frozen map is unchanged. A positive twirl uses the negative-angle pullback, giving a clockwise visible rotation. Angle 0 selects the same location. Brush samples outside the old map domain are invalid.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
