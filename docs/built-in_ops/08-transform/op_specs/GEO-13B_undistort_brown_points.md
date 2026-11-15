---
spec_schema_version: 1
id: GEO-13B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-13
function: undistort_brown_points
execution: tile
proposed_operation_keys:
  - transform.undistort_brown_points
---

# GEO-13B: undistort_brown_points

Find the unique regular undistorted preimage over a declared Brown domain.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-13_lens_contract](GEO-13_lens_contract.md), [GEO_warp_contract](GEO_warp_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `distorted_points` | D | `[N,2]` | Finite normalized distorted queries; not restricted by the root-domain rectangle. |
| `coefficients` | Float64 | `[K]` | Finite [k1,k2,p1,p2,k3] for brown5 (K=5); append k4,k5,k6 for rational8 (K=8). |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `undistorted_points` | D | `[N,2]` | Unique regular normalized preimage, or zero. |
| `valid` | UInt8 | `[N]` | Geometric validity under this member definition; 0 or 1. |
| `reason` | UInt8 | `[N]` | 0 unique regular; 1 no preimage; 2 multiple/continuum; 3 singular/orientation. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `model` | brown5, opencv_rational8 | Required |
| `domain_rectangle` | Finite Float64[4], [xmin,xmax,ymin,ymax], increasing axis bounds | Required for Brown |
| `orientation` | positive or any_nonzero | positive |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use brown5 or opencv_rational8 and search all undistorted points in domain_rectangle whose forward Brown value equals each distorted query. Apply the global reason table from the warp contract to this continuous model.

## Behavior

Mathematical support: **E, W(domain)**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

The rectangle bounds candidate roots, not the query. Rational denominator is nonzero throughout the search domain as a caller premise. No root, multiple roots and a singular/orientation-rejected unique root are different results. An incomplete solve reports NotConverged.

## Acceptance

Zero coefficients invert to identity for queries whose root is in-domain and reason 1 otherwise. Include a query outside the rectangle with a valid root inside, and separate radial multiple-root and unique-mirrored cases. Full tangential inversion remains part of this contract even where the supplied reference has limited coverage.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
