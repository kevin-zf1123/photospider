---
spec_schema_version: 1
id: PRJ-08C
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: PRJ-08
function: encode_radial_log_depth
execution: tile
proposed_operation_keys:
  - transform.encode_radial_log_depth
---

# PRJ-08C: encode_radial_log_depth

Encode radial hit distances as normalized logarithmic depth.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ-08_raster_contract](PRJ-08_raster_contract.md), [PRJ_projection_contract](PRJ_projection_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `depth` | Float64 | `[H,W,S]` | Radial distance; hit depths lie in [near,far]; misses are zero when produced by rasterization. |
| `hit` | UInt8 | `[H,W,S]` | Per-sample mask, 0 or 1. |
| `near_far` | Float64 | `[2]` | Finite radial [near,far], 0<near<far. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `depth_code` | MapD | `[H,W,S]` | Normalized radial log depth; zero for a miss. |
| `valid` | UInt8 | `[H,W,S]` | Geometric validity under this member definition; 0 or 1. |

### Static parameters

| Parameter | Type / range | Default / binding |
| --- | --- | --- |
| `map_dtype` | Float32 or Float64 | Float64 |

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For each hit, compute 2*ln(depth/near)/ln(far/near)-1. The declared near_far is finite with 0<near<far, and hit depths lie in that closed interval. Output shape matches depth.

## Behavior

Mathematical support: **E**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

valid copies hit. A miss gives positive zero code without using the corresponding depth. This is an independent encoding of radial distance, not a modification to camera projection or visibility.

## Acceptance

Near encodes to -1, far to +1, and sqrt(near*far) to 0. A miss gives zero and valid=0 regardless of its stored depth.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
