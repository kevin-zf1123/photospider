---
spec_schema_version: 1
id: GEO_warp_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Map fields, inverse roots and deformations

Inherits the [common contract](TRANSFORM_common_contract.md).

## Map-field reconstruction

A map field is reconstructed bilinearly over its closed rectangle of sample centers, from `(ox+1/2,oy+1/2)` to `(ox+W-1/2,oy+H-1/2)`. A singleton axis is constant at its sole center. `outside=invalid` rejects queries outside this rectangle; `outside=clamp` clamps each coordinate to it. This is a vector-field rule, separate from image boundary extension. Every nonzero contributing tap must be valid; invalid holes are not skipped or renormalized. A zero-weight neighbor is not required.

Composition is `M(p)=outer(inner(p))`, with bilinear reconstruction of outer. Inner's numeric coordinates are expressed in outer's domain frame. If either required field value is invalid, the result is invalid and zero. Composition of displacement fields therefore obeys `d(p)=d_inner(p)+d_outer(p+d_inner(p))`; plain addition generally differs.

## Global inverse classification

For target point q, enumerate the mathematical set of distinct source points p in the declared source domain satisfying F(p)=q. Shared cell-edge representations of the same point count once. Masked cells contribute no domain. Classify the complete root set before applying the orientation preference:

| reason | valid | Meaning |
| --- | --- | --- |
| 0 | 1 | Exactly one root; every incident valid patch has nonzero Jacobian and satisfies orientation |
| 1 | 0 | No root in the declared domain |
| 2 | 0 | Multiple distinct roots or a continuum of roots |
| 3 | 0 | A unique root is singular or violates orientation |

`orientation=positive` requires positive determinant in every incident valid patch; `any_nonzero` permits either sign, but no zero determinant. At the outer domain boundary only incident valid patches participate. If global classification or numerical evaluation cannot be completed, report NotConverged rather than fabricating one of these reason codes. The choice of solver or refinement strategy is not part of this contract.

GEO-09 uses Hs,Ws>=2. Its valid domain is the union of closed source-center cells whose required vertices are valid. GEO-09A splits each cell along top-left to bottom-right and interpolates affinely on each triangle. GEO-09B uses the bilinear cell `F(s,t)=a+b*s+c*t+d*s*t`, `(s,t) in [0,1]^2`. The two definitions can have different inverses and must not substitute for each other.

## Control-grid and handle models

Grid node positions are `grid_origin+(i*hx,j*hy)` with positive grid_spacing `(hx,hy)` in target pixels. Bilinear grids interpolate absolute source-coordinate nodes. Cubic FFD grids interpolate displacements and add the result to the target point. Neither adds boundary pins or extends an incomplete support implicitly.

TPS uses target handles p_i, source handles q_i, `U(r)=r^2*ln(r/1 pixel)` and U(0)=0. With `P_i=[1,p_ix,p_iy]` and `K_ij=U(norm(p_i-p_j))`, solve

`[[K+lambda*I,P],[P^T,0]] * [w;a] = [q;0]`.

Then `M(p)=[1,p_x,p_y]*a + sum_i U(norm(p-p_i))*w_i`. Lambda>=0 has squared-pixel units. Target handles are distinct and span the plane (N>=3, not all collinear). Lambda=0 interpolates; positive lambda smooths and need not hit every q_i.

MLS has distinct target handles p_i and paired q_i. At p=p_i return q_i directly. Otherwise `w_i=norm(p-p_i)^(-2e)`, `p*=sum(w_i*p_i)/sum(w_i)`, `q*=sum(w_i*q_i)/sum(w_i)`, `u_i=p_i-p*`, `v_i=q_i-q*`; output `q*+A*(p-p*)`. The three members define A separately. A degenerate local fit yields valid=0 and zero. No grid, TPS or MLS deformation promises injectivity or absence of folds.

## Liquify stamps

Each stamp edits an inverse map on explicit `map_canvas`. For GEO-11, old_map, initial_map and reference_map have canonical positive-zero coordinates wherever their accompanying validity mask is 0. This is an unchecked caller premise. It makes identity-copy and empty-workflow behavior consistent with canonical invalid outputs. With center c, radius r>0, strength s in [0,1], and freeze F(p) in [0,1], define `h(p)=(1-norm(p-c)^2/r^2)^2` inside the open radius r and 0 outside; `g=s*h*(1-F(p))`. Freeze is sampled at the output cell, without interpolation.

Push, twirl, pucker and bloat construct a backward brush coordinate B(p) and evaluate the old map bilinearly there with outside=invalid. Reconstruct blends old and reference map at the same output point. At g=0 the selected old map and mask are copied without involving other branch values. At g=1 reconstruct selects the reference. Invalid selected map values produce invalid and zero. Intermediate reconstruction requires both masks. An ordered stroke is a finite ordered sequence of these definitions; order matters. Pointer event spacing, pressure processing and undo are outside this operator family.

## Acceptance

Identity fields invert to identity within their center-domain; outside it they have reason 1. A fold with two preimages has reason 2 even if only one preimage has positive determinant. A unique mirrored root has reason 3 under positive and reason 0 under any_nonzero. At p=(0.2,0.3), d_outer(x,y)=(x,0) and d_inner=(1,0), composition gives displacement (2.2,0), not (1.2,0).

Sources: [S05, S06, S07](../research-sources.md).
