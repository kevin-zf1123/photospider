---
spec_schema_version: 1
id: GEO-10E
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-10
function: make_mls_similarity_map
execution: tile
proposed_operation_keys:
  - transform.make_mls_similarity_map
---

# GEO-10E: make_mls_similarity_map

Generate a point-handle moving-least-squares similarity map.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `target_handles` | Float64 | `[N,2]` | Finite distinct noncollinear target points; N>=3. |
| `source_handles` | Float64 | `[N,2]` | Finite source points paired row-for-row with target_handles. |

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
| `exponent` | Int64 in 1..8 | 1 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use the weighted centroids and handle-hit branch in the warp contract. `a=sum_i w_i*(u_i dot v_i)`, `b=sum_i w_i*(u_ix*v_iy-u_iy*v_ix)`, `mu=sum_i w_i*norm(u_i)^2`, and `A=[[a,-b],[b,a]]/mu`. Return M(p)=q*+A*(p-p*).

## Behavior

Mathematical support: **W**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

N>=3; target handles are finite, distinct and noncollinear; source handles are finite. All handles influence a non-handle query. mu must be nonzero. a=b=0 is a valid zero-scale similarity and returns q*. Exact target-handle hits select the paired source point first, then convert it natively to MapD if required. Swapping handle sets defines a new fit, not the inverse of this map.

## Acceptance

Identity handle pairs produce identity. Every exact target handle maps to its paired source handle. A common translation, rotation and uniform scale of handles is reproduced.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
