---
spec_schema_version: 1
id: GEO-06D
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-06
function: decode_normalized_st
execution: tile
proposed_operation_keys:
  - transform.decode_normalized_st
---

# GEO-06D: decode_normalized_st

Decode selected raw normalized S,T components into absolute source coordinates.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `encoded` | Float32/64 | `[Ho,Wo,C]` | Raw encoded components; selected indices have the member numeric domain. |
| `encoded_valid` | UInt8 | `[Ho,Wo]` | Explicit coordinate validity mask, 0 or 1; not alpha. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | MapD | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `map_dtype` | Float32 or Float64 | Float64 |
| `component_indices` | Two distinct Int64 indices in [0,C) | Required |
| `normalization` | edge or center | Required |
| `v_axis` | down or up | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Select U,V from encoded by component_indices. For v_axis=up use Vd=1-V; down uses Vd=V. Edge normalization gives x=ox+U*W, y=oy+Vd*H. Center normalization gives x=ox+1/2+U*(W-1), y=oy+1/2+Vd*(H-1). A singleton center-normalized axis is constant at its only center.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

encoded_valid=0 yields zero map and valid=0; otherwise selected components are finite and valid=1. Values outside [0,1] are allowed and are not clamped. Components must already be unassociated raw coordinates; any alpha division or alpha-derived mask is supplied externally. target_canvas extent matches encoded.

## Acceptance

For source size 4x2 at origin 0, edge ST (0.125,0.75) with v_axis=up gives (0.5,0.5). Center ST (0,1) gives the same. Edge ST (0,0) gives (0,2), not an edge pixel center.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
