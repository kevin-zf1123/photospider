# Transform mathematical oracles

Independent small-input references for the [geometry](../../../docs/built-in_ops/08-transform/geometry.md) and [projection](../../../docs/built-in_ops/08-transform/projections.md) specifications. The production contract uses **native FP32/FP64**. Fraction, SymPy and directed MPFR arithmetic here supply mathematical reference values; they do not require production operations to use exact arithmetic, correctly rounded functions, identical intermediates or a strict/accelerated profile.

All sampled channels are raw numbers. The helpers do not identify color or alpha channels, associate or unassociate them, or make a surface transparent from an attribute value. `resolve_raw_samples` selects each hit sample or explicit background and averages over all samples; coverage depends only on hit.

## Running

Use Python 3.10 or newer, the packages in `requirements-oracle.txt`, and a local LP64 MPFR 4.2 or newer shared library. The MPFR adapter discovers the library locally; `PHOTOSPIDER_ORACLE_MPFR` may specify its path. From the repository root:

```sh
python3 -B oracle/ops/08-transform/run_oracles.py --quiet
```

The runner checks the reference tools and their analytic examples, prints the result, and returns nonzero on failure. It does not write reports, hashes, coverage snapshots or repository files. These checks are not registered in the product build or runtime test suite.

## Entry points

| Module | Mathematical scope |
| --- | --- |
| `geometry_oracle.py` | Integer crop/pad/permutation, affine and homography points, corner pin, raw ST/displacement decode and map composition |
| `sampling_oracle.py` | Nearest, named raw kernels, integer boundary extension, area resize, box mip and explicit trilinear sampling |
| `inverse_oracle.py` | Complete roots for small triangulated and bilinear map domains; multiplicity, singularity and orientation |
| `deformation_oracle.py` | Bilinear grid, cubic FFD, TPS, three point MLS models and ordered liquify maps |
| `lens_oracle.py` | Full Brown forward, radial Brown inverse and monotone theta4 camera models |
| `projection_oracle.py` | Ideal radial cameras, polar maps, spherical charts, rotation reprojection and raw seam sampling |
| `footprint_oracle.py` | Finite-difference Jacobian and base-level Gaussian EWA |
| `raster_oracle.py` | Nearest ray/triangle samples, raw sample resolve and radial log depth |
| `ieee.py`, `real_oracle.py` | Independent IEEE transport and mathematical reference evaluation |
| `selfcheck.py` | Analytic values and invariants of these reference helpers |

## Reference transport

Images in the sampling helpers are small nested `[H][W][C]` lists of **IEEE bit words**, not ordinary Python float pixels. `selfcheck.image()` accepts numeric values and converts them to that transport. Integer nearest/permutation examples instead carry integer values directly. Geometry controls generally accept exact `Fraction` inputs. `publish()` and `*_bits` helpers encode a reference result in an IEEE dtype. This transport is not the production Result/Tensor ABI.

Native output comparisons use the member's tolerance and discrete branches. Oracle self-checks may compare exact reference bit words to verify the codec and reference calculation itself. In general weighted arithmetic, this oracle's deterministic NaN payload choice and final rounding are not additional production requirements. Native copies do retain their specified bit-preserving behavior.

## Coverage and limits

These are pointwise mathematical helpers and selected workflow compositions, not a complete binding implementation or conformance certificate for every shape and combination. Their parameter validation and small-input limits protect the reference tools; they do not prescribe payload scans for unchecked production operators. `@covers` labels associate a fixture with a specification and do not assert complete coverage.

Brown forward supports nonzero tangential coefficients. `brown_inverse_radial` covers only p1=p2=0; nonzero tangential inverse raises `OracleUnresolved`. The full unique Brown inverse remains required by GEO-13B. That exception means the reference did not establish a result, not that the geometry has no root or that valid should be zero. Lens workflow fixtures cover selected compositions, including zero-Brown identity, rather than every camera combination.

The exact symbolic/interval evaluator may also raise `OracleUnresolved` for difficult identities or exhausted reference bounds. TPS, global inverse, EWA and raster references deliberately have small-input guards. They do not establish operation registration, full-output/ROI/tile behavior, native backend behavior, performance, or third-party software compatibility.

The older [`transform/geo06/reference.hpp`](../transform/geo06/reference.hpp) remains a separate reference for the existing `image.stmap` behavior. It does not define the raw members in this directory.
