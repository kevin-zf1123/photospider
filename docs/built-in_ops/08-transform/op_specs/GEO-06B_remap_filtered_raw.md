---
spec_schema_version: 1
id: GEO-06B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-06
function: remap_filtered_raw
execution: tile
operation_keys:
  - transform.remap_filtered_raw
---

# GEO-06B: remap_filtered_raw

Sample raw floating channels through an explicit inverse map with a named kernel.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `source` | `values` | D | `[Hs,Ws,C]` | Raw source channels. |
| `map` | `map` | Float32/64 | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `map_valid` | `valid` | UInt8 | `[Ho,Wo]` | Explicit map mask, 0 or 1. |
| `border` | Sole member | D | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | Sole member | D | `[C]` | Per-channel value selected for invalid sampling queries. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |
| `in_bounds` | UInt8 | `[Ho,Wo]` | All nonzero unextended sampling taps lie inside the source; invalid queries give 0. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `boundary_x` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `boundary_y` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `kernel` | Explicit member subset; see Mathematics | Required |
| `cubic_parameters` | Kernel-specific Float64 a or B,C; see sampling contract | Keys -0.5; Mitchell 1/3,1/3 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use linear, keys_a, mitchell_bc, lanczos2 or lanczos3 with support scale 1. Apply the shared normalized finite-support sum independently per channel. A map alone does not supply a minification footprint.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

valid copies map_valid; in_bounds is the conjunction over every nonzero unextended tap. Invalid queries copy invalid_fill. Negative-lobe values remain signed and may exceed the input range.

## Acceptance

The shared 2x2 midpoint gives 3. Equal red and zero-fourth-channel blue vectors average to (0.5,0,0.5,0.5). A zero-weight tap containing Inf does not affect the result.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
