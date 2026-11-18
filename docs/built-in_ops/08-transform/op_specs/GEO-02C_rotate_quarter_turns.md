---
spec_schema_version: 1
id: GEO-02C
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-02
function: rotate_quarter_turns
execution: tile
operation_keys:
  - transform.rotate_quarter_turns
---

# GEO-02C: rotate_quarter_turns

Rotate an image by an exact number of clockwise quarter turns.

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
| `turns_clockwise` | Int64 in {0,1,2,3} | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For output local (i,j), source indices for turns 0,1,2,3 are respectively (i,j), (j,H-1-i), (W-1-i,H-1-j), (W-1-j,i). Odd turns swap width/height and invert pixel aspect; even turns preserve both.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Allowed turns are exactly 0..3. All values are copied; vector components are not transformed.

## Acceptance

One clockwise turn of [1,2,3;4,5,6] gives [4,1;5,2;6,3]. Four successive quarter turns recover all bits.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
