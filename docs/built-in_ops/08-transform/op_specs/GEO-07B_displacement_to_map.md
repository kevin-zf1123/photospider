---
spec_schema_version: 1
id: GEO-07B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-07
function: displacement_to_map
execution: tile
proposed_operation_keys:
  - transform.displacement_to_map
---

# GEO-07B: displacement_to_map

Add a displacement field to its domain pixel centers.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `vectors` | Float32/64 | `[Ho,Wo,2]` | Displacements in codomain pixels; direction is explicit. |
| `vector_valid` | UInt8 | `[Ho,Wo]` | Explicit vector mask, 0 or 1. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | MapD | `[Ho,Wo,2]` | Absolute codomain pixel coordinates: target for forward, source for inverse, in x,y order. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; field domain for forward, codomain for inverse | Required |
| `target_canvas` | Canvas; field codomain for forward, domain for inverse | Required |
| `map_dtype` | Float32 or Float64 | Float64 |
| `direction` | Member-specific direction enum; see Mathematics | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

`M(p)=p+d(p)` for a global center p of the field domain. For direction=forward, the sampled domain is source_frame and codomain is target_canvas. For direction=inverse, the domain is target_canvas and codomain is source_frame. The input spatial extent matches the selected domain. Coordinates share a common pixel coordinate basis; an additional frame transform must be explicit.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

valid copies vector_valid. Invalid slots are zero. A forward field cannot be fed as an inverse sampling map without explicit inversion.

## Acceptance

p=(0.5,0.5), d=(1,-2) gives (1.5,-1.5). Zero displacement gives the identity subject to MapD representability at large origins.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
