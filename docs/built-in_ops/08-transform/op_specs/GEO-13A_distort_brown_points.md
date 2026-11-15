---
spec_schema_version: 1
id: GEO-13A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-13
function: distort_brown_points
execution: tile
proposed_operation_keys:
  - transform.distort_brown_points
---

# GEO-13A: distort_brown_points

Distort normalized pinhole points using a named Brown model.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-13_lens_contract](GEO-13_lens_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `points` | D | `[N,2]` | Finite normalized undistorted pinhole coordinates. |
| `coefficients` | Float64 | `[K]` | Finite [k1,k2,p1,p2,k3] for brown5 (K=5); append k4,k5,k6 for rational8 (K=8). |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `points_out` | D | `[N,2]` | Normalized distorted coordinates, or zero for invalid points. |
| `valid` | UInt8 | `[N]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `model` | brown5, opencv_rational8 | Required |
| `domain_rectangle` | Finite Float64[4], [xmin,xmax,ymin,ymax], increasing axis bounds | Required for Brown |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Model is brown5 (K=5 coefficients) or opencv_rational8 (K=8). Apply the complete radial and tangential formulas in the lens contract. Input/output point dtype is D; coefficients are Float64.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

A point outside the closed undistorted domain_rectangle or at a zero rational denominator is invalid and zero. A negative denominator is allowed. No K matrix or pixel-center offset is applied.

## Acceptance

Zero coefficients are identity inside the domain. brown5 k1=1 at (1,0) gives (2,0). Include nonzero p1,p2 so tangential terms and coefficient order are exercised.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
