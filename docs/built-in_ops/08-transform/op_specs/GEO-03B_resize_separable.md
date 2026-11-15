---
spec_schema_version: 1
id: GEO-03B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-03
function: resize_separable
execution: tile
proposed_operation_keys:
  - transform.resize_separable
---

# GEO-03B: resize_separable

Resize floating channels with a named separable reconstruction kernel.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `input` | D | `[Hs,Ws,C]` | Raw channels; spatial extent matches source_frame. |
| `border` | D | `[C]` | Per-channel constant used only by constant boundary extension. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `boundary_x` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `boundary_y` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `kernel` | Explicit member subset; see Mathematics | Required |
| `cubic_parameters` | Kernel-specific Float64 a or B,C; see sampling contract | Keys -0.5; Mitchell 1/3,1/3 |
| `antialias` | Boolean | true |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For output local center (i+1/2,j+1/2), the source coordinate is `(source_ox+(i+1/2)*Ws/Wo,source_oy+(j+1/2)*Hs/Ho)`. Output shape is target_canvas height,width,C. Pixel aspects do not add an implicit correction; use GEO-01C for aspect-aware framing. Kernels are linear, keys_a, mitchell_bc, lanczos2 and lanczos3. Antialias scales the support independently along each shrinking axis as specified in the sampling contract. Normalize over the complete support before integer boundary extension.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

All channels use raw linear combinations. Native FP32/64 arithmetic and separable intermediates are allowed. No output clamp is applied. A Mitchell kernel need not interpolate samples exactly at integer grid centers.

## Acceptance

A constant field stays constant, including across boundaries with a matching constant border. Linear enlargement of [0,2] to four samples with clamp gives [0,0.5,1.5,2]. Check unequal x/y scale and negative-lobe overshoot.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
