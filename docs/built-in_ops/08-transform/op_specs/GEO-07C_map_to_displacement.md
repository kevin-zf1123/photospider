---
spec_schema_version: 1
id: GEO-07C
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-07
function: map_to_displacement
execution: tile
proposed_operation_keys:
  - transform.map_to_displacement
---

# GEO-07C: map_to_displacement

Subtract domain pixel centers from an absolute map.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | Float32/64 | `[Ho,Wo,2]` | Absolute codomain pixel coordinates: target for forward, source for inverse, in x,y order. |
| `map_valid` | UInt8 | `[Ho,Wo]` | Explicit map mask, 0 or 1. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `vectors` | MapD | `[Ho,Wo,2]` | Displacements in codomain pixels; direction is explicit. |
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

`d(p)=M(p)-p`. For direction=forward, the sampled domain is source_frame and codomain is target_canvas. For direction=inverse, the domain is target_canvas and codomain is source_frame. The input spatial extent matches the selected domain. Coordinates share a common pixel coordinate basis; an additional frame transform must be explicit.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

valid copies map_valid. Invalid slots are zero. Quantization already present in the input map cannot be undone; adding and subtracting a tiny displacement at a large origin need not recover it.

## Acceptance

p=(0.5,0.5), M=(1.5,-1.5) gives (1,-2). Identity center maps give zero where those centers are representable.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
