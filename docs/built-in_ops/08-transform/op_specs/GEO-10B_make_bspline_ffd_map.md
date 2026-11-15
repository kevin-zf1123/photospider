---
spec_schema_version: 1
id: GEO-10B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-10
function: make_bspline_ffd_map
execution: tile
proposed_operation_keys:
  - transform.make_bspline_ffd_map
---

# GEO-10B: make_bspline_ffd_map

Construct a displacement map from a uniform cubic B-spline lattice.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `displacements` | Float32/64 | `[Ny,Nx,2]` | Finite displacement coefficients in source pixel coordinates. |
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

For `u=(px-gx)/hx`, i=floor(u), t=u-i, use the four weights

`[(1-t)^3, 3t^3-6t^2+4, -3t^3+3t^2+3t+1, t^3]/6`

on lattice columns i-1 through i+2; use the same rule in y. Output `M(p)=p+sum(Bx*By*displacements)`. The full 4x4 index support must lie in the lattice. The lattice values are displacement coefficients, not interpolating handles.

## Behavior

Mathematical support: **H(4x4 control nodes)**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Nx,Ny>=4. Incomplete index support is invalid. Within complete support, validity is the conjunction of masks with nonzero basis weight. There is no clamping or added zero lattice outside the supplied extent.

## Acceptance

A complete all-zero lattice gives identity in its supported region. A constant displacement lattice gives a constant translation because the basis sums to 1. The outer unsupported band is invalid.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
