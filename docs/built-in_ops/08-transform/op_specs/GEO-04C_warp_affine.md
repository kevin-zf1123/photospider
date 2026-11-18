---
spec_schema_version: 1
id: GEO-04C
kind: workflow
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: implemented_public_authoring_helper
clarification_status: complete
parent_id: GEO-04
function: warp_affine
execution: workflow
operation_keys: []
---

# GEO-04C: warp_affine

Apply an affine map using an explicitly selected raw sampler.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Input role | Tensor member | Dtype | Shape | Meaning |
| --- | --- | --- | --- | --- |
| `source` | `values` | D7 (nearest); D (filtered) | `[Hs,Ws,C]` | Raw source channels. |
| `matrix` | Sole member | Float32/64 | `[2,3]` | Finite affine coefficients; source/target direction is explicit. |
| `border` | Sole member | D7 (nearest); D (filtered) | `[C]` | Per-channel constant used only by constant boundary extension. |
| `invalid_fill` | Sole member | D7 (nearest); D (filtered) | `[C]` | Per-channel value selected for invalid sampling queries. |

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
| `direction` | Member-specific direction enum; see Mathematics | Required |
| `sampler_member` | Allowed primitive ID; see workflow definition | Required |
| `sampler_parameters` | Only the sampler-specific fields listed in Behavior; fixed workflow bindings are excluded | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

### Public authoring binding

Declared in `photospider/ops/transform.hpp`:

```cpp
Result<WorkflowNodeOutput> ps::transform::warp_affine(
    WorkflowDocument& document, WorkflowInput source, WorkflowInput matrix,
    WorkflowInput border, WorkflowInput invalid_fill,
    const WarpAffineOptions& options);
```

`WarpAffineOptions` binds source_frame, target_canvas, direction, MapD and the
explicit `SamplerOptions`. Expansion produces GEO-04A followed by GEO-06A or
GEO-06B; both sampler map ports reference the generated Result's map and valid
Tensor members. GEO-04C itself has no operation key.

## Mathematics

Compose GEO-04A with either GEO-06A or GEO-06B. The generated MapD map and valid mask feed the sampler. Direction has the GEO-04A matrix meaning. Nearest allows D7; filtered requires D. Source, border, invalid_fill and values have the same dtype.

## Behavior

Mathematical support: **R**. Execution classification: **workflow**. Output regions use the same global definition as the whole result.

This is an authoring workflow with no independent operation key. Sampler parameters include its explicit boundary and, when applicable, kernel choices.
The workflow fixes the sampler's source_frame to its own source_frame, source/border/invalid_fill to the matching outer inputs, and map/map_valid to the generated map stage. These bindings cannot be overridden. sampler_parameters contains only boundary_x,boundary_y for GEO-06A; additionally kernel,cubic_parameters for GEO-06B; or, for GEO-15C in GEO-01C only, boundary_x,boundary_y,max_anisotropy. The only extra dynamic sampler inputs are the explicit EWA Jacobian ports in GEO-01C.

## Acceptance

Identity affine plus nearest is a bit-preserving identity. A nonzero translation agrees with the corresponding explicit map and raw sampler, including border and in_bounds.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
