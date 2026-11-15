---
spec_schema_version: 1
id: GEO-05B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-05
function: solve_corner_pin
execution: whole
proposed_operation_keys:
  - transform.solve_corner_pin
---

# GEO-05B: solve_corner_pin

Find the projective transform for four paired point correspondences.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `source_points` | Float64 | `[4,2]` | Finite paired source-frame points. |
| `target_points` | Float64 | `[4,2]` | Finite paired target-frame points. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `H` | Float64 | `[3,3]` | Finite nonsingular homography with the member direction/scale convention. |

### Static parameters

No static parameters.

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Find the nonsingular H such that each target homogeneous point is proportional to H times its paired source point. Each set contains four distinct points with no three collinear. Pair order may be arbitrary. Normalize H by its first nonzero coefficient in row-major order so that this coefficient is +1; h22 is not forced to 1.

## Behavior

Mathematical support: **W**. Execution classification: **whole**. Output regions use the same global definition as the whole result.

This is the exact four-correspondence mathematical problem, evaluated in native FP64. It performs no fitting to more points or outlier rejection. The normalized coefficients must be representable; ill-conditioned finite results are assessed by reprojection residual.

## Acceptance

Equal source/target squares give identity after normalization. A known nonsingular homography with h22=0 must be recoverable up to the specified scale and reproduce all four target points.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
