---
spec_schema_version: 1
id: GEO-03C
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-03
function: resize_area
execution: tile
operation_keys:
  - transform.resize_area
---

# GEO-03C: resize_area

Resize floating channels by source-cell area overlap.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `input` | `values` | D | `[Hs,Ws,C]` | Raw channels; spatial extent matches source_frame. |
| `border` | Sole member | D | `[C]` | Per-channel constant used only by constant boundary extension. |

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

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Output pixel (i,j) covers the source rectangle `[ox+i*Ws/Wo,ox+(i+1)*Ws/Wo] × [oy+j*Hs/Ho,oy+(j+1)*Hs/Ho]`. Integrate the source piecewise-constant cells using overlap area divided by the complete rectangle area.

### Native evaluation profile

General area-weighted intermediates use Float64. When each axis has exactly two distinct taps of weight `1/2`, the evaluator uses the same bounded native average `((a+b)+(c+d))/4` as the [separable native evaluation profile](GEO-03B_resize_separable.md#native-evaluation-profile): finite Float32 magnitudes at most 4 admit the native form, and larger magnitudes retain Float64 intermediates. Actual unit-weight area samples preserve the original element bits, including when adjacent outputs require weighted evaluation.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

The formula accepts noninteger ratios and enlargement. It is raw per-channel averaging; no point reconstruction kernel or alpha interpretation is used.

## Acceptance

A row [0,0,9] resized to width 2 is [0,6]. A 2x2 [0,2;4,6] resized to 1x1 is 3. Equal-size resize copies each source cell.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
