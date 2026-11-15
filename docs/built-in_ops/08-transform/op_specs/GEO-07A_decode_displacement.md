---
spec_schema_version: 1
id: GEO-07A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-07
function: decode_displacement
execution: tile
proposed_operation_keys:
  - transform.decode_displacement
---

# GEO-07A: decode_displacement

Decode two selected channels into displacement values without reversing the field.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `encoded` | Float32/64 | `[H,W,C]` | Raw encoded components; selected indices have the member numeric domain. |
| `scale` | Float64 | `[2]` | Finite component scale factors. |
| `offset` | Float64 | `[2]` | Finite component offsets in encoded units. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `vectors` | MapD | `[H,W,2]` | Displacements in codomain pixels; direction is explicit. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; field domain for forward, codomain for inverse | Required |
| `target_canvas` | Canvas; field codomain for forward, domain for inverse | Required |
| `map_dtype` | Float32 or Float64 | Float64 |
| `component_indices` | Two distinct Int64 indices in [0,C) | Required |
| `axis_sign` | Int64[2], each -1 or +1 | Required |
| `units` | pixels or fraction_of_extent | Required |
| `direction` | Member-specific direction enum; see Mathematics | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For component j, `d_j=axis_sign_j*scale_j*(encoded[c_j]-offset_j)*unit_factor_j`. Pixels uses factor 1; fraction_of_extent uses the codomain width for x and height for y, never W-1 or H-1. For direction=forward, the sampled domain is source_frame and codomain is target_canvas. For direction=inverse, the domain is target_canvas and codomain is source_frame. The input spatial extent matches the selected domain. Coordinates share a common pixel coordinate basis; an additional frame transform must be explicit.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Selected channels and dynamic controls are finite. Other encoded channels have no meaning here. A forward vector field remains forward; this member performs no inverse solve.

## Acceptance

Encoded (0.75,0.25), offset (0.5,0.5), scale (8,8), positive signs and pixel units give (2,-2). With a codomain width 4, fractional x units multiply the x result by 4.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
