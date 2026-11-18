---
spec_schema_version: 1
id: TRANSFORM_common_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Transform common contract

## Scope and inheritance

These specifications define Photospider's native geometry, raw resampling, projection and nearest-surface raster operations. A member overrides its family contract, which overrides this contract. The [foundation contract](../../00-foundation/contracts.md#unchecked-执行边界) supplies the structural and unchecked execution boundary. Algorithm definitions here are authoritative; external references do not establish binary or visual compatibility with another product.

All image channels are independent raw numbers. No channel count, channel position or value implies color, alpha, coverage, a normal, or a displacement vector. Color conversion, alpha association and division, channel extraction and semantic normalization belong to explicit surrounding operations. In particular, filtering a fourth channel never changes the weights used for any other channel.

## Results, tensors and types

Each ordinary input port accepts a Result. Input tables list roles in binding order. In tables with a **Tensor member** column, a key selects that member of the Result, and **Sole member** selects the only Tensor regardless of its key. An upstream Result may supply additional members when the port selects by key. In other input tables the listed name identifies the required Tensor unless the member specification gives a different binding.

Each output name denotes a Tensor member of the output Result. Unless a member states a static conditional expansion, every listed input is required, including a border or fill whose values are unused in a particular evaluation. There are no implicit casts or implicit constant inputs. A named pyramid is one Result with statically named Tensor members, not a new runtime collection type. Authoring bindings describe a finite workflow expansion and are not runtime tensors.

| Symbol | Definition |
| --- | --- |
| `D7` | One common dtype chosen from UInt8, UInt16, Int8, Int16, Int64, Float32, Float64 |
| `D` | One common dtype chosen from Float32, Float64 |
| `Float32/64` | Either floating dtype, independently chosen for that port |
| `MapD` | Float32 or Float64 selected by static `map_dtype`; default Float64 |
| UInt8 mask | Values 0 or 1; never an alpha value |
| `H,W,C,N` | Positive static extents unless a member explicitly permits zero |

Repeated `D` or `D7` within a member is the same dtype. Images use `[H,W,C]`; vectors use `[H,W,2]` in x,y order; point lists use `[N,K]` with K components per point. Spatial arrays use row y, column x. Static shape relationships are part of the interface. Numeric payload constraints, including valid mask values and finite geometry, are caller preconditions, not requirements to scan or reject payloads at runtime.

## Coordinates and explicit frames

A `Canvas` is a static record `{origin: Int64[2], extent: Int64[2], pixel_aspect: Float64}`. Extent order is width,height; both extents are positive. Pixel aspect is a finite positive width/height ratio and defaults to 1 when constructing the record. Origin and extent are required. `source_frame`, `target_canvas`, `face_canvas`, `outer_canvas`, `map_canvas`, `cartesian_canvas` and `polar_canvas` all use this record. A frame's extent must match its associated tensor. Frames are explicit parameters; no coordinates or color semantics are inferred from Tensor metadata.

The source cell at array index `(j,i)` occupies `[ox+i,ox+i+1] × [oy+j,oy+j+1]`; its center is `(ox+i+1/2,oy+j+1/2)`. Coordinates increase right and down. Coordinates are in pixels of the declared frame, not normalized UV. Angles supplied in degrees use radians in trigonometric formulas. Positive planar angles are clockwise in this y-down frame:

`R(a) = [[cos(a),-sin(a)],[sin(a),cos(a)]]`.

Pixel aspect changes geometry only where the member explicitly uses it, notably reformat. It does not silently rescale matrices, displacements, camera intrinsics, or sampling distances. Different frame coordinate systems require an explicit transformation. A map normally takes a target center to an absolute source coordinate. Forward fields remain forward until explicitly inverted; labeling a field never changes its values.

Output tensors have the exact static shapes in their tables. Invalid geometric coordinates, vectors, Jacobians and barycentrics are positive zero unless a member states otherwise. A map may legitimately point outside an image: its geometric validity and the sampler's `in_bounds` are distinct.

## Native floating-point behavior

Floating arithmetic uses native FP32 or FP64. FP64 outputs must not be computed by silently reducing all arithmetic to FP32. Higher precision intermediates are permitted. The formulas specify the mathematical result and the discrete branches; they do not prescribe exact arithmetic, correctly rounded transcendental functions, a single final rounding, a reduction order, or hardware-specific profiles.

