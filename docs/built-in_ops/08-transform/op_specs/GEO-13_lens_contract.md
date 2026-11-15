---
spec_schema_version: 1
id: GEO-13_lens_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Brown distortion and lens-map workflows

Inherits the [common contract](TRANSFORM_common_contract.md), [inverse rules](GEO_warp_contract.md#global-inverse-classification), and [camera conventions](PRJ_projection_contract.md).

## Brown models

Points are normalized pinhole coordinates (x,y), without a camera matrix. brown5 has coefficients `[k1,k2,p1,p2,k3]`; opencv_rational8 adds `[k4,k5,k6]` in that order. Let `r2=x*x+y*y`, `L=(1+k1*r2+k2*r2^2+k3*r2^3)/(1+k4*r2+k5*r2^2+k6*r2^3)`, with denominator 1 for brown5. Then

`xd=x*L+2*p1*x*y+p2*(r2+2*x*x)`;

`yd=y*L+p1*(r2+2*y*y)+2*p2*x*y`.

No thin-prism or sensor-tilt terms are implied. `domain_rectangle=[xmin,xmax,ymin,ymax]` is a finite closed rectangle with strictly increasing axis bounds. Forward evaluation is valid only for an undistorted input inside that rectangle and with nonzero denominator at the point. A negative denominator is allowed. Inverse evaluation searches the entire rectangle for undistorted roots of the given distorted query. The query itself need not lie in this rectangle. For the inverse model, the rational denominator has no zero anywhere in the search rectangle as a caller precondition. Apply the shared complete-root classification and orientation rule.

## Image direction

`undistort_image` constructs an inverse sampling map from an ideal target image to a distorted source: target pixel -> K_target inverse -> forward distortion -> K_source. `distort_image` maps a distorted target to an ideal source: target pixel -> K_target inverse -> unique inverse distortion -> K_source. The target pixel grid comes from target_canvas; source_frame identifies the source coordinate space. K_source and K_target include their own pixel origins through cx,cy.

For model opencv_theta4_v1, use the perspective and theta4 projection pair defined in PRJ-01 and PRJ-06. In undistort_image, a target normalized pinhole point defines direction (x,y,1), then theta4 projects it with K_source. In distort_image, theta4 unprojects the target with K_target, then the positive-Z pinhole projection with K_source gives the source coordinate. `theta_max_degree` bounds the theta4 camera; perspective requires Z>0. Invalid component stages yield invalid and zero; NotConverged remains a failed solve rather than a geometric invalid result.

The lens-map workflow binds one of brown5, opencv_rational8, opencv_theta4_v1 statically. Brown models require domain_rectangle and use orientation for inverse selection. Theta4 requires theta_max_degree and its monotonicity premise; it does not use a Brown rectangle or orientation field. No camera calibration is estimated from an image.

Acceptance: zero Brown coefficients yield the identity normalized transform, and equal K matrices then give an identity lens map. Zero theta4 coefficients yield equidistant projection, not pinhole identity. For brown5 k1=1 and other coefficients 0, (1,0) maps to (2,0). Inverse acceptance checks the whole declared root domain, including queries outside that rectangle.

Sources: [S02, S08](../research-sources.md). The [oracle coverage limits](../../../../oracle/ops/08-transform/README.md#coverage-and-limits) distinguish full forward Brown from the radial-only inverse reference.
