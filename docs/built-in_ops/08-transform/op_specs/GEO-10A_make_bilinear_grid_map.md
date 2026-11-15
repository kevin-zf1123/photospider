---
spec_schema_version: 1
id: GEO-10A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-10
function: make_bilinear_grid_map
execution: tile
proposed_operation_keys:
  - transform.make_bilinear_grid_map
---

# GEO-10A: make_bilinear_grid_map

Interpolate absolute source coordinates from a uniform target control grid.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `nodes` | Float32/64 | `[Ny,Nx,2]` | Absolute source-coordinate control values, in pixels. |
| `node_valid` | UInt8 | `[Ny,Nx]` | Validity of control nodes. |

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
| `grid_origin` | Finite Float64[2], target pixel coordinates | Required |
| `grid_spacing` | Finite positive Float64[2], target pixels | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Nodes are at grid_origin+(i*hx,j*hy). For target center p inside the closed node rectangle, use bilinear weights in the containing cell on absolute source-coordinate nodes. A boundary node or edge uses its nonzero weights only.

## Behavior

Mathematical support: **H(1 control cell)**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Nx,Ny>=2. Every nonzero required node must be valid; otherwise output invalid and zero. Outside the grid rectangle is invalid. There is no grid extrapolation or implicit boundary pin.

## Acceptance

An identity coordinate grid produces identity inside its domain. A constant translation in all node values produces that translation. At a node, its value is selected, with native conversion to MapD when the dtype differs; a zero-weight invalid neighbor has no effect.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
