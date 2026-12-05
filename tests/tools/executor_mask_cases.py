"""Mask fixtures retain binary values, sparse labels and channel-first layouts."""

import re
import struct
from executor_generation_cases import field, bundle, tensor


def description(axis, model="rgb", alpha=False):
    roles = ("red", "green", "blue") if model == "rgb" else ("l", "a", "b")

    def text(v):
        return bytes([len(v)]) + v.encode()

    def component(role, unit="relative"):
        return text("") + text(role) + text(unit) + bytes(3)

    entries = [component(r) for r in roles]
    if alpha:
        entries.append(component("alpha", "coverage"))
    v = b"TDM4" + struct.pack("<BH", axis, len(entries)) + b"".join(entries) + bytes(10)
    v += struct.pack("<H", 1) + text("color") + struct.pack("<H", 3)
    for i, c in enumerate(entries[:3]):
        v += struct.pack("<Q", i) + c
    v += b"".join(
        map(
            text,
            (
                model,
                "srgb_rec709" if model == "rgb" else "",
                "linear" if model == "rgb" else "",
                "scene",
                "straight",
            ),
        )
    )
    v += (
        b"\1"
        + struct.pack("<dd", 0.3127, 0.329)
        + bytes(2)
        + text("relative-v1")
        + bytes(2)
    )
    v += struct.pack("<BQ", 1, 3) if alpha else bytes(1)
    return (v + bytes(2) + text("relative-v1") + bytes(2)).hex()


