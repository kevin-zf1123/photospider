---
spec_schema_version: 1
id: GEO-12C
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-12
function: make_logpolar_map
execution: tile
proposed_operation_keys:
  - transform.make_logpolar_map
---

# GEO-12C: make_logpolar_map

Map log-polar output centers into a cartesian source.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-12_polar_contract](GEO-12_polar_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `center` | Float64 | `[2]` | Finite global x,y center, in pixels of the declared domain. |
| `radial_bounds` | Float64 | `[2]` | Finite [rmin,rmax], in cartesian pixels; linear/log ranges differ. |
| `theta0_degree` | Float64 | `[1]` | Finite clockwise angular seam from +x, in degrees. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `map` | MapD | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `cartesian_canvas` | Canvas; cartesian domain | Required |
| `polar_canvas` | Canvas; radial x and angular y domain | Required |
| `map_dtype` | Float32 or Float64 | Float64 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use local fractions of polar_canvas and the forward radius/angle formulas in the polar contract. Output extent is polar_canvas; map coordinates are in cartesian_canvas. Log radius requires 0<rmin<rmax.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

All polar output centers are valid for legal radial bounds. Whether mapped positions lie inside the cartesian image is left to the sampler. The angle covers one full turn, and no theta_end parameter is implied.

## Acceptance

Check inverse(forward(u,v)) away from the angular seam. Closed radial endpoints are accepted. At radius sqrt(rmin*rmax), u=0.5.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
