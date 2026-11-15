---
spec_schema_version: 1
id: GEO-14B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-14
function: sample_chart_seam
execution: tile
proposed_operation_keys:
  - transform.sample_chart_seam
---

# GEO-14B: sample_chart_seam

Sample raw image faces with explicit spherical seam rules.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ_projection_contract](PRJ_projection_contract.md), [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `source_faces` | D | `[F,Hs,Ws,C]` | Raw channels on the fixed chart faces; explicit face_canvas. |
| `map` | Float32/64 | `[Ho,Wo,2]` | Absolute source pixel coordinates in x,y order. |
| `face` | Int64 | `[Ho,Wo]` | Discrete chart face index; invalid project outputs use -1. |
| `map_valid` | UInt8 | `[Ho,Wo]` | Explicit map mask, 0 or 1. |
| `invalid_fill` | D | `[C]` | Per-channel value selected for invalid sampling queries. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D | `[Ho,Wo,C]` | Raw output channels; no implicit normalization or alpha processing. |
| `valid` | UInt8 | `[Ho,Wo]` | Geometric validity under this member definition; 0 or 1. |
| `in_bounds` | UInt8 | `[Ho,Wo]` | No boundary extension and no face transport was needed; invalid queries give 0. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `face_canvas` | Canvas; one face, matching the associated chart tensor | Required |
| `chart` | equirectangular, cubemap, dual_stereographic | Required |
| `kernel` | Explicit member subset; see Mathematics | Required |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Choose chart=equirectangular, cubemap or dual_stereographic. F is respectively 1,6,2. Kernel is nearest or linear; dual permits nearest only. Follow the chart-specific wrap, clamp and face-transport rules in the projection contract. Every nonzero tap uses the same weight for all channels.

## Behavior

Mathematical support: **R**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

face_canvas extent matches source_faces; only cubemap requires square faces. map_valid=0 returns invalid_fill and zero observations. For dual, both the query and selected pixel center must be in the normalized disk. Face values for valid queries are discrete indices in the chart range. No border input or implicit color processing is present.

## Acceptance

A constant set of cube faces stays constant across seams. Verify a bilinear cube tap transported onto an adjacent face with its original weight. The 4x4 dual query (0.6,0.6) is invalid because its nearest center is outside the disk. Include a rectangular dual face.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
