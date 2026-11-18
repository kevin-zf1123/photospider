---
spec_schema_version: 1
id: GEO-02A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-02
function: flip_axes
execution: tile
operation_keys:
  - transform.flip_axes
---

# GEO-02A: flip_axes

Flip spatial indices while preserving raw component values.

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
| `axis` | horizontal, vertical, both | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For output local index (i,j), horizontal selects (W-1-i,j), vertical selects (i,H-1-j), and both selects (W-1-i,H-1-j). Output extent and pixel aspect equal the source.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

This is bit-preserving for all D7 types. It does not negate or rotate vector, normal or flow components.

## Acceptance

Horizontal flip of [1,2,3;4,5,6] is [3,2,1;6,5,4]. Applying the same flip twice recovers all original bits.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
