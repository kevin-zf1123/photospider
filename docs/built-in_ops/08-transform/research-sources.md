# Transform research sources

These primary sources support the mathematical models referenced by the English contracts. Photospider specifies its own coordinate origins, raw-channel behavior, kernel parameters, validity, inverse-root classification and tie rules. A source citation is not a claim of API, bitwise, rendering or commercial-product compatibility. The native brush and chart conventions are fully defined in the project contracts.

| ID | Source | Applicable mathematics |
| --- | --- | --- |
| S01 | OpenCV, [Geometric Image Transformations](https://docs.opencv.org/4.x/da/d54/group__imgproc__transform.html) | Inverse sampling, resize, affine/homography, remap and polar transformations; project-specific sampling conventions take precedence. |
| S02 | OpenCV, [Camera Calibration and 3D Reconstruction](https://docs.opencv.org/4.x/d9/d0c/group__calib3d.html), and [Fisheye Camera Model](https://docs.opencv.org/4.x/db/d58/group__calib3d__fisheye.html) | Brown radial/tangential and rational coefficients, intrinsics, theta4 fisheye formula. No calibration procedure or external inverse solver is incorporated. |
| S03 | Robert G. Keys, [Cubic Convolution Interpolation for Digital Image Processing](https://www.ncorr.com/download/publications/keysbicubic.pdf), IEEE TASSP 29(6), 1981, DOI 10.1109/TASSP.1981.1163711 | Piecewise cubic convolution and separable reconstruction. |
| S04 | Don P. Mitchell and Arun N. Netravali, [Reconstruction Filters in Computer Graphics](https://www.cs.utexas.edu/~fussell/courses/cs384g-fall2013/lectures/mitchell/Mitchell.pdf), SIGGRAPH 1988 | Two-parameter cubic kernels, including the B=C=1/3 preset. |
| S05 | Scott Schaefer, Travis McPhail and Joe Warren, [Image Deformation Using Moving Least Squares](https://people.engr.tamu.edu/schaefer/research/mls.pdf), SIGGRAPH 2006 | Point-handle affine, similarity and rigid MLS. Project formulas use column vectors; no line-handle or fold-free guarantee is inferred. |
| S06 | SciPy, [RBFInterpolator](https://docs.scipy.org/doc/scipy/reference/generated/scipy.interpolate.RBFInterpolator.html) | Thin-plate spline kernel, polynomial constraints and smoothing block system. |
| S07 | SciPy, [BSpline](https://docs.scipy.org/doc/scipy/reference/generated/scipy.interpolate.BSpline.html) | B-spline basis and partition of unity; the project defines its own tensor-product FFD support and validity. |
| S08 | Juho Kannala and Sami S. Brandt, [A Generic Camera Model and Calibration Method for Conventional, Wide-Angle, and Fish-Eye Lenses](https://users.aalto.fi/~kannalj1/calibration/Kannala_Brandt_calibration.pdf), IEEE TPAMI 28(8), 2006 | Perspective, stereographic, equidistant, equisolid and orthographic radial camera laws. |
| S09 | Matt Pharr, Wenzel Jakob and Greg Humphreys, [Physically Based Rendering, Fourth Edition: Image Texture](https://www.pbr-book.org/4ed/Textures_and_Materials/Image_Texture) | Mip, trilinear and derivative-driven elliptical filtering. The project's odd-size pyramid, explicit LOD and EWA weights are authoritative. |
| S10 | Matt Pharr, Wenzel Jakob and Greg Humphreys, [Physically Based Rendering, Fourth Edition: Triangle Meshes](https://www.pbr-book.org/4ed/Shapes/Triangle_Meshes) | Ray/triangle intersection and barycentric interpolation. The project's sample grid, nearest-hit tie and raw resolve rules are authoritative. |

[Geometry index](geometry.md) · [Projection index](projections.md) · [Common numerical contract](op_specs/TRANSFORM_common_contract.md)
