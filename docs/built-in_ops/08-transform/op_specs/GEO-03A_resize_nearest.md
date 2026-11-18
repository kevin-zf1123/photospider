---
spec_schema_version: 1
id: GEO-03A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-03
function: resize_nearest
execution: tile
operation_keys:
  - transform.resize_nearest
---

# GEO-03A: resize_nearest

Resize by nearest raw sample selection.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `input` | `values` | D7 | `[Hs,Ws,C]` | Raw channels; spatial extent matches source_frame. |
| `border` | Sole member | D7 | `[C]` | Per-channel constant used only by constant boundary extension. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D7 | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `boundary_x` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |
| `boundary_y` | constant, clamp, wrap, reflect_edge, reflect_101 | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For output local center (i+1/2,j+1/2), the source coordinate is `(source_ox+(i+1/2)*Ws/Wo,source_oy+(j+1/2)*Hs/Ho)`. Output shape is target_canvas height,width,C. Pixel aspects do not add an implicit correction; use GEO-01C for aspect-aware framing. Select nearest with the shared higher-index midpoint rule; no low-pass filter is applied.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

D7 source and border values are copied bit-for-bit. Integer labels remain integer labels.

## Acceptance

Resizing [10,20] to four samples gives [10,10,20,20]. An equal-size resize is identity. Negative-coordinate midpoint ties follow floor(x-ox).


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
