---
spec_schema_version: 1
id: PRJ-08B
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: PRJ-08
function: resolve_raw_samples
execution: tile
proposed_operation_keys:
  - transform.resolve_raw_samples
---

# PRJ-08B: resolve_raw_samples

Resolve raw samples with an explicit background and independent geometric coverage.

Inherits the [common contract](TRANSFORM_common_contract.md) and [PRJ-08_raster_contract](PRJ-08_raster_contract.md), [PRJ_projection_contract](PRJ_projection_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `samples` | D | `[H,W,S,C]` | Raw per-sample channels; S comes from the common samples/hit static shape, S in {1,4,16,64}. |
| `hit` | UInt8 | `[H,W,S]` | Per-sample mask, 0 or 1. |
| `background` | D | `[H,W,C]` | Raw per-pixel channels, substituted for every miss. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `values` | D | `[H,W,C]` | Raw output channels; no implicit normalization or alpha processing. |
| `coverage` | D | `[H,W]` | Hit count/S, independent of all sample channels. |

### Static parameters

No static parameters.

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

For each channel, average hit samples and background substitutions over all S samples, exactly as defined in the raster contract. Coverage is hit count divided by S. S is one of 1,4,16,64.

## Behavior

Mathematical support: **S(samples per pixel)**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

Miss sample values are irrelevant; all-hit output is independent of background. All-miss output copies background and has coverage 0. All channels are ordinary raw data. Coverage shares D with values but depends only on hit.

## Acceptance

Two red vectors (1,0,0,1), two misses and zero background give (0.5,0,0,0.5), coverage 0.5. Check arbitrary channel count, a nonzero background, all hits and all misses.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
