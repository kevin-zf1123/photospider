---
spec_schema_version: 1
id: GEO-12_polar_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Polar and log-polar maps

Inherits the [common contract](TRANSFORM_common_contract.md). The radial axis is x; the angular axis is y. `center` is a global point in cartesian_canvas. `radial_bounds=[rmin,rmax]` uses cartesian pixels. Linear models require `0<=rmin<rmax`; log models require `0<rmin<rmax`. `theta0_degree` is a clockwise angle from +x. The angular range is one full revolution.

For a local polar pixel index `(i,j)`, `u=(i+1/2)/Wp`, `v=(j+1/2)/Hp` and `theta=theta0+2*pi*v`. Linear radius is `rmin+u*(rmax-rmin)`; log radius is `rmin*exp(u*ln(rmax/rmin))`. The polar-to-cartesian map is `center+r*(cos(theta),sin(theta))`; all output centers are geometrically valid. Cartesian image boundaries are a later sampler decision.

For a global cartesian output center p, let d=p-center and r=norm(d). For r>0, `v=mod(atan2(d_y,d_x)-theta0,2*pi)/(2*pi)` in [0,1). Linear u is `(r-rmin)/(rmax-rmin)`; log u is `ln(r/rmin)/ln(rmax/rmin)`. A radius outside the closed [rmin,rmax] interval is invalid. At r=0 the linear model defines v=0 and is valid only when rmin=0; the log model is invalid. The source polar coordinate is `(polar_ox+u*Wp,polar_oy+v*Hp)`, with no added half pixel. The angular seam is theta0. A consumer typically wraps the angular axis; it must not wrap the radial axis implicitly.

Acceptance: for center (0,0), linear bounds [0,4], theta0=0 and fractions (u,v)=(1/2,1/4), the map is (0,2). Inverse r=0 maps to `(polar_ox,polar_oy)` when rmin=0. With log bounds [1,9], u=1/2 has radius 3.

Sources: [S01](../research-sources.md).
