---
spec_schema_version: 1
id: GEO-01A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-01
function: crop_integer
execution: tile
operation_keys:
  - transform.crop_integer
---

# GEO-01A: crop_integer

Crop an integer rectangle without resampling.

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
| `bounds` | Int64[4], [left,top,right,bottom]; positive area inside source_frame | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For bounds [l,t,r,b], output extent is (r-l,b-t), origin is (l,t), and each output global pixel copies the source pixel at the same global coordinate. Pixel aspect is unchanged.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Bounds lie inside source_frame. All D7 values are bit-preserved. The crop retains its global origin; it does not rebase to zero.

## Acceptance

With source origin (10,20) and rows [1,2,3;4,5,6], bounds [11,20,13,22] give [2,3;5,6] at origin (11,20). Full bounds are identity.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
