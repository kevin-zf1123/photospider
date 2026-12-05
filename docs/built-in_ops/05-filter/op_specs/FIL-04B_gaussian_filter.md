---
spec_schema_version: 1
id: FIL-04B
kind: primitive
category: 05-filter
status: Proposed
document_maturity: D1_draft
implementation_status: implemented
parent_id: FIL-04
function: gaussian_filter
proposed_operation_keys:
- filter.gaussian_filter_strict
- filter.gaussian_filter_accelerated_apple_silicon
- filter.gaussian_filter_accelerated_x86_64
- filter.gaussian_filter_fast
numeric_reference: B+E
oracle_scope: mathematical_reference
research_sources:
- S03
- S25
---
# FIL-04B: gaussian_filter

Apply a separable Gaussian filter using the selected numerical profile.

Inherits [FIL-04](FIL-04_contract.md), the [FILTER common contract](FILTER_common_contract.md), [NUM](../../01-numeric/op_specs/NUM_common_contract.md) and [FMT](../../02-format-color/op_specs/FMT_common_contract.md).

## Interface

Operation keys: `filter.gaussian_filter_strict`, `filter.gaussian_filter_accelerated_apple_silicon`, `filter.gaussian_filter_accelerated_x86_64`, `filter.gaussian_filter_fast`.

Input port `input` selects a Result containing one tensor. Output port `output` publishes one Result tensor with the same complete sample shape, including batch axes. Color interpretation is explicit static configuration under the FMT contract. Raw numeric inputs do not reject NaN or infinity under a blanket finite-value rule.

### Parameters

Require `sigma_x/y`, `radius_x/y`, axes, boundary, and `cval`. Sigma controls weight decay; radius independently controls finite support. Zero sigma requires zero radius; positive sigma permits radius zero. Sigma and cval are finite; sigma and radii are nonnegative. The operation has no arbitrary bias and no constructor defaults.

`x_axis` and `y_axis` index the complete tensor sample shape, including the batch-axis prefix. For an RGBA sample shape `{N,L,H,W,4}`, use `y_axis=2` and `x_axis=3`.

## Mathematics

### Baked64 profiles

Treat `kx` and `ky` as exact binary64 constants. Return `RN_t(Σ ky*kx*I / ((Σky)(Σkx)))` with one final rounding. Boundary handling follows FIL-02A. This is not the result of filtering an already rounded intermediate Gaussian image. If both radii are zero, the output is an exact bit copy of the input.

The support is the Cartesian product of the nonzero 1D taps within the static radii after global boundary mapping; the kernel is derived static control data. Zero sigma only removes support on its own axis. There is no maximum sigma. Arithmetic follows FIL-02A.

### Native fast profile

`filter.gaussian_filter_fast` uses the parameters and ports above. For input dtype `T` (Float32 or Float64), construct symmetric taps independently for each axis using the [native FIL-04A profile](FIL-04A_gaussian_coefficients.md#native-fast-profile). Convert each raw tap to `T`. Sum the center and twice each positive-distance tap in binary64, divide each tap by the sum, and convert the normalized weights to `T`. Weights that round to zero contribute no sample.

Round the intermediate of each one-dimensional pass to `T`. When both effective radii are one, the logical width is 32 through 8192, and the logical height is at least three, apply the vertical pass first. All other shapes use the horizontal pass first. Choose the order from the complete logical image, including when evaluating a region or a strided plane.

A direct pass starts with the weighted center, then visits symmetric pairs in order of increasing distance. Add each pair in `T` and accumulate its weighted contribution using fused multiply-add. Use the configured global boundary on both axes and convert `cval` to `T`. A single-tap pass copies its input. A nonconstant extension on a length-one axis may be evaluated as an identity. Two zero radii preserve all input bits. Nonfinite samples contribute only through retained nonzero taps. Intermediate overflow and underflow follow native floating-point arithmetic.

On Apple Silicon with the single-threaded Accelerate backend available, effective radii from 9 through 64 on both axes, widths 128 through 8192 and heights 8 through 8192 use native-dtype matrix products for the two FIR passes when the full logical height is at least 64 or the full logical height times the sum of the effective radii exceeds 1536. The other shapes use the direct passes described above. Each matrix encodes the retained taps on diagonals. A region uses the same globally anchored blocks and matrix dimensions as the corresponding full-image computation. For a window containing a nonfinite or overflow-prone sample, or one small enough to risk a subnormal weighted term, accumulate that window from low to high coordinate with native fused multiply-add starting at positive zero. Apply the same rule to the vertical intermediate. Only retained taps participate in such windows. The block path returns positive zero for an exactly zero output.

## Acceptance

Verify exact preservation of constants and impulse reflection. Compare Float32 and Float64 results with a baked64 rational reference. Do not assert that two truncated blurs equal one blur with sigma `sqrt(s1²+s2²)`.

The straight-alpha reference cases belong to FIL-01D's fused color-window profile.

## References

[S03](../research-sources.md#s03), [S25](../research-sources.md#s25).
