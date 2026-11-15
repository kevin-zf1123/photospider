---
spec_schema_version: 1
id: GEO-15A
kind: primitive
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
parent_id: GEO-15
function: build_box_mip_pyramid
execution: tile
proposed_operation_keys:
  - transform.build_box_mip_pyramid
---

# GEO-15A: build_box_mip_pyramid

Build a static raw box mip pyramid over the full image extent.

Inherits the [common contract](TRANSFORM_common_contract.md) and [GEO-15_footprint_contract](GEO-15_footprint_contract.md), [GEO_sampling_contract](GEO_sampling_contract.md).

## Interface

### Inputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `source` | D | `[H,W,C]` | Raw source channels. |

### Outputs

| Name | Dtype | Shape | Meaning |
| --- | --- | --- | --- |
| `level_0 ... level_(L-1)` | D | `[Hl,Wl,C] for each l` | Separate statically named Tensor members of one Result; level 0 is source shape. |

### Static parameters

No static parameters.

Parameter types and defaults inherit the [shared parameter rules](TRANSFORM_common_contract.md#shared-parameters). Tensor inputs are runtime values. Structural shape constraints and unchecked numeric premises follow the common contract.

## Mathematics

Level 0 copies source. Repeatedly halve width/height with ceiling and area-resize the complete previous level until 1x1. Output members level_0..level_(L-1) and their extents are inferred statically; all share source dtype D and C.

## Behavior

Mathematical support: **S, H(level footprint)**. Execution classification: **tile**. Output regions use the same global definition as the whole result.

The output is a Result with statically named tensors, not a variable-size collection. Each level uses local origin (0,0), with the original field of view retained through its exact extent ratio. Each level is stored in D before the next one is defined.

## Acceptance

A row [0,0,9] gives [0,6] then [3]. A 1x1 input has only level_0. Check constant preservation and unequal odd extents.


Use the [common acceptance tolerances](TRANSFORM_common_contract.md#acceptance), exact discrete branches and bit-preserving copies where specified. A small analytic reference case is not a claim of complete runtime conformance.

## References

[Research sources](../research-sources.md) and [independent mathematical oracles](../../../../oracle/ops/08-transform/README.md). Shared and family contracts identify the relevant source formulas. No third-party binary compatibility is implied.
