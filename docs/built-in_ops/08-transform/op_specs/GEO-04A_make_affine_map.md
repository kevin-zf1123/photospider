---
spec_schema_version: 1
id: GEO-04A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-04
function: make_affine_map
execution: tile
proposed_operation_keys:
  - transform.make_affine_map
---

# GEO-04A: make_affine_map

Generate an inverse sampling map from an affine matrix.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `matrix` | Float32/64 | `[2,3]` | Finite affine coefficients; source/target direction is explicit. |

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
| `direction` | Member-specific direction enum; see Mathematics | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For target center p, direction=inverse interprets matrix A directly as target-to-source and returns A*[p_x,p_y,1]. Direction=forward interprets A as source-to-target, augments it with homogeneous row [0,0,1], and applies its inverse. Direction describes the input matrix; the output is always an inverse sampling map.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

The forward matrix must have invertible linear part. An inverse matrix may have a singular linear part, including a constant map. Finite representable results have valid=1 even when outside source_frame.

## Acceptance

A forward translation by (2,-1) maps target (5,4) to source (3,5). The same numeric matrix in inverse mode gives (7,3). A zero inverse linear part produces its constant translation.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
