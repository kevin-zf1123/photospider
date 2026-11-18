---
spec_schema_version: 1
id: GEO-01C
kind: workflow
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented_public_authoring_helper
clarification_status: complete
parent_id: GEO-01
function: reformat_canvas
execution: workflow
operation_keys: []
---

# GEO-01C: reformat_canvas

Compose aspect-aware fit, fill or stretch with an explicit raw sampler.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `source` | `values` | D7 (nearest); D (filtered) | `[Hs,Ws,C]` | Raw source channels. |
| `border` | Sole member | D7 (nearest); D (filtered) | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | Sole member | D7 (nearest); D (filtered) | `[C]` | Per-channel value selected for invalid sampling queries. |
| `jacobian` | Sole member | Float32/64 | `[Ho,Wo,2,2]` | Present only for GEO-15C; runtime Jacobian bound by the authoring workflow. |
| `jacobian_valid` | Sole member | UInt8 | `[Ho,Wo]` | Present only for GEO-15C; runtime 0/1 mask matching jacobian. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D7 (nearest); D (filtered) | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |
| `in_bounds` | UInt8 | `[Ho,Wo]` | All nonzero unextended sampling taps lie inside the source; invalid queries give 0. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `source_frame` | Canvas; extent matches the source | Required |
| `target_canvas` | Canvas; defines output extent and origin | Required |
| `mode` | fit, fill, stretch | Required |
| `align_x` | Finite Float64 in [0,1] | 0.5 |
| `align_y` | Finite Float64 in [0,1] | 0.5 |
| `map_dtype` | Float32 or Float64 | Float64 |
| `sampler_member` | Allowed primitive ID; see workflow definition | Required |
| `sampler_parameters` | Only the sampler-specific fields listed in Behavior; fixed workflow bindings are excluded | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

### Public authoring binding

Declared in `photospider/ops/transform.hpp`:

```cpp
Result<WorkflowNodeOutput> ps::transform::reformat_canvas(
    WorkflowDocument& document, WorkflowInput source, WorkflowInput border,
    WorkflowInput invalid_fill, const ReformatOptions& options,
    std::optional<JacobianInputs> jacobian = {});
```

`ReformatOptions` binds both Canvas records, mode, alignment, MapD and the
explicit `SamplerOptions`. `JacobianInputs` binds the runtime Jacobian and its
validity mask exactly when GEO-15C is selected. The map stage is
`transform.make_reformat_map`; its parameters are source_frame, target_canvas,
mode, align_x, align_y and map_dtype. GEO-01C itself has no operation key.

## Mathematics

Let source extent/aspect be Ws,Hs,as and output be Wo,Ho,ao. For fit use `k=min(Wo*ao/(Ws*as),Ho/Hs)`; for fill use max. Content extent in target pixels is `cw=k*Ws*as/ao`, `ch=k*Hs`; offset is `((Wo-cw)*align_x,(Ho-ch)*align_y)`. A target point p maps to `source_origin + (p-target_origin-offset)*(Ws/cw,Hs/ch)`. In fit, a point outside the half-open content rectangle [left,left+cw) x [top,top+ch) is invalid and selects invalid_fill. Fill uses the same formula with cropped content. Stretch maps axes independently across the complete extents.

Generate the map in MapD, then invoke the selected sampler: GEO-06A, GEO-06B or GEO-15C. Nearest permits D7; filtered and EWA require D. Source, border, invalid_fill and values share that choice. EWA requires explicit jacobian and jacobian_valid bindings; this workflow does not invent a footprint or LOD.

### Current mathematical algorithm

The implementation compares `Wo*ao*Hs` and `Ho*as*Ws` as exact products of the stored binary aspect values and integer extents to select the limiting axis. For one axis, let the source length, target length, source origin and alignment be \(S,T,O,A\), and choose positive dyadic values \(U,V\) such that \(S/\mathrm{content\_extent}=U/V\).

| Axis case | \(U\) | \(V\) |
| --- | --- | --- |
| Stretch or the limiting axis | \(S\) | \(T\) |
| X when height limits the content | \(H_s a_o\) | \(H_o a_s\) |
| Y when width limits the content | \(W_s a_s\) | \(W_o a_o\) |

For target-local pixel index \(i\), the implementation evaluates:

\[
R(i)=(2i+1)U+2A(SV-TU),\qquad
q(i)=\frac{R(i)+2OV}{2V}.
\]

Fit validity is the exact half-open predicate \(0\le R(i)<2SV\). Since \(R(i)\) increases with \(i\), its valid indices form a contiguous half-open integer interval. Alignment and aspect values retain their stored binary values in this predicate.

The coordinate algorithm reduces common powers of two when the resulting integer numerator and denominator are exactly representable in Float64. It evaluates that quotient directly; Float32 midpoint cases receive a direct exact-ratio conversion to avoid double rounding. Other ordinary coordinates use floating evaluation with an enclosing error interval. If its endpoints can select different integer or half-integer sampling intervals after conversion to MapD, the implementation evaluates the exact ratio before conversion. This profile preserves the content classification and sampling branches while retaining the inherited numerical acceptance contract.

## Behavior

Mathematical support: **R**. Execution classification: **workflow**. Output regions use the same global definition as the whole result.

The jacobian and jacobian_valid ports exist only when GEO-15C is selected. The output masks are the selected sampler results. There is no implicit dtype conversion. Pixel-aspect correction occurs in this map only.
The workflow fixes the sampler's source_frame to its own source_frame, source/border/invalid_fill to the matching outer inputs, and map/map_valid to the generated map stage. These bindings cannot be overridden. sampler_parameters contains only boundary_x,boundary_y for GEO-06A; additionally kernel,cubic_parameters for GEO-06B; or, for GEO-15C in GEO-01C only, boundary_x,boundary_y,max_anisotropy. The only extra dynamic sampler inputs are the explicit EWA Jacobian ports in GEO-01C.

## Acceptance

A square source fitted into a target twice as wide and of equal aspect has centered side margins at alignment 0.5; fill crops vertically. Stretch covers the full target. Nonzero origins translate the same local fit result.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
