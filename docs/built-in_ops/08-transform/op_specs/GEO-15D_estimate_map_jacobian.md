---
spec_schema_version: 1
id: GEO-15D
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-15
function: estimate_map_jacobian
execution: tile
proposed_operation_keys:
  - transform.estimate_map_jacobian
---

# GEO-15D: estimate_map_jacobian

Estimate a map Jacobian from explicit finite differences.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-15_footprint_contract](GEO-15_footprint_contract.md), [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | Float32/64 | `[H,W,2]` | Absolute source pixel coordinates in x,y order. |
| `map_valid` | UInt8 | `[H,W]` | Explicit map mask, 0 or 1. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `jacobian` | MapD | `[H,W,2,2]` | Source-coordinate rows, target-coordinate columns; finite where valid. |
| `valid` | UInt8 | `[H,W]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `map_dtype` | Float32 or Float64 | Float64 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use central differences in the interior, one-sided differences at image edges, and zero derivative for singleton axes. Matrix rows are source x,y and columns are target x,y. Output shape is H,W,2,2.

## Behavior

Mathematical support: **H(1)**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Validity uses only the actual difference stencil. A missing stencil tap invalidates the result; a masked center not used by a central stencil does not. A 1x1 map gives J=0, valid=1. Tile edges do not become finite-difference boundaries.

## Acceptance

An identity map on dimensions >=2 gives the identity Jacobian. Check affine derivatives, singleton axes, center-mask exclusion and a 1x1 masked input. An invalid nonempty stencil gives zero and valid=0.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
