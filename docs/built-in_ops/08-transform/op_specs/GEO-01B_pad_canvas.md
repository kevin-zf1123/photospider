---
spec_schema_version: 1
id: GEO-01B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-01
function: pad_canvas
execution: tile
operation_keys:
  - transform.pad_canvas
---

# GEO-01B: pad_canvas

Select or extend an image onto an integer target canvas.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `input` | `values` | D7 | `[H,W,C]` | Raw channels; spatial extent matches source_frame. |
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

For every target center p, use integer source index p-source_origin-(1/2,1/2). Apply the independent axis boundary rules. Overlap copies source; a constant sentinel copies border. Output extent is target_canvas.extent. Source and target pixel_aspect are equal.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

This operation changes the covered integer rectangle, without resizing or changing channel values. Both padding and cropping are allowed.

## Acceptance

A source row [1,2], origin 0, target x range [-1,3), and border 9 yields [9,1,2,9] under constant. The shared boundary fixtures distinguish the two reflection rules.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
