---
spec_schema_version: 1
id: GEO-05C
kind: workflow
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-05
function: warp_corner_pin
execution: workflow
proposed_operation_keys: []
---

# GEO-05C: warp_corner_pin

Compose four-point homography solving and raw sampling.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `source` | D7 (nearest); D (filtered) | `[Hs,Ws,C]` | Raw source channels. |
| `source_points` | Float64 | `[4,2]` | Finite paired source-frame points. |
| `target_points` | Float64 | `[4,2]` | Finite paired target-frame points. |
| `border` | D7 (nearest); D (filtered) | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | D7 (nearest); D (filtered) | `[C]` | Per-channel value selected for invalid sampling queries. |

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
| `map_dtype` | Float32 or Float64 | Float64 |
| `sampler_member` | Allowed primitive ID; see workflow definition | Required |
| `sampler_parameters` | Only the sampler-specific fields listed in Behavior; fixed workflow bindings are excluded | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Compose GEO-05B -> GEO-05A with direction=forward -> GEO-06A or GEO-06B. Source and target point pairs have the meanings specified by the solver. Nearest allows D7; filtered requires D. All source/fill/value tensors share that dtype.

## Behavior

Mathematical support: **R**. Execution classification: **workflow**. Output regions use the same global definition as the whole result.

The workflow exposes the sampler masks and does not introduce an independent homography convention. Invalid horizon points select invalid_fill.
The workflow fixes the sampler's source_frame to its own source_frame, source/border/invalid_fill to the matching outer inputs, and map/map_valid to the generated map stage. These bindings cannot be overridden. sampler_parameters contains only boundary_x,boundary_y for GEO-06A; additionally kernel,cubic_parameters for GEO-06B; or, for GEO-15C in GEO-01C only, boundary_x,boundary_y,max_anisotropy. The only extra dynamic sampler inputs are the explicit EWA Jacobian ports in GEO-01C.

## Acceptance

Identical four-point sets with nearest produce identity. A nontrivial corner pin agrees with the same explicitly supplied solved H and sampler.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