Copy, permutation and nearest selection preserve the selected value's bits when input and output dtypes are equal, including signed zero and NaN payloads. Where an interface explicitly selects a different output dtype (such as MapD for a control-node or handle hit), perform a native conversion to that dtype; bit preservation across different dtypes is not required. A weighted sum with exactly one weight of 1 and no other nonzero weights is also a copy. Zero-weight terms are absent from the mathematical expression and do not introduce `0*Inf` or `0*NaN`. General raw floating arithmetic follows the native IEEE categories: NaN propagates, incompatible infinite contributions produce NaN, and finite overflow may produce signed infinity. Payload selection and the sign of an arithmetic zero are unspecified. Results are not clamped to a color or alpha range.

Geometry controls and coordinates are finite where consumed. Legitimate geometric exclusions produce the member's validity result. Overflow or an incomplete numerical solve cannot be reported as a proven hole, a unique inverse or a successful finite coordinate. Such evaluation reports `ArithmeticOverflow` or `NotConverged`, as applicable; these are outcome categories, not new public exception types. Numeric precondition violations have no specified result under the unchecked contract.

## Mathematical support and execution classification

`E` means the corresponding sample or point; `H(r)` a finite neighborhood; `R` arbitrary source locations selected by a map; `W` a complete input/control set; `S` an ordered reduction or recurrence. These describe mathematical dependence, not storage, scheduling or implementation strategy. `execution: tile` means output regions can be evaluated independently with their required inputs. It does not promise a local source rectangle. `execution: whole` is used for the small indivisible matrix results. Workflows inherit their constituent definitions.

Every requested region uses the same global coordinates, boundary rule, sample sequence and root domain as a full output. ROI and tile boundaries must not introduce a new image boundary, reset a coordinate origin, change a root search domain, or change sample ordering. Point-list rows are tileable; vector/matrix components retain the grouping specified by their shape.

## Shared parameters

All fields named in a member's parameter table are static. Tensor inputs are runtime values even when small. Enum fields with no listed default are required. Numeric and geometric ranges are unchecked preconditions; shape-driving enums and extents retain structural checks.

| Field | Type and range | Default |
| --- | --- | --- |
| `map_dtype` | Float32 or Float64 | Float64 |
| `boundary_x`, `boundary_y` | constant, clamp, wrap, reflect_edge, reflect_101 | Required separately |
| `kernel` | Member's explicit subset of linear, keys_a, mitchell_bc, lanczos2, lanczos3, nearest | Required |
| `cubic_parameters` | For keys_a: Float64 `a` in [-1,0]. For mitchell_bc: Float64 `B,C >= 0` defining the selected cubic. No fields for other kernels. | keys_a: -0.5; mitchell_bc: B=C=1/3 |
| `orientation` | positive or any_nonzero | positive |
| `outside` | invalid or clamp, for map composition only | invalid |
| `exponent` | Int64 in 1..8, MLS inverse-distance exponent | 1 |
| `max_anisotropy` | Finite Float64 >= 1 | 8 |
| `cull` | none, back, front | none |

The Mitchell family requires `B+2C=1` mathematically; the default is the named Mitchell preset B=C=1/3. Native floating representation of these coefficients is sufficient. No rational serialization or exact equality test on rounded thirds is required.

## Acceptance

Discrete outputs (indices, face IDs, root classifications, masks) agree with the stated branches, with explicit boundary fixtures checked separately. Copies are bit-preserving. For the well-conditioned finite analytic examples in these specifications, compare floating results using `abs(actual-reference) <= atol + rtol*abs(reference)`, with `(atol,rtol)=(1e-6,1e-5)` for FP32 and `(1e-12,1e-12)` for FP64 unless a member gives a more suitable error measure. Near singularities or decision boundaries, use the stated geometric classification and residual in the original coordinate units rather than treating this default bound as a uniform condition-number guarantee.

Projection round trips compare directions after normalization; inverse maps must satisfy their forward residual and uniqueness classification. All-member acceptance includes nonzero origins and full-output/ROI/tile agreement. The [independent oracles](../../../../oracle/ops/08-transform/README.md) supply mathematical examples. Their high precision is a reference technique and imposes no strict-rounding requirement on production operations.
