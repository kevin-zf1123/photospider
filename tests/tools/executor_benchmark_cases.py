"""Inventory registered profiles and run comparable direct/whole-Run samples."""

import argparse
import array
import csv
import hashlib
from functools import lru_cache
import json
import math
import os
import platform
import re
import subprocess
import sys
from pathlib import Path

from executor_generation_cases import additional_case, perlin_case
from executor_color_cases import color_case
from executor_filter_cases import filter_case
from executor_curve_cases import extra_math, transform_case
from executor_mask_cases import mask_case

SIZE = 1024
IMAGE = [SIZE, SIZE]
POINTWISE = set(
    """
abs add atan2 atan2pi ceil clamp cos cospi divide equal exp2 exp floor greater greater_equal
less less_equal ln maximum minimum mix multiply neg not_equal pow reciprocal
round saturate sign sin sinc sincpi sinpi sqrt subtract tan tanpi
""".split()
)


@lru_cache(maxsize=1)
def grade_fixtures():
    path = Path(__file__).with_name("executor_grade_fixtures.json")
    return json.loads(path.read_text())


def grade_case(key):
    # Control tensors keep their typed values. Image fields repeat a sampled
    # sequence of complete pixels over the declared 1024-square image shape.
    fixtures = grade_fixtures()
    inputs, parameters = fixtures["cases"][key]
    arguments = []
    for dtype, shape, values, spatial in inputs:
        if isinstance(values, str):
            values = fixtures["periods"][values]
        member = {"key": "arbitrary_input_key", "dtype": dtype, "shape": shape}
        if spatial:
            member["layout"] = dict(
                spatial=True, height_axis=0, width_axis=1, channel_axis=2
            )
        arguments.append(
            (dict(id="photospider.tensor", version=1, tensors=[member]), [values])
        )
    return arguments, parameters


