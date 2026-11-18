---
spec_schema_version: 1
id: GEO-06A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-06
function: remap_nearest_raw
execution: tile
operation_keys:
  - transform.remap_nearest_raw
---

# GEO-06A: remap_nearest_raw

Sample a raw source through an explicit inverse map using nearest selection.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `source` | `values` | D7 | `[Hs,Ws,C]` | Raw source channels. |
| `map` | `map` | Float32/64 | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `map_valid` | `valid` | UInt8 | `[Ho,Wo]` | Explicit map mask, 0 or 1. |
| `border` | Sole member | D7 | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | Sole member | D7 | `[C]` | Per-channel value selected for invalid sampling queries. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D7 | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |
| `in_bounds` | UInt8 | `[Ho,Wo]` | All nonzero unextended sampling taps lie inside the source; invalid queries give 0. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `boundary_x` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `boundary_y` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Each valid map coordinate selects floor(x-source_ox), floor(y-source_oy), followed by integer boundary extension. Output shape equals map height,width and source C. Copy the selected source or border value. Invalid map queries copy invalid_fill.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

valid copies map_valid; in_bounds tests the unextended selected index. D7 supports exact integer labels and floating bit patterns. Coordinates are absolute source pixel-boundary coordinates.

## Acceptance

At source origin 0, x=1 chooses index 1; x=-1 chooses index -1 before boundary extension. An identity center map is a bit-preserving identity. A masked query returns fill with both observations zero.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
