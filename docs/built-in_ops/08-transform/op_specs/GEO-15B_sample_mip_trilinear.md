---
spec_schema_version: 1
id: GEO-15B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-15
function: sample_mip_trilinear
execution: tile
proposed_operation_keys:
  - transform.sample_mip_trilinear
---

# GEO-15B: sample_mip_trilinear

Sample explicit adjacent mip levels using bilinear spatial and linear LOD interpolation.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-15_footprint_contract](GEO-15_footprint_contract.md), [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `levels.level_0 ... levels.level_(L-1)` | D | `[Hl,Wl,C] for each l` | One Result containing the exact static pyramid member names and shapes. |
| `map` | Float32/64 | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `map_valid` | UInt8 | `[Ho,Wo]` | Explicit map mask, 0 or 1. |
| `lod` | Float64 | `[Ho,Wo]` | Explicit finite level of detail, clamped to the level range. |
| `border` | D | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | D | `[C]` | Per-channel value selected for invalid sampling queries. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |
| `in_bounds` | UInt8 | `[Ho,Wo]` | Every nonzero tap in every participating nonzero-weight level lies inside that level; invalid queries give 0. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `boundary_x` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `boundary_y` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Levels have the GEO-15A static names and shape sequence. Use clamped explicit LOD and actual Wk/W0,Hk/H0 coordinate transforms from the footprint contract. source_frame origin is the original level-0 origin; every stored level has local origin zero.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

All levels, border, invalid_fill and values share D and C. map_valid=0 returns invalid_fill, valid=0 and in_bounds=0. Otherwise valid=1 and in_bounds uses only nonzero spatial and level weights. Integer LOD does not involve the next level.

## Acceptance

LOD 0 agrees with level-0 bilinear sampling. LOD above the top selects the top. For odd base extent, compare the actual ratio to an incorrect power-of-two mapping. Check a nonzero source origin.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
