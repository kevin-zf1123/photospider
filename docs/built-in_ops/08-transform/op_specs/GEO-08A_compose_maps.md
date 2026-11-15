---
spec_schema_version: 1
id: GEO-08A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-08
function: compose_maps
execution: tile
proposed_operation_keys:
  - transform.compose_maps
---

# GEO-08A: compose_maps

Compose two map fields in a specified order.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `outer` | Float32/64 | `[H1,W1,2]` | Map sampled by the coordinates in inner; domain is outer_canvas. |
| `outer_valid` | UInt8 | `[H1,W1]` | Validity of outer map samples. |
| `inner` | Float32/64 | `[Ho,Wo,2]` | Map from output slots to outer_canvas coordinates. |
| `inner_valid` | UInt8 | `[Ho,Wo]` | Validity of inner map samples. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | MapD | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `outer_canvas` | Canvas; domain of outer field | Required |
| `map_dtype` | Float32 or Float64 | Float64 |
| `outside` | invalid or clamp | invalid |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Output map at each inner slot is bilinear_reconstruct(outer,inner_value), with outer defined on outer_canvas. Use the closed sample-center domain and singleton rules in the warp contract. Result shape equals inner shape.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

An invalid inner slot yields invalid. Otherwise all nonzero contributing outer taps must be valid. Clamp only changes the outer query coordinate; it never fills invalid holes.

## Acceptance

Compose identity with any valid field in-domain. The shared displacement counterexample yields (2.2,0), establishing outer(inner(p)) order. Check an invalid zero-weight neighbor and a required invalid neighbor separately.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
