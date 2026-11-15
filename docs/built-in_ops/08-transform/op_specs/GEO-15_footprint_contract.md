---
spec_schema_version: 1
id: GEO-15_footprint_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Raw mip, Jacobian and EWA footprints

Inherits the [common contract](TRANSFORM_common_contract.md) and [raw sampling contract](GEO_sampling_contract.md).

## Box pyramid

Level 0 copies the input. Repeatedly set `Wnext=ceil(W/2)`, `Hnext=ceil(H/2)` until 1x1, and use the area definition over the entire previous-level extent. Each level is stored in D before defining the next. The output Result has static members `level_0` through `level_(L-1)`, each `[Hl,Wl,C]`; all have the same D and C. Level tensors use local origin (0,0). Source coordinates supplied later are in the explicitly declared level-0 source_frame.

Odd sizes use actual extent ratios, not an assumed 2x2 block rule. A one-row input `[0,0,9]` gives `[0,6]`, then `[3]`. Each level preserves the full level-0 field of view; its coordinate transform uses Wl/W0 and Hl/H0.

## Explicit LOD sampling

Set `a=clamp(lod,0,L-1)`, `l=floor(a)`, `t=a-l`. In each participating level k, transform source point `(x,y)` to `((x-ox0)*Wk/W0,(y-oy0)*Hk/H0)`. Bilinearly sample that level with the selected integer boundary rules. Return `(1-t)*sample(l)+t*sample(l+1)`; if t=0 only l participates. At the top level there is no next-level access. Border and invalid_fill share D and C with every level. In_bounds is the conjunction over actual nonzero taps in participating levels. LOD is an explicit finite Float64 tensor; no implicit derivative estimate selects it.

## Finite-difference Jacobian

J has source-coordinate rows and target-coordinate columns: `J=[[dMx/dx,dMx/dy],[dMy/dx,dMy/dy]]`. Use a central difference `(M[i+1]-M[i-1])/2` in the interior, forward difference at the first sample and backward difference at the last. A singleton axis has derivative zero. Validity is the conjunction of masks for the actual difference stencil only. An interior center mask is not in its own central-difference stencil. A 1x1 map has the empty stencil, J=0 and valid=1 even if its sole map mask is zero. Invalid nonempty stencils produce J=0 and valid=0. There is no automatic seam wrap; a seam requires an appropriate mask or an externally supplied Jacobian.

## Base-level EWA

For J with singular values `sigma1>=sigma2>=0`, take the source-space principal axes U from `J*J^T`. With A=max_anisotropy, define `a=max(1,sigma1)`, `b=max(1,sigma2,a/A)`, and `C=U*diag(a*a,b*b)*U^T`. For each source sample center s and map point m, `r2=(s-m)^T*C^-1*(s-m)`. The support is strictly r2<1. Its weight is `exp(-2*r2)-exp(-2)`, normalized over the full finite support before applying integer boundary extension. Use identical weights for all raw channels.

`valid=map_valid && jacobian_valid`. Invalid queries copy invalid_fill and have in_bounds=0. For valid queries, in_bounds requires all unextended nonzero support taps inside the source. J=0 gives C=I; it becomes a single-tap copy only when m is exactly a source center. This member uses the base image only; it neither selects a mip level nor changes the kernel into a pixel-area integral.

## Acceptance

Check the odd-size pyramid above, constant preservation, explicit LOD endpoints, nonzero source origin, and anisotropic J with unequal singular values. Identity map derivatives give J=I on axes of length at least two; singleton derivatives are zero. A zero Jacobian at a source center selects that sample exactly. A support tap exactly at r2=1 has zero weight and is absent.

Sources: [S01, S09](../research-sources.md).
