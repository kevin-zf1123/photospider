---
spec_schema_version: 1
id: GEO-15C
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-15
function: sample_ewa_gaussian
execution: tile
operation_keys:
  - transform.sample_ewa_gaussian
---

# GEO-15C: sample_ewa_gaussian

Sample raw channels through the specified base-level Gaussian EWA ellipse.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-15_footprint_contract](GEO-15_footprint_contract.md), [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `source` | `values` | D | `[Hs,Ws,C]` | Raw source channels. |
| `map` | `map` | Float32/64 | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `map_valid` | `valid` | UInt8 | `[Ho,Wo]` | Explicit map mask, 0 or 1. |
| `jacobian` | Sole member | Float32/64 | `[Ho,Wo,2,2]` | Source-coordinate rows, target-coordinate columns; finite where valid. |
| `jacobian_valid` | Sole member | UInt8 | `[Ho,Wo]` | Explicit validity of each Jacobian. |
| `border` | Sole member | D | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | Sole member | D | `[C]` | Per-channel value selected for invalid sampling queries. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |
| `in_bounds` | UInt8 | `[Ho,Wo]` | Every nonzero unextended EWA support tap lies inside source; invalid queries give 0. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `boundary_x` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `boundary_y` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `max_anisotropy` | Finite Float64 >= 1 | 8 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use J rows for source components and columns for target axes. Construct the source-space ellipse from J*J^T, cap anisotropy by widening its minor axis, and use normalized weights exp(-2*r2)-exp(-2) on the open support r2<1 as defined in the footprint contract.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

valid is map_valid AND jacobian_valid. Invalid queries select invalid_fill with in_bounds=0. A valid query has in_bounds=1 only if all unextended support taps are inside the source. No implicit mip, LOD, color/alpha interpretation or seam handling is added.

## Acceptance

A constant field stays constant with matching border. At J=0 and a source center, output copies that sample. At a noncenter location J=0 still uses the circular kernel, not nearest. Check a rotated anisotropic J and strict support boundary r2=1.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
