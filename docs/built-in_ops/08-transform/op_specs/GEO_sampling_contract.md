---
spec_schema_version: 1
id: GEO_sampling_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Raw reconstruction and boundary sampling

Inherits the [common contract](TRANSFORM_common_contract.md). Every channel uses the same geometric weights independently.

## Point reconstruction

For source x-coordinate `x`, let `t=x-ox-1/2`. Nearest chooses `i=floor(t+1/2)=floor(x-ox)`. A midpoint chooses the larger index, including for negative coordinates. Apply the y rule independently. Nearest copies the selected source or constant-border value.

For filtered reconstruction, use the following even kernels with `r=abs(z)`:

| Kernel | Definition |
| --- | --- |
| linear | `max(1-r,0)` |
| keys_a, 0 <= r < 1 | `(a+2)r^3-(a+3)r^2+1` |
| keys_a, 1 <= r < 2 | `a*r^3-5a*r^2+8a*r-4a` |
| mitchell_bc, 0 <= r < 1 | `((12-9B-6C)r^3+(-18+12B+6C)r^2+6-2B)/6` |
| mitchell_bc, 1 <= r < 2 | `((-B-6C)r^3+(6B+30C)r^2+(-12B-48C)r+8B+24C)/6` |
| lanczos2 / lanczos3 | `sincpi(z)*sincpi(z/a)` for r<a, with a=2 / 3 |

Every kernel is zero outside its listed support. `sincpi(0)=1`; nonzero integer zeros of sinc are exact support zeros. `sincpi(z)=sin(pi*z)/(pi*z)` elsewhere. Zero-weight taps are omitted. For cubic kernels, a tap at an interior polynomial root contributes neither to the support mask nor to the result, including when its sample is NaN. A nonzero lobe adjacent to a root retains its sign and participates in boundary classification and nonfinite propagation. Keys uses a in [-1,0]. Mitchell uses nonnegative B,C with B+2C=1, interpreted with native floating precision.

For each axis, form weights `K((x-(ox+i+1/2))/s)` over the complete finite support in the unbounded integer grid, then normalize by their sum. A valid selected kernel/position has a positive normalization sum. The 2-D weights are the products of the normalized x and y weights. Remap fixes s=1. Resize with antialias=true uses `sx=max(1,Ws/Wo)`, `sy=max(1,Hs/Ho)`; false uses s=1. Native separable evaluation is permitted; no exact intermediate or final rounding is prescribed.

## Area reconstruction

Map each output pixel's full boundary rectangle to source coordinates. A source cell contributes `area(cell intersection R)/area(R)`. The denominator is the complete footprint area, including any portion outside the source. This definition supports arbitrary scale ratios and enlargement. Area is a piecewise-constant cell integral, not a point-sampled approximation.

## Integer boundary extension

Boundary extension is applied to each nonzero integer tap, after support construction. It does not clamp or wrap the continuous query first. For length N>=1 and tap i:

| Mode | Index rule |
| --- | --- |
| constant | An out-of-range index selects `border[c]` |
| clamp | `min(max(i,0),N-1)` |
| wrap | Nonnegative `i mod N` |
| reflect_edge | r=`i mod (2N)`; r if r<N, otherwise 2N-1-r |
| reflect_101 | 0 for N=1; otherwise r=`i mod (2(N-1))`; r if r<N, otherwise 2(N-1)-r |

The x and y modes are independent. If either axis selects the constant sentinel, that 2-D tap uses border. There is no implicit transparent color, destination-preserving outlier rule, or alpha channel.

## Sampler observations

For ordinary remap, `valid=map_valid`. When map_valid=0, values copy `invalid_fill`, valid=0 and in_bounds=0; map and source sample values are irrelevant. Otherwise `in_bounds` is 1 exactly when every nonzero, unextended tap lies inside the source index rectangle. Partial out-of-bounds sampling may have valid=1 and in_bounds=0. `border` is for geometric sampling outside the image; `invalid_fill` is for an invalid query. They are independent required inputs.

`valid` does not describe alpha or coverage. A valid-only remap result depends on its mask, and in_bounds depends on geometry and kernel support, not the source channel values. Special chart and EWA validity rules are stated in their contracts.

## Acceptance

A 2x2 scalar image `[0,2;4,6]` sampled linearly at (1,1) with origin 0 gives 3. A one-row source `[1,2]` padded one cell on each side gives `[9,1,2,9]` with constant border 9, `[1,1,2,2]` with reflect_edge, and `[2,1,2,1]` with reflect_101. Equal weights on `(1,0,0,1)` and `(0,0,1,0)` give `(0.5,0,0.5,0.5)`; channel 3 has no special meaning. A negative-lobe filter may produce values outside the input range and must not clamp them.

Sources: [S01, S03, S04](../research-sources.md).
