---
spec_schema_version: 1
id: PRJ_projection_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Camera projections and spherical charts

Inherits the [common contract](TRANSFORM_common_contract.md). Camera axes are +X right, +Y down and +Z forward. Project inputs are finite nonzero directions and need not be normalized. Unproject outputs represent unit directions to native floating precision.

## Radial cameras

For q=(X,Y,Z), let h=sqrt(X*X+Y*Y) and theta=atan2(h,Z). For h>0, `x'=g(theta)*X/h`, `y'=g(theta)*Y/h`. The front optical axis gives (x',y')=(0,0); the back optical axis is invalid. `K=[fx,fy,cx,cy,skew]`, with finite fx,fy>0 and dimensionless skew s:

`u=fx*(x'+s*y')+cx`, `v=fy*y'+cy`.

Inversion is `y'=(v-cy)/fy`, `x'=(u-cx)/fx-s*y'`, `rho=norm((x',y'))`; then theta=g^-1(rho) and direction `(sin(theta)*x'/rho,sin(theta)*y'/rho,cos(theta))`. At rho=0 use (0,0,1). K already expresses pixel origins; do not add another canvas origin.

| Model | g(theta) | Inverse | Allowed theta_max_degree |
| --- | --- | --- | --- |
| perspective | tan(theta) | atan(rho) | 0 < max < 90 |
| stereographic | 2*tan(theta/2) | 2*atan(rho/2) | 0 < max < 180 |
| equidistant | theta | rho | 0 < max < 180 |
| equisolid | 2*sin(theta/2) | 2*asin(rho/2) | 0 < max < 180 |
| orthographic | sin(theta) | asin(rho) | 0 < max <= 90 |
| opencv_theta4_v1 | theta*(1+k1*theta^2+k2*theta^4+k3*theta^6+k4*theta^8) | Unique root in [0,max] | 0 < max < 90 |

`theta_max_degree` is the maximum off-axis half-angle, not the full field of view. A query at theta=max is valid; one outside is invalid and zero. Unproject accepts rho through g(max), with no clamp to the edge. Theta and theta4 coefficient powers use radians. Theta4 requires g'(theta)>0 throughout its declared domain as a caller precondition. An unfinished inverse solve reports NotConverged. Zero theta4 coefficients give the equidistant model.

## Equirectangular chart

For a normalized direction, longitude `lambda=atan2(X,Z)` is canonicalized into [-pi,pi), and latitude `phi=atan2(-Y,sqrt(X*X+Z*Z))` lies in [-pi/2,pi/2]. At either pole longitude is 0. On face_canvas,

`u=ox+W*(lambda/(2*pi)+1/2)`, `v=oy+H*(1/2-phi/pi)`.

Unproject wraps u periodically and accepts v in the closed [oy,oy+H] interval, then returns `(cos(phi)*sin(lambda),-sin(phi),cos(phi)*cos(lambda))`. Face is always 0. Latitude does not wrap.

## Cubemap chart

All six faces are square and share the same face_canvas. Select the largest absolute component of q, breaking ties X, then Y, then Z, and use its sign to select the face:

| Face | N | U | V |
| --- | --- | --- | --- |
| 0, +X | (1,0,0) | (0,0,-1) | (0,1,0) |
| 1, -X | (-1,0,0) | (0,0,1) | (0,1,0) |
| 2, +Y | (0,1,0) | (1,0,0) | (0,0,-1) |
| 3, -Y | (0,-1,0) | (1,0,0) | (0,0,1) |
| 4, +Z | (0,0,1) | (1,0,0) | (0,1,0) |
| 5, -Z | (0,0,-1) | (-1,0,0) | (0,1,0) |

Project with `a=(q dot U)/(q dot N)`, `b=(q dot V)/(q dot N)`, `u=ox+W*(a+1)/2`, `v=oy+H*(b+1)/2`. Unproject forms and normalizes `N+a*U+b*V`, accepting the closed face square a,b in [-1,1]. Face is discrete, never interpolated.

## Dual stereographic chart

For normalized q, choose front face 0 when Z>=0, including the equator, otherwise back face 1. Front has N=(0,0,1), U=(1,0,0), V=(0,1,0); back has N=(0,0,-1), U=(-1,0,0), V=(0,1,0). Set `a=(q dot U)/(1+q dot N)`, `b=(q dot V)/(1+q dot N)` and use the same face pixel conversion as cube. This chart has no factor 2 in a,b. The valid domain is a*a+b*b<=1. Inverse is `(2*a*U+2*b*V+(1-a*a-b*b)*N)/(1+a*a+b*b)`. Face canvases may be rectangular; the normalized disk scales independently along each pixel axis.

## Static camera schema and reprojection

A camera descriptor selects one of the five ideal radial models, opencv_theta4_v1, equirectangular, cubemap, or dual_stereographic. A radial model carries static theta_max_degree and expands into a Float64 `[5]` K input. Theta4 additionally expands into Float64 `[4]` coefficients. A chart carries explicit face_canvas and has no K input. These are ordinary named Result ports selected by a static schema, not a runtime dictionary. Prefixed groups use `<group>_K` then `<group>_coefficients` where present. Brown is composed explicitly through GEO-13, not included as another camera enum.

Reprojection unprojects the target coordinate, rotates the direction by the normalized nonzero quaternion `(w,x,y,z)` from target to source, and projects with the source camera. q and -q denote the same rotation. Each call has one static target_face (0 for a radial camera or equirectangular, 0..5 for cube, 0..1 for dual). For target charts, target_canvas must equal the selected camera's face_canvas. Invalid stages propagate invalid and zero. This mapping models rotation only, with no translation or recovered scene depth.

## Seam-aware raw image sampling

Source faces have shape `[F,Hs,Ws,C]` with F=1,6,2 for equirectangular,cubemap,dual respectively, and explicit source face_canvas. Equirectangular sampling wraps integer x taps and clamps y taps. Cubemap bilinear taps that cross a face boundary are transported using the current face's extended plane direction `N+a*U+b*V`, projected onto the selected adjacent face, and read by nearest at `floor(u-ox),floor(v-oy)` with the final index clamped for closed-edge ties. Keep the original bilinear weights. The extended plane is not clipped to [-1,1] before transport. Nearest cube sampling uses the same edge transport for an out-of-range chosen tap.

Dual supports nearest only. Both the query's normalized coordinate and the selected pixel center must lie in the closed unit disk; otherwise the result is invalid_fill, valid=0 and in_bounds=0. There is no cross-disk extrapolation. Valid seam sampling returns raw channel values. In_bounds=1 means no boundary extension or face transport was needed. An input map_valid=0 always selects invalid_fill; a valid query can still be excluded by a chart's domain.

## Acceptance

Check project/unproject direction round trips, optical axes, all theta_max boundaries, all cube axes and tie lines, equirectangular seam and poles, and the dual equator. Unit K stereographic coordinates (1,1) unproject to (2/3,2/3,1/3). In a 4x4 dual face at origin 0, query (0.6,0.6) lies inside the normalized disk, but its nearest pixel center (0.5,0.5) lies outside: the sample is invalid. A rectangular dual face remains a legal chart.

Sources: [S02, S08, S10](../research-sources.md).
