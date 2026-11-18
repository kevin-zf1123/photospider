---
spec_schema_version: 1
id: GEO-04B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
clarification_status: complete
parent_id: GEO-04
function: build_affine_matrix
execution: whole
operation_keys:
  - transform.build_affine_matrix
---

# GEO-04B: build_affine_matrix

Construct an affine matrix from geometric controls.

Inherits the [common contract](TRANSFORM_common_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `pivot` | Sole member | Float64 | `[2]` | Finite pivot coordinates in pixels. |
| `translation` | Sole member | Float64 | `[2]` | Finite x,y translation in pixels. |
| `scale` | Sole member | Float64 | `[2]` | Finite component scale factors. |
| `shear` | Sole member | Float64 | `[2]` | Finite x,y shear slopes, not angles. |
| `angle_degree` | Sole member | Float64 | `[1]` | Finite clockwise angle in degrees. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `matrix` | Float64 | `[2,3]` | Finite affine coefficients; source/target direction is explicit. |

### Static parameters

No static parameters.

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Use homogeneous column vectors and rightmost-first composition:

`A=T(translation)*T(pivot)*R_clockwise(angle)*ShY(hy)*ShX(hx)*S(sx,sy)*T(-pivot)`.

`ShX(hx)=[[1,hx,0],[0,1,0],[0,0,1]]`, `ShY(hy)=[[1,0,0],[hy,1,0],[0,0,1]]`. Shear values are dimensionless slopes; angle_degree is converted to radians. Return the first two rows of A as Float64.

## Behavior

Mathematical support: **W**. Execution classification: **whole**. Output regions use the same global definition as the whole result.

Controls are finite. Zero and negative scale are allowed; this constructor does not require the resulting matrix to be invertible. Pivot and translation use the same pixel coordinate frame.

## Acceptance

Zero translation, zero angle/shear and unit scale give identity. With pivot 0, hx=1, hy=2 and no other transform, (1,1) becomes (2,5), fixing shear order.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
