---
spec_schema_version: 1
id: PRJ-08_raster_contract
kind: shared_operator_contract
category: 08-transform
status: Proposed
document_maturity: D1_draft
implementation_status: not_implemented
clarification_status: complete
---

# Nearest-surface samples and raw resolve

Inherits the [common contract](TRANSFORM_common_contract.md) and [camera definitions](PRJ_projection_contract.md).

## Sample rays and nearest hit

Vertices are finite camera-space points, triangles are Int64 triples indexing vertices, and attributes are raw D channels per vertex. `triangle_count` selects a prefix of the static triangle capacity Nt>=1, with 0<=count<=Nt. Zero count represents an empty mesh. Vertex capacity Nv>=3 and C>=1 are static. Near/far are finite radial distances with 0<near<far.

For sample_grid n in {1,2,4,8}, S=n*n. Within output pixel (i,j), sub-sample `(sx,sy)` has coordinate `(ox+i+(sx+1/2)/n,oy+j+(sy+1/2)/n)`, ordered with sx fastest. Unproject this coordinate using the selected camera and target_face. Invalid camera rays miss. For a valid direction q, intersections satisfy `t*q=a+u*(b-a)+v*(c-a)`, t>0, u>=0, v>=0, u+v<=1. All triangle edges are closed. Radial distance is rho=t*norm(q), and the accepted interval [near,far] is closed.

The normal N=(b-a) cross (c-a) is front-facing when N dot q<0. Cull none keeps both orientations, back keeps front, front keeps back. Degenerate triangles, parallel rays and coplanar rays yield no isolated hit. Among admitted hits choose smallest rho, breaking exact ties by the lowest triangle index. There is one nearest surface per sample, independent of attribute values.

At a hit, barycentric weights are (1-u-v,u,v), and each attribute channel is their raw weighted sum. A zero barycentric coefficient omits that vertex's contribution. Depth is radial rho, hit=1 and triangle_id is the original prefix index. At a miss: samples=0, depth=0, hit=0, triangle_id=-1 and barycentric=(0,0,0). Geometry-only outputs do not depend on attribute values. The definition uses the actual ray/triangle intersection, including nonlinear-camera curved projections.

## Raw sample resolve

For each channel c and S in {1,4,16,64},

`values[c] = sum_s (hit[s] ? samples[s,c] : background[c]) / S`;

`coverage = sum_s hit[s] / S`.

Miss samples do not contribute their stored payload. Background participates once per miss, and is irrelevant when every sample hits. Coverage depends only on hit, even if one channel happens to contain alpha. Every sample has equal weight; normalization is by S, not hit count. There is no transparency compositing or recovery of occluded surfaces.

## Radial log depth

For hit=1, `depth_code=2*ln(rho/near)/ln(far/near)-1` and valid=1. Hit depths are in the declared closed radial interval. For hit=0, code=0 and valid=0, without using that depth payload. This encoding changes neither ray coordinates nor raw depth.

## Acceptance

A front-facing triangle with known barycentric intersection returns those weights and their raw attribute interpolation. Overlapping surfaces choose the nearer one; equal-depth triangles choose the lower index. Zero active triangles produces only misses. Two samples `(1,0,0,1)` and two misses with zero background resolve to `(0.5,0,0,0.5)` and coverage 0.5. All-hit and all-miss cases preserve the defined average and background branches. Near and far encode to -1 and +1.

Sources: [S10](../research-sources.md).
