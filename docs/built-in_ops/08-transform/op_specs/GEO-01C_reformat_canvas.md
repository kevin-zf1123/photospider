---
spec_schema_version: 1
id: GEO-01C
kind: workflow
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-01
function: reformat_canvas
execution: workflow
proposed_operation_keys: []
---

# GEO-01C: reformat_canvas

Compose aspect-aware fit, fill or stretch with an explicit raw sampler.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `source` | D7 (nearest); D (filtered) | `[Hs,Ws,C]` | Raw source channels. |
| `border` | D7 (nearest); D (filtered) | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | D7 (nearest); D (filtered) | `[C]` | Per-channel value selected for invalid sampling queries. |
| `jacobian` | Float32/64 | `[Ho,Wo,2,2]` | Present only for GEO-15C; runtime Jacobian bound by the authoring workflow. |
| `jacobian_valid` | UInt8 | `[Ho,Wo]` | Present only for GEO-15C; runtime 0/1 mask matching jacobian. |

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

## Mathematics

Let source extent/aspect be Ws,Hs,as and output be Wo,Ho,ao. For fit use `k=min(Wo*ao/(Ws*as),Ho/Hs)`; for fill use max. Content extent in target pixels is `cw=k*Ws*as/ao`, `ch=k*Hs`; offset is `((Wo-cw)*align_x,(Ho-ch)*align_y)`. A target point p maps to `source_origin + (p-target_origin-offset)*(Ws/cw,Hs/ch)`. In fit, a point outside the half-open content rectangle [left,left+cw) x [top,top+ch) is invalid and selects invalid_fill. Fill uses the same formula with cropped content. Stretch maps axes independently across the complete extents.

Generate the map in MapD, then invoke the selected sampler: GEO-06A, GEO-06B or GEO-15C. Nearest permits D7; filtered and EWA require D. Source, border, invalid_fill and values share that choice. EWA requires explicit jacobian and jacobian_valid bindings; this workflow does not invent a footprint or LOD.

## Behavior

Mathematical support: **R**. Execution classification: **workflow**. Output regions use the same global definition as the whole result.

The jacobian and jacobian_valid ports exist only when GEO-15C is selected. The output masks are the selected sampler results. There is no implicit dtype conversion. Pixel-aspect correction occurs in this map only.
The workflow fixes the sampler's source_frame to its own source_frame, source/border/invalid_fill to the matching outer inputs, and map/map_valid to the generated map stage. These bindings cannot be overridden. sampler_parameters contains only boundary_x,boundary_y for GEO-06A; additionally kernel,cubic_parameters for GEO-06B; or, for GEO-15C in GEO-01C only, boundary_x,boundary_y,max_anisotropy. The only extra dynamic sampler inputs are the explicit EWA Jacobian ports in GEO-01C.

## Acceptance

A square source fitted into a target twice as wide and of equal aspect has centered side margins at alignment 0.5; fill crops vertically. Stretch covers the full target. Nonzero origins translate the same local fit result.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
