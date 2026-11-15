---
spec_schema_version: 1
id: GEO-09A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-09
function: invert_triangulated_map
execution: tile
proposed_operation_keys:
  - transform.invert_triangulated_map
---

# GEO-09A: invert_triangulated_map

Invert the complete valid domain of a sampled forward map.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `forward_map` | Float32/64 | `[Hs,Ws,2]` | Forward coordinates from source_frame centers into target coordinates. |
| `forward_valid` | UInt8 | `[Hs,Ws]` | Validity of forward-field vertices. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `inverse_map` | MapD | `[Ho,Wo,2]` | Absolute source point for a unique regular inverse. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |
| `reason` | UInt8 | `[Ho,Wo]` | 0 unique regular; 1 no preimage; 2 multiple/continuum; 3 singular/orientation. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `map_dtype` | Float32 or Float64 | Float64 |
| `orientation` | positive or any_nonzero | positive |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Split each source-center quad along its top-left to bottom-right diagonal. Each triangle is defined when its own three vertices are valid, independently of the fourth quad vertex. Use affine interpolation within each closed triangle. For each target center, classify every source preimage in the complete valid domain using the shared reason table. Deduplicate the same point represented by adjacent patches. A unique regular root yields inverse_map, valid=1 and reason=0. Otherwise inverse_map=(+0,+0), valid=0, and reason retains classification 1, 2 or 3.

## Behavior

Mathematical support: **W**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Hs,Ws>=2. The forward map domain matches source_frame; its values are target coordinates. Mathematical support includes the entire forward field, even for one output tile. Orientation is checked only after global root multiplicity. A failed solve reports NotConverged, never reason=1.

## Acceptance

Identity gives identity inside the source-center domain and reason 1 outside. Check shared-edge deduplication, a folded map with two roots, a continuum, a singular isolated root and a mirrored unique root under both orientation choices.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