def recipe(key, ports):
    if key.startswith("grade.") and key in grade_fixtures()["cases"]:
        return grade_case(key)
    name = re.sub(r"_(?:strict|accelerated_apple_silicon|accelerated_x86_64)$", "", key)
    image = [("f32", IMAGE, None)] * ports
    axes = {"y_axis": 0, "x_axis": 1}
    tensor = lambda *shape: ("f32", list(shape), None)
    scalar = lambda v: ("f32", [1], [v])
    canvas = {"width": SIZE, "height": SIZE, "dtype": "float32"}
    pair = lambda a, b: ("f64", [2], [a, b])
    dbl = lambda a: ("f64", [1], [a])
    if key == "core.constant":
        return [], {"value": 0.375}
    if key == "lut.apply_1d":
        return [tensor(SIZE, SIZE), ("f32", [4], [0.1, 0.3, 0.7, 0.9])], dict(
            sample_origin=0.0, sample_step=1 / 3, out_of_domain="clip"
        )
    if key in ("field.apply_lut_1d", "field.smoothstep"):
        image_schema = dict(
            id="photospider.image",
            version=1,
            tensors=[
                dict(
                    key="pixels",
                    dtype="f32",
                    shape=[SIZE, SIZE],
                    batch=[1, 1],
                    layout=dict(spatial=True, height_axis=0, width_axis=1),
                )
            ],
        )
        if key == "field.apply_lut_1d":
            return [(image_schema, [None]), ("f32", [4], [0.1, 0.3, 0.7, 0.9])], dict(
                domain_min=0.0, domain_max=1.0, out_of_domain="clip"
            )
        return [(image_schema, [None])], dict(edge0=0.2, edge1=0.8)
    if key == "image.stmap":
        image_schema = dict(
            id="photospider.image",
            version=1,
            tensors=[
                dict(
                    key="pixels",
                    dtype="f32",
                    shape=[SIZE, SIZE, 4],
                    atomic=1,
                    layout=dict(
                        spatial=True, height_axis=0, width_axis=1, channel_axis=2
                    ),
                )
            ],
        )
        m = dict(
            id="photospider.tensor",
            version=1,
            tensors=[
                dict(
                    key="samples",
                    dtype="f64",
                    shape=[SIZE, SIZE, 2],
                    atomic=1,
                    layout=dict(
                        spatial=True, height_axis=0, width_axis=1, channel_axis=2
                    ),
                )
            ],
        )
        return [(image_schema, [None]), (m, ["affine_xy"])], dict(boundary="clamp")
    if name.startswith("generation."):
        member = name.removeprefix("generation.").removesuffix("_v1")
        if member in {
            "coordinates_xy",
            "coordinate_axis",
            "ramp_pattern",
            "linear_rgb_bars",
        }:
            return [], canvas
        if member == "constant_tensor":
            return [scalar(0.25)], {"width": SIZE, "height": SIZE}
        if member == "rectangle_coverage":
            return [("f64", [4], [8.25, 4.125, 800.75, 900.5])], canvas
        if member in {
            "ellipse_coverage",
            "ellipse_sdf",
            "rectangle_sdf",
            "radial_gradient_coordinate",
            "diamond_gradient_coordinate",
            "box_gradient_coordinate",
        }:
            return [pair(512, 512), pair(300, 220)], canvas
        if member == "checker_pattern":
            return [pair(16, 16), pair(0.25, 0.5)], canvas
        if member == "grid_pattern":
            return [pair(16, 16), pair(0.25, 0.5), pair(1.5, 2.5)], canvas
        if member == "impulse_pattern":
            return [("i64", [2], [512, 512])], canvas
        if member == "zone_plate":
            return [pair(512, 512), dbl(0.0015), dbl(0.2)], canvas
        if member == "siemens_star":
            return [pair(512, 512), dbl(0.2)], dict(canvas, cycles=32)
        if member == "linear_gradient_coordinate":
            return [pair(0, 0), pair(1024, 768)], canvas
        if member == "angular_gradient_coordinate":
            return [pair(512, 512), dbl(0.2)], canvas
        if member == "two_circle_radial_coordinate":
            return [pair(512, 512), dbl(0), pair(512, 512), dbl(2)], canvas
        if member == "spread_coordinate":
            return [("f32", IMAGE, [-3.25, -1.0, -0.125, 0.25, 1.5, 3.75])], {
                "method": "repeat"
            }
        if member == "lookup_numeric_gradient":
            return [tensor(*IMAGE), ("f64", [2, 1], [0.25, 0.75])], {"dtype": "float32"}
        if member in {"bilinear_rectangle_gradient", "bicubic_parameter_patch"}:
            n = 2 if member.startswith("bilinear") else 4
            return [
                ("f64", [4], [0, 0, SIZE, SIZE]),
                ("f64", [n, n, 1], [0.2, 0.3, 0.5, 0.9]),
            ], canvas
        if member == "triangle_mesh_gradient":
            return [
                ("f64", [4, 2], [0, 0, SIZE, 0, SIZE, SIZE, 0, SIZE]),
                ("i64", [2, 3], [0, 1, 2, 0, 2, 3]),
                ("f64", [4, 1], [0.2, 0.5, 0.8, 0.9]),
            ], canvas
        if member == "star_path":
            return [pair(8, 8), pair(4, 2), dbl(0)], {"points": 5}
    if name.startswith("keying."):
        member = name.split(".")[1]
        im = tensor(SIZE, SIZE, 3)
        rgba = tensor(SIZE, SIZE, 4)
        plane = tensor(*IMAGE)
        color = {"axis": 2, "components": "0,1,2", "source_basis": "srgb_rec709"}
        if member == "range_select":
            return [plane, scalar(0.2), scalar(0.8), scalar(0.1)], {}
        if member in {"lab76_chroma_key", "lab_chroma_key"}:
            return [im, ("f32", [3], [0.5]), scalar(0.1), scalar(2)], {
                "axis": 2,
                "components": "0,1,2",
                "source_white": "d65",
            }
        if member == "difference_rgb_l2":
            return [im, im, scalar(0.1), scalar(0.8)], color
        if member == "foreground_regularized":
            return [im, plane, im, im, scalar(0.1)], color
        if member == "despill_green_excess":
            return [rgba, tensor(SIZE, SIZE, 1), scalar(0.7)], color
        if member == "despill_directional":
            return [
                rgba,
                ("f32", [3], [0, 1, 0]),
                tensor(SIZE, SIZE, 1),
                scalar(0.7),
            ], color
        if member in {"matte_erode", "matte_dilate"}:
            return [plane], {"radius": 3}
        if member == "binary_fill_holes":
            return [("u8", IMAGE, [0, 1, 1])], {}
        if member == "matte_guided_gray":
            return [plane, plane, scalar(0.01)], {"radius": 3}
        if member == "clean_plate_nearest":
            return [im, ("u8", IMAGE, [1, 0, 0, 0, 0])], color
        if member == "edge_extend_nearest":
            return [
                (
                    "f32",
                    [SIZE, SIZE, 4],
                    [0.51, 0.25, 0.35, 0.0, 0.45, 0.27, 0.75, 1.0],
                ),
                scalar(1),
            ], dict(color, alpha_index=3, radius=8)
        if member == "clean_plate_temporal_median":
            return [tensor(3, SIZE, SIZE, 3), ("u8", [3, SIZE, SIZE], [1])], dict(
                color, axis=3
            )
        if member == "closed_form_matting_clipped":
            return [im, ("u8", IMAGE, "trimap"), scalar(0.001)], color
    extra = extra_math(key, SIZE) or transform_case(key, SIZE)
    if extra is not None:
        return extra
    if name.startswith("curve."):
        member = name.split(".")[1]
        x = ("f32", [4], [0, 0.25, 0.5, 1])
        y = ("f32", [4], [0, 0.25, 0.75, 1])
        q = tensor(SIZE * SIZE)
        params = {"dtype": "float32", "out_of_domain": "clamp"}
        if member in {"interpolate_linear", "interpolate_pchip", "invert_monotone"}:
            return [x, y, q], params
        if member in {"interpolate_linear_multi", "interpolate_pchip_multi"}:
            return [
                x,
                ("f32", [4, 2], [0, 0, 0.25, 0.125, 0.75, 0.625, 1, 1]),
                q,
            ], params
        if member in {"log2_shaper", "log2_shaper_inverse"}:
            return [tensor(*IMAGE), scalar(0.25), scalar(4)], {}
        if member in {"apply_lut1d", "apply_lut1d_channels"}:
            multi = member.endswith("channels")
            return [
                tensor(*IMAGE, 3) if multi else tensor(*IMAGE),
                ("f32", [4, 3] if multi else [4], [0.1, 0.22, 0.6, 0.92]),
                ("f64", [3], [0, 1, 1 / 3]),
            ], params
    if name.startswith("blend."):
        mode = name.split(".")[1]
        alpha = mode in {
            "dissolve_counter64",
            "emission_add_straight",
            "premul_mix_straight_linear",
            "premul_mix_straight_encoded",
        }
        channels = 4 if alpha else 3
        inputs = [tensor(SIZE, SIZE, channels), tensor(SIZE, SIZE, channels)]
        params = {"axis": 2, "components": "0,1,2"}
        if "cielab_l" in mode or "_lab" in mode:
            params["source_white"] = "d65"
        if mode.endswith("_linear_y"):
            params["source_basis"] = "srgb_rec709"
        if "w3c" in mode and mode != "soft_light_w3c":
            params["working_domain"] = "linear"
        if alpha:
            params["alpha_index"] = 3
        if mode == "dissolve_counter64":
            params.update(working_domain="linear", x_axis=1, y_axis=0, seed=19, frame=7)
        if mode == "emission_add_straight":
            inputs = [inputs[0], tensor(SIZE, SIZE, 3), scalar(0.75)]
        elif mode.startswith("premul_mix_"):
            inputs.append(tensor(SIZE, SIZE, 1))
        elif ports == 3:
            inputs.append(scalar(0.0))
        return inputs, params
    if name.startswith("composite."):
        mode = name.split(".")[1]
        inputs = [tensor(SIZE, SIZE, 4) for _ in range(ports)]
        if "source_over_blended_color" in mode:
            inputs[-1] = tensor(SIZE, SIZE, 3)
        return inputs, {} if mode in {"clear", "source", "destination"} else {
            "axis": 2,
            "components": "0,1,2",
            "alpha_index": 3,
        }
    if name in {
        "numeric.ceil",
        "numeric.floor",
        "numeric.round",
        "numeric.sinc",
        "numeric.sincpi",
    }:
        return image, {}
    if name == "numeric.select":
        return [("u8", IMAGE, [0, 1]), tensor(*IMAGE), tensor(*IMAGE)], {}
    if name == "numeric.is_close":
        return image, {"atol": 0.01, "rtol": 0.01}
    if name == "numeric.smoothstep":
        return [image[0], ("f32", IMAGE, [0]), ("f32", IMAGE, [1])], {}
    if name == "numeric.remap_range":
        return [image[0]] + [("f32", IMAGE, [v]) for v in [0, 1, -1, 2]], {}
    if name == "numeric.broadcast":
        return [tensor(1, SIZE)], {"shape": "1024,1024", "axis_map": "0,1"}
    if name == "numeric.constant":
        return [scalar(0.25)], {"shape": "1024,1024"}
    if name == "numeric.convert_format":
        return image, {"dtype": "float32"}
    if name == "numeric.matrix_transform":
        return [
            tensor(SIZE, SIZE, 3),
            ("f32", [3, 3], [1, 0, 0, 0, 1, 0, 0, 0, 1]),
            ("f32", [3], [0.1, 0.2, 0.3]),
        ], {}
    if name == "array.transpose":
        return image, {"permutation": "1,0"}
    if name == "array.reshape":
        return image, {"shape": "512,2048"}
    if name == "array.sort":
        return image, {"axis": 1}
    if name == "array.concatenate":
        return [tensor(SIZE // 2, SIZE), tensor(SIZE // 2, SIZE)], {"axis": 0}
    if name in {"numeric.prefix_sum", "numeric.integral_image"}:
        return image, {
            "axis" if name.endswith("prefix_sum") else "axes": 1
            if name.endswith("prefix_sum")
            else "0,1",
            "dtype": "float32",
        }
    if name.startswith("numeric.reduce_"):
        params = {"axes": "1"}
        if name.endswith(("_sum", "_mean", "_std", "_variance")):
            params["dtype"] = "float32"
        if name.endswith(("_std", "_variance")):
            params["ddof"] = 0
        if name.endswith(
            ("_sum", "_mean", "_std", "_variance", "_max", "_min", "_count")
        ):
            return image, params
    if key == "transform.build_affine_matrix":
        args = [[2, 3], [1, -2], [1.1, 0.9], [0.1, -0.2], [17]]
        return [("f64", [len(v)], v) for v in args], {}
    if name == "noise.uniform_philox_v1":
        return [], {
            "width": SIZE,
            "height": SIZE,
            "channels": 1,
            "seed": 12345,
            "stream": 17,
            "frame": 5,
            "origin_x": -31,
            "dtype": "float32",
        }
    if name.startswith("numeric.") and name[8:] in POINTWISE:
        if name == "numeric.clamp" and ports == 3:
            return [image[0], ("f32", IMAGE, [0.3]), ("f32", IMAGE, [0.8])], {}
        return image, {"min": 0.3, "max": 0.8} if key == "numeric.clamp" else {}
    if name in {
        "filter.sobel_gradient",
        "filter.scharr_gradient",
        "filter.central_gradient",
    }:
        return image, dict(
            axes, spacing_x=1.0, spacing_y=1.0, normalization="unit_ramp"
        )
    if name == "filter.laplacian4":
        return image, dict(axes, dx=1.0, dy=1.0, scale=1.0)
    if name == "filter.laplacian8_isotropic":
        return image, dict(axes, s=1.0, scale=1.0)
    if name == "filter.hessian2d":
        return image, dict(axes, dx=1.0, dy=1.0)
    if name == "filter.detail_gain":
        return image, {"gain": 0.8}
    if name in {"filter.median", "filter.percentile"}:
        args = dict(
            axes,
            anchor_y=1,
            anchor_x=1,
            boundary="reflect_half",
            cval=0.0,
            empty="error",
        )
        args.update(
            {"even": "lower"}
            if name == "filter.median"
            else {"q": 0.6, "interpolation": "lower"}
        )
        return [image[0], ("u8", [3, 3], [1])], args
    return (
        color_case(key, SIZE)
        or mask_case(key, SIZE)
        or filter_case(key, SIZE)
        or additional_case(key, SIZE)
    )


def raw_file(folder, i, dtype, shape, values):
    label = (
        "pattern"
        if values is None
        else hashlib.sha256(repr(values).encode()).hexdigest()[:20]
    )
    path = folder.parent / f"{dtype}-{'x'.join(map(str, shape))}-{i}-{label}.bin"
    if not path.exists():
        n = math.prod(shape)
        if values == "affine_xy":
            period = [
                v
                for y in range(shape[0])
                for x in range(shape[1])
                for v in (x + 0.25, y + 0.125)
            ]
        elif values == "perlin_xyz":
            # Coordinates distinguish every sample and tile. Binary fractions
            # make the field reproducible in both FP32 and FP64.
            if len(shape) != 3 or shape[-1] != 3:
                raise ValueError("Perlin benchmark field requires [height,width,3]")
            period = (
                value
                for y in range(shape[0])
                for x in range(shape[1])
                for value in (
                    (x + 0.25) / 32 - 12,
                    (y + 0.5) / 32 - 13,
                    0.125 + ((x // 128 + 3 * (y // 128)) % 17) / 64,
                )
            )
        elif values == "trimap":
            period = bytes(
                1
                if abs(x - SIZE // 2) < 8 and abs(y - SIZE // 2) < 8
                else 2 * (x >= SIZE // 2)
                for y in range(SIZE)
                for x in range(SIZE)
            )
        else:
            period = (
                values
                if values is not None
                else [(128 + ((j * 73 + i * 21) % 251)) / 512 for j in range(251)]
            )
        v = array.array({"u8": "B", "i64": "q", "f64": "d", "f32": "f"}[dtype], period)
        v = (v * ((n + len(v) - 1) // len(v)))[:n]
        if sys.byteorder != "little":
            v.byteswap()
        path.write_bytes(v.tobytes())
    return path


def write_case(folder, key, ports, outputs, override=None):
    tensors, params = override if override is not None else recipe(key, ports)
    folder.mkdir(exist_ok=True, parents=True)
    dag = {
        "format": "photospider.dag",
        "version": 1,
        "schema_version": 7,
        "inputs": [],
        "nodes": [{"id": 1, "operation": key, "inputs": [], "parameters": params}],
        "outputs": [{"name": port, "node": 1, "port": port} for port in outputs],
    }
    bindings = {"format": "photospider.bindings", "version": 1, "inputs": []}
    for i, spec in enumerate(tensors):
        if len(spec) == 2:
            schema, payloads = spec
            name = "input" + str(i)
            dag["inputs"].append({"name": name, "id": i + 1, "schema": schema})
            dag["nodes"][0]["inputs"].append({"input": i + 1})
            entries = []
            for slot, (member, values) in enumerate(zip(schema["tensors"], payloads)):
                path = raw_file(
                    folder,
                    i,
                    member["dtype"],
                    member.get("batch", []) + member["shape"],
                    values,
                )
                entries.append(
                    dict(
                        slot=slot,
                        path="../" + path.name,
                        encoding="raw-le",
                        dtype=member["dtype"],
                        shape=member.get("batch", []) + member["shape"],
                    )
                )
            bindings["inputs"].append({"name": name, "tensors": entries})
            continue
        dtype, shape, values = spec
        name = "input" + str(i)
        tensor = {"key": "samples", "dtype": dtype, "shape": shape}
        spatial = (
            key.startswith(("blend.", "composite.", "color.", "channel.", "alpha."))
            and len(shape) == 3
        )
        if spatial:
            tensor["layout"] = {
                "spatial": True,
                "height_axis": 0,
                "width_axis": 1,
                "channel_axis": 2,
            }
        if key.startswith("keying.") and len(shape) >= 2:
            temporal = key == "keying.clean_plate_temporal_median"
            h = 1 if temporal else 0
            tensor["layout"] = {"spatial": True, "height_axis": h, "width_axis": h + 1}
            if len(shape) > h + 2:
                tensor["layout"]["channel_axis"] = h + 2
        dag["inputs"].append(
            {
                "name": name,
                "id": i + 1,
                "schema": {
                    "id": "photospider.tensor",
                    "version": 1,
                    "tensors": [tensor],
                },
            }
        )
        dag["nodes"][0]["inputs"].append({"input": i + 1})
        # Host inputs are distinct objects, including repeated scalar values.
        path = raw_file(folder, i, dtype, shape, values)
        bindings["inputs"].append(
            {
                "name": name,
                "tensors": [
                    dict(
                        slot=0,
                        path="../" + path.name,
                        encoding="raw-le",
                        dtype=dtype,
                        shape=shape,
                    )
                ],
            }
        )
    (folder / "dag.json").write_text(json.dumps(dag))
    (folder / "bindings.json").write_text(json.dumps(bindings))


WORKFLOWS = {
    "workflow.affine_copy": ("transform.build_affine_matrix", 5),
    "workflow.image_copy_chain": ("core.identity", 1),
    "workflow.numeric_chain": ("numeric.abs", 1),
    "workflow.numeric_branches": ("numeric.abs", 1),
    "workflow.numeric_diamond": ("numeric.abs", 1),
}


def write_workflow(folder, name):
    first, count = WORKFLOWS[name]
    write_case(folder, first, count, ["value"])
    path = folder / "dag.json"
    doc = json.loads(path.read_text())
    first_output = {"node": 1, "port": "value"}
    branched = name in ("workflow.numeric_branches", "workflow.numeric_diamond")
    copy = name in ("workflow.affine_copy", "workflow.image_copy_chain")
    second_port = "value" if copy else "values"
    doc["nodes"].append(
        {
            "id": 2,
            "operation": "core.identity" if copy else "numeric.neg_strict",
            "inputs": [{"input": 1} if branched else first_output],
            "parameters": {},
        }
    )
    second_output = {"node": 2, "port": second_port}
    if name == "workflow.numeric_diamond":
        doc["nodes"].append(
            {
                "id": 3,
                "operation": "numeric.add",
                "inputs": [first_output, second_output],
                "parameters": {},
            }
        )
        doc["outputs"] = [{"name": "sum", "node": 3, "port": "value"}]
    else:
        doc["outputs"] = [dict(second_output, name="last")]
        if branched:
            doc["outputs"].append(dict(first_output, name="first"))
    path.write_text(json.dumps(doc))
    return [node["operation"] for node in doc["nodes"]]


def p95(samples):
    return sorted(samples)[math.ceil(len(samples) * 0.95) - 1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runner", type=Path)
    parser.add_argument("module", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument(
        "--perlin-field",
        choices=("periodic", "spatial"),
        default="periodic",
        help="Coordinate field for generated strict Perlin inputs",
    )
    parser.add_argument("--host", choices=("m5", "i9"), required=True)
    parser.add_argument("--samples", type=int, default=41)
    parser.add_argument(
        "--cold",
        action="store_true",
        help="Include fresh executor prepare in every sample",
    )
    parser.add_argument("--tile", type=int, default=128)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--select", default=".*")
    parser.add_argument(
        "--order-from",
        type=Path,
        help="Prior coverage used only to schedule cases. Every selected case gets a fresh measurement.",
    )
    parser.add_argument(
        "--workflow-suite",
        action="store_true",
        help="Measure representative multi-call workflows with per-call timing",
    )
    parser.add_argument(
        "--fixtures",
        action="append",
        default=[],
        type=Path,
        help="Additional KEY/dag.json and KEY/bindings.json fixtures",
    )
    parser.add_argument(
        "--case-timeout",
        type=float,
        default=None,
        help="Optional screening time per key in seconds",
    )
    parser.add_argument(
        "--resume",
        action="store_true",
        help="Continue an interrupted run with the same binaries, fixtures and measurement settings",
    )
    args = parser.parse_args()
    if args.samples < 20:
        parser.error("p95 measurement requires at least 20 samples")
    args.out.mkdir(exist_ok=True, parents=True)

    def digest(path):
        h = hashlib.sha256()
        with path.open("rb") as source:
            for chunk in iter(lambda: source.read(1 << 20), b""):
                h.update(chunk)
        return h.hexdigest()

    # Record external DAGs, manifests and payloads together. Paths alone
    # would let a regenerated ICC profile or changed input reuse old rows.
    external_digests = {}
    for root in args.fixtures:
        root = root.resolve()
        if not root.is_dir():
            parser.error(f"fixture directory does not exist: {root}")
        external_digests[str(root)] = {
            str(path.relative_to(root)): digest(path)
            for path in sorted(root.rglob("*"))
            if path.is_file() and path.suffix != ".csv"
        }

    prior_order = {}
    order_digest = None
    if args.order_from is not None:
        order_data = args.order_from.read_bytes()
        prior_order = {row["key"]: row for row in json.loads(order_data)}
        order_digest = hashlib.sha256(order_data).hexdigest()
    script = Path(__file__).resolve()
    deps = sorted(args.runner.parent.glob("libphotospider*"))
    provenance = {
        "runner": digest(args.runner),
        "module": digest(args.module),
        "libraries": {
            lib.name: digest(lib)
            for lib in deps
            if lib.is_file()
            and not lib.is_symlink()
            and (".so" in lib.name or ".dylib" in lib.name)
        },
        "grade_recipes": digest(script.with_name("executor_grade_fixtures.json")),
        "generator": {
            f.name: digest(f) for f in sorted(script.parent.glob("executor_*cases.py"))
        },
        "host": args.host,
        "system": platform.platform(),
        "logical_cpus": os.cpu_count(),
        "allowed_cpus": sorted(os.sched_getaffinity(0))
        if hasattr(os, "sched_getaffinity")
        else None,
        "workers": args.workers,
        "tile": args.tile,
        "samples": args.samples,
        "fresh_prepare": args.cold,
        "workflow_suite": args.workflow_suite,
        "perlin_field": args.perlin_field,
        "order_from": order_digest,
        "select": args.select,
        "timeout": args.case_timeout,
        "cpu_group": os.environ.get("PHOTOSPIDER_PHYSICAL_CPU_GROUP"),
        "inline_cpu": os.environ.get("PHOTOSPIDER_PHYSICAL_INLINE_CPU", "bounded"),
        "group_ready": os.environ.get("PHOTOSPIDER_PHYSICAL_GROUP_READY"),
        "reuse_bindings": os.environ.get("PHOTOSPIDER_PHYSICAL_REUSE_BINDINGS"),
        "worker_zero": os.environ.get("PHOTOSPIDER_PHYSICAL_WORKER_ZERO"),
        "linux_heap_scratch": os.environ.get(
            "PHOTOSPIDER_PHYSICAL_LINUX_HEAP_SCRATCH"
        ) == "1",
        "fast_cancel": os.environ.get("PHOTOSPIDER_PHYSICAL_FAST_CANCEL"),
        "work_credits": os.environ.get("PHOTOSPIDER_PHYSICAL_WORK_CREDITS", "auto"),
        "prepare_workspace": os.environ.get("PHOTOSPIDER_PHYSICAL_PREPARE_WORKSPACE", "auto"),
        "provider": os.environ.get("PHOTOSPIDER_BENCH_PROVIDER", "physical"),
        "binding_sets": os.environ.get("PHOTOSPIDER_BENCH_BINDING_SETS"),
        "queue_capacity": os.environ.get("PHOTOSPIDER_BENCH_QUEUE_CAPACITY"),
        "gpu_credits": os.environ.get("PHOTOSPIDER_BENCH_GPU_CREDITS"),
        "frq_threads": os.environ.get("PHOTOSPIDER_FRQ_THREADS"),
        "fixtures": [str(path.resolve()) for path in args.fixtures],
        "fixture_digests": external_digests,
        "gpu_reference": "resident independent production Metal dispatch, matched tile geometry and credit; union of device intervals",
        "reference": "sum of maximum worker kernel-callback time per dependency phase, excluding wakeup, wrapper and FP-environment setup",
    }
    receipt = args.out / "settings.json"
    if args.cold:
        provenance["input_plan_policy"] = "alternate-equivalent-when-bound"
    previous = {}
    if receipt.exists() or (args.out / "coverage.json").exists():
        if (
            not args.resume
            or not receipt.exists()
            or json.loads(receipt.read_text()) != provenance
        ):
            parser.error(
                "output already contains a different experiment; choose a new directory"
            )
        snapshot = args.out / "coverage.json"
        if snapshot.exists():
            previous = {r["key"]: r for r in json.loads(snapshot.read_text())}
    else:
        receipt.write_text(json.dumps(provenance, indent=2))
    inventory = subprocess.check_output(
        [args.runner.resolve(), "--inventory"], text=True
    )
    (args.out / "registry.tsv").write_text(inventory)
    rows = []
    if args.workflow_suite:
        for name in WORKFLOWS:
            status = "pending" if re.search(args.select, name) else "not_selected"
            rows.append((previous.get(name, {"key": name, "status": status}), 0, []))
    for line in [] if args.workflow_suite else inventory.splitlines():
        key, n, outs, _ = line.split("\t")
        extra = (
            "_accelerated_x86_64" if args.host == "m5" else "_accelerated_apple_silicon"
        )
        status = "other_isa_profile" if key.endswith(extra) else "fixture_missing"
        metal = key == "noise.perlin2002_3d_v1_strict_gpu"
        if metal and args.host == "i9":
            status = "requires_metal"
        rec = {"key": key, "status": status}
        external = any((path / key / "dag.json").is_file() for path in args.fixtures)
        if status == "fixture_missing" and (
            external or recipe(key, int(n)) is not None
        ):
            rec["status"] = "pending" if re.search(args.select, key) else "not_selected"
        if key in previous and previous[key]["status"] != "pending":
            rec = previous[key]
        rows.append((rec, int(n), outs.rstrip(",").split(",")))

    def save():
        path = args.out / "coverage.json"
        tmp = path.with_suffix(".tmp")
        tmp.write_text(json.dumps([r for r, _, _ in rows], indent=1))
        tmp.replace(path)

    save()

    def trial_order(row):
        key = row[0]["key"]
        if prior_order:
            previous = prior_order.get(key, {})
            status = previous.get("status")
            if status in ("pass", "over_limit"):
                return (0, previous["join_p95_ns"], key)
            if status == "measurement_timeout":
                return (2, -previous.get("samples", 0), key)
            return (1, 0, key)
        # Get fixed-cost probes first; certified transcendental profiles can
        # take considerably longer on an entire 1024-square field.
        expensive = key.endswith("_strict") and key.startswith(("numeric.", "filter."))
        return (
            expensive,
            key
            not in {"transform.build_affine_matrix", "noise.uniform_philox_v1_strict"},
            key,
        )

    for rec, n, outputs in sorted(rows, key=trial_order):
        if rec["status"] != "pending":
            continue
        key = rec["key"]
        folder = args.out / "cases" / key
        folder.mkdir(parents=True, exist_ok=True)
        source = folder
        try:
            if args.workflow_suite:
                rec["operations"] = write_workflow(folder, key)
            else:
                external = next(
                    (
                        path / key
                        for path in args.fixtures
                        if (path / key / "dag.json").is_file()
                    ),
                    None,
                )
                if external is not None:
                    source = external
                    doc = json.loads((source / "dag.json").read_text())
                    if (
                        len(doc["nodes"]) != 1
                        or doc["nodes"][0]["operation"] != key
                        or {port["port"] for port in doc["outputs"]} != set(outputs)
                    ):
                        raise ValueError(
                            f"{key}: external fixture does not expose the registered call and all outputs"
                        )
                else:
                    if key.startswith("noise.perlin2002_3d_v1_"):
                        write_case(
                            folder,
                            key,
                            n,
                            outputs,
                            perlin_case(SIZE, args.perlin_field),
                        )
                    else:
                        write_case(folder, key, n, outputs)
        except (OSError, ValueError, KeyError, IndexError, OverflowError) as error:
            rec.update(status="fixture_error", error=str(error))
            print(key, rec["status"], flush=True)
            save()
            continue
        cmd = [
            str(args.runner.resolve()),
            str(source / "dag.json"),
            str(source / "bindings.json"),
            str(args.module.resolve()),
            str(args.tile),
            str(args.workers),
            str(args.samples),
        ]
        if args.cold:
            cmd.append("--cold")
        raw = folder / "samples.csv"
        try:
            with raw.open("w") as stream:
                result = subprocess.run(
                    cmd,
                    text=True,
                    stdout=stream,
                    stderr=subprocess.PIPE,
                    timeout=args.case_timeout,
                )
        except subprocess.TimeoutExpired:
            rec.update(
                status="measurement_timeout",
                samples=len(raw.read_text().splitlines()),
                seconds=args.case_timeout,
            )
            print(key, rec["status"], flush=True)
            save()
            continue
        if result.returncode:
            rec.update(status="case_error", error=result.stderr.strip())
        else:
            values = list(csv.reader(raw.read_text().splitlines()))
            if len(values) != args.samples:
                raise RuntimeError(f"{key}: incomplete measurements")
            if key == "noise.perlin2002_3d_v1_strict_gpu":
                if len(values[0]) not in (14, 17) or any(
                    len(row) != len(values[0]) for row in values
                ):
                    rec.update(
                        status="unsupported_reference",
                        error="Independent and executor Metal intervals are required",
                        samples=len(values),
                    )
                    print(key, rec["status"], flush=True)
                    save()
                    continue
                (
                    device,
                    cb,
                    wall,
                    traced_wall,
                    gpu_sum,
                    dispatches,
                    copied,
                    cpu_copy,
                    cpu_kernel,
                    executor_active,
                    direct_sum,
                    direct_wall,
                    direct_span,
                ) = [p95([int(v[i]) for v in values]) for i in range(1, 14)]
                limit = 2 if device < 10_000 else 1.05 if device >= 1_000_000 else 1.2
                rec.update(
                    status="pass" if wall <= limit * device else "over_limit",
                    samples=len(values),
                    reference="independent resident Metal commands, union per direct replay",
                    direct_p95_ns=device,
                    direct_gpu_active_p95_ns=device,
                    direct_gpu_sum_p95_ns=direct_sum,
                    direct_gpu_span_p95_ns=direct_span,
                    direct_wall_p95_ns=direct_wall,
                    gpu_active_p95_ns=executor_active,
                    callback_p95_ns=cb,
                    join_p95_ns=wall,
                    traced_join_p95_ns=traced_wall,
                    gpu_sum_p95_ns=gpu_sum,
                    dispatches=dispatches,
                    copy_bytes=copied,
                    cpu_copy_sum_p95_ns=cpu_copy,
                    cpu_pack_scatter_sum_p95_ns=cpu_kernel,
                    ratio=wall / device,
                    limit=limit,
                )
                if len(values[0]) == 17:
                    rec.update(
                        peak_gpu_inflight=max(int(v[14]) for v in values),
                        direct_peak_overlapping_commands=max(
                            int(v[15]) for v in values
                        ),
                        executor_peak_overlapping_commands=max(
                            int(v[16]) for v in values
                        ),
                    )
                print(key, rec["status"], flush=True)
                save()
                continue
            direct, cb, wall, spread, elapsed = [
                p95([int(v[i]) for v in values]) for i in (1, 2, 3, 4, 5)
            ]
            call_p95 = [
                p95([int(v[i]) for v in values]) for i in range(7, len(values[0]))
            ] or [direct]
            if not direct:
                rec.update(status="unresolved_timer", samples=len(values))
                save()
                continue
            if max(call_p95) >= {"m5": 1_000_000, "i9": 1_600_000}[args.host]:
                gate = 1.05
            else:
                gate = 2 if direct < 10_000 else 1.2
            rec.update(
                status="pass" if wall <= gate * direct else "over_limit",
                samples=len(values),
                direct_p95_ns=direct,
                standalone_call_p95_ns=call_p95,
                callback_p95_ns=cb,
                join_p95_ns=wall,
                dependency_phases=int(values[0][6]) if len(values[0]) > 6 else 1,
                direct_elapsed_p95_ns=elapsed,
                lane_start_spread_p95_ns=spread,
                ratio=wall / direct,
                limit=gate,
            )
        print(key, rec["status"], flush=True)
        save()


if __name__ == "__main__":
    main()