def mask_case(key, size):
    if not key.startswith("mask."):
        return None
    op = re.sub(
        r"_(strict|fast|accelerated_apple_silicon|accelerated_x86_64)$", "", key
    ).split(".")[1]
    n = size * size

    def spatial(dtype, shape, pattern):
        schema, data = tensor(dtype, shape, pattern)
        layout = dict(
            spatial=True, height_axis=len(shape) - 2, width_axis=len(shape) - 1
        )
        if len(shape) == 3:
            layout["channel_axis"] = 0
        schema["tensors"][0]["layout"] = layout
        return schema, data

    plane = lambda values, dtype="f32": spatial(dtype, [size, size], values)
    chw = lambda channels, data: spatial("f32", [channels, size, size], data)
    vec = lambda *v: tensor("f64", [len(v)], list(v))
    lat = lambda fn: [int(fn(y, x)) for y in range(min(size, 32)) for x in range(size)]
    a = plane([0.0625, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 0.9375])
    b = plane([0.75, 0.25, 0.375, 0.5, 0.125, 0.625])
    signed = plane([-4, -2, -1, -0.5, 0, 0.25, 0.5, 1, 2, 4])
    binary = plane(lat(lambda y, x: 5 <= y < 17 and 6 <= x % 32 < 18))
    ring = plane(
        lat(
            lambda y, x: (
                5 <= y < 17
                and 6 <= x % 32 < 18
                and not (y in (9, 10) and x % 32 in (11, 12))
            )
        )
    )
    foreground = plane(lat(lambda y, x: y == 8 and x % 32 == 8))
    barrier = plane(lat(lambda y, x: y in (3, 30) or x % 32 in (3, 30)))
    color = chw(3, [0.125, 0.25, 0.375, 0.475, 0.5, 0.625, 0.75])
    label_row = [
        7 if x < size // 4 else 42 if size // 2 <= x < 3 * size // 4 else 0
        for x in range(size)
    ]
    labels = plane(label_row, "i64")
    footprint = dict(footprint="square", radius=1)
    metric = dict(metric="l2", sy=1.0, sx=1.0)
    distance = dict(distance_basis="signed_center", distance_unit="px")
    nearest = dict(
        metric,
        exterior="none",
        feature="foreground",
        squared=False,
        output_dtype="float32",
    )
    signed_metric = dict(metric, exterior="background", output_dtype="float32")
    curve = dict(channels="0,1,2", inner=0.1, outer=0.9, curve="linear")
    if op in {
        "dilate",
        "erode",
        "opening",
        "closing",
        "morph_gradient",
        "inner_border",
        "outer_border",
        "white_top_hat",
        "black_top_hat",
    }:
        return [a], footprint
    if op in {"thin_topological", "thin_guo_hall", "thin_zhang_suen"}:
        return [ring], {}
    if op == "fill_holes":
        return [ring], dict(foreground_connectivity=4)
    if op in {"component_count", "component_areas", "component_bboxes"}:
        return [labels], {}
    if op in {"label_compact", "label_min_pixel", "component_bundle"}:
        return [binary], dict(connectivity=4, maximum_count=n)
    if op in {"lab76_range", "lab2000_range"}:
        lab = chw(3, [0.125, 0.375, 0.625, 0.875] * (n // 4) + [0] * (2 * n))
        args = dict(channels="0,1,2", inner=0.0, outer=75.0, curve="linear")
        if op == "lab2000_range":
            args.update(
                input_description=description(0, "cielab"), kL=1.0, kC=1.0, kH=1.0
            )
        return [lab, vec(0.25, 0, 0)], args
    if op == "filter_area_index":
        counts = [(i, label_row.count(i) * size) for i in (7, 42)]
        area = bundle(
            "photospider.ops.mask.component_areas",
            field(
                "i64",
                [n, 2],
                [v for pair in counts for v in pair] + [0] * (2 * (n - len(counts))),
                "rows",
                1,
            ),
            field("i64", [1], [len(counts)], "count"),
        )
        return [labels, area], dict(minimum_area=max(1, n // 8), output_dtype="float32")
    model = bundle(
        "photospider.ops.mask.color_groups",
        field("i64", [1], [1], "count"),
        field("i64", [1], [7], "ids"),
        field("f64", [1, 3], [0.25, 0.375, 0.5], "mean", 1),
        field("f64", [1, 3, 3], [1, 0, 0, 0, 1, 0, 0, 0, 1], "cholesky", 2),
    )
    cases = {
        "binary_logic": (
            [binary, plane(lat(lambda y, x: 9 <= y < 21 and 10 <= x % 32 < 22))],
            dict(operation="xor"),
        ),
        "fuzzy_logic": ([a, b], dict(operation="subtract")),
        "independent_coverage": ([a, b], dict(operation="or")),
        "invert": ([a], {}),
        "threshold": ([a], dict(threshold=0.5, comparison="ge")),
        "threshold_channel": ([a], dict(threshold=0.5, axis_free=True)),
        "range_mask": (
            [a],
            dict(lower=0.25, upper=0.75, lower_closed=True, upper_closed=False),
        ),
        "soft_threshold": ([a], dict(threshold=0.5, width=0.5, curve="smoothstep")),
        "soft_range": (
            [a],
            dict(
                lower=0.25,
                upper=0.75,
                lower_width=0.25,
                upper_width=0.25,
                curve="linear",
            ),
        ),
        "nonzero_to_binary": (
            [plane([0, 1, 2, 255], "u8")],
            dict(output_dtype="float32"),
        ),
        "coordinate_range": ([color, vec(0.25, 0.5, 0.625), vec(1, 1, 1)], curve),
        "hue_range": (
            [chw(2, [0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875])],
            dict(
                channels="0,1",
                center_turns=0.125,
                minimum_chroma=0.125,
                neutral_policy="exclude",
                inner=0.0625,
                outer=0.25,
                curve="linear",
            ),
        ),
        "fit_color_groups_table": (
            [
                tensor("f32", [n, 3], [0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875]),
                tensor("i64", [n], [7, 42, 7, 42]),
                tensor("f32", [n], [0.5, 1, 0.25]),
                vec(0.01, 0.02, 0.03),
            ],
            dict(input_description=description(1)),
        ),
        "fit_color_groups_image": (
            [color, plane([7, 42, 7, 42], "i64"), a, vec(0.01, 0.02, 0.03)],
            dict(channels="0,1,2", input_description=description(0)),
        ),
        "apply_color_groups": (
            [color, model],
            dict(curve, input_description=description(0)),
        ),
        "offset_discrete": ([binary], dict(metric, radius=2.0)),
        "shift_distance_field": ([signed], dict(distance, radius=0.5)),
        "threshold_distance_field": ([signed], dict(distance, radius=0.25)),
        "offset_polygon_grid": (
            [
                tensor(
                    "f32",
                    [4, 2],
                    [
                        size * 0.25,
                        size * 0.25,
                        size * 0.25,
                        size * 0.75,
                        size * 0.75,
                        size * 0.75,
                        size * 0.75,
                        size * 0.25,
                    ],
                )
            ],
            dict(
                height=size,
                width=size,
                sx=1.0,
                sy=1.0,
                radius=1.0,
                output_dtype="float32",
                sample_pattern="grid_center",
                samples_per_axis=2,
            ),
        ),
        "gaussian_feather": (
            [a],
            dict(
                sigma_y=1.0, sigma_x=1.0, radius_y=1, radius_x=1, boundary="replicate"
            ),
        ),
        "distance_feather_linear": ([signed], dict(distance, inner=1.0, outer=1.0)),
        "distance_feather_smoothstep": ([signed], dict(distance, inner=1.0, outer=1.0)),
        "nearest_feature": ([binary], nearest),
        "signed_center_distance": ([binary], signed_metric),
        "truncated_nearest_feature": ([binary], dict(nearest, limit=2.0)),
        "truncated_signed_distance": ([binary], dict(signed_metric, limit=2.0)),
        "flood_fixed": (
            [color, foreground, barrier],
            dict(connectivity=4, tolerance=0.25),
        ),
        "flood_neighbor": (
            [color, foreground, barrier],
            dict(connectivity=4, tolerance=0.25),
        ),
        "flood_barrier": ([foreground, barrier], dict(connectivity=4)),
        "remove_small": (
            [ring],
            dict(foreground_connectivity=4, maximum_removed_area=100),
        ),
        "fill_small_holes": ([ring], dict(foreground_connectivity=4, maximum_area=4)),
        "thin_distance_ordered": (
            [binary],
            dict(sx=1.0, sy=1.0, output_dtype="float32"),
        ),
        "reconstruct_dilate": (
            [plane([0.125, 0.25, 0.375, 0.5]), plane([0.5, 0.625, 0.75, 0.875])],
            dict(connectivity=4),
        ),
        "reconstruct_erode": (
            [plane([0.5, 0.625, 0.75, 0.875]), plane([0.125, 0.25, 0.375, 0.5])],
            dict(connectivity=4),
        ),
        "medial_axis_maximal_balls": (
            [binary],
            dict(metric, distance_unit="px", output_dtype="float32"),
        ),
        "bridge_axis_gaps": (
            [plane(lat(lambda y, x: y % 16 == 8 and x % 32 not in (8, 16)))],
            dict(maximum_gap=1),
        ),
        "prepare_gap_fill": (
            [
                barrier,
                plane(lat(lambda y, x: y in (3, 30) or x % 32 in (3, 30, 8))),
                foreground,
            ],
            {},
        ),
        "affect_result": (
            [color, chw(3, [0.1, 0.225, 0.35, 0.575, 0.7]), a],
            dict(channels="0,1,2"),
        ),
        "multiply_mask": ([color, a], dict(channels="0,1,2")),
        "restricted_mean": ([color, a], dict(footprint, empty_policy="zero")),
        "apply_alpha": (
            [chw(4, [0.125, 0.25, 0.375, 0.475, 0.5, 0.625, 0.75]), a],
            dict(alpha_channel=3, input_description=description(0, alpha=True)),
        ),
    }
    return cases.get(op)
