---
spec_schema_version: 1
id: GEO-02B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-02
function: transpose_xy
execution: tile
operation_keys:
  - transform.transpose_xy
---

# GEO-02B: transpose_xy

Exchange image x and y axes.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `input` | `values` | D7 | `[H,W,C]` | Raw channels; spatial extent matches source_frame. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D7 | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `output_origin` | Int64[2] | source_frame.origin |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Output local (i,j) selects source (j,i). Output width=H, height=W, and pixel aspect=1/source_pixel_aspect.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Every raw component is copied unchanged. Output origin defaults to the source origin and is not exchanged automatically.

## Acceptance

[1,2,3;4,5,6] transposes to [1,4;2,5;3,6]. Two transposes recover the input.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
