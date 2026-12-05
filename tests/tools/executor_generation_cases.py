"""Typed fixtures for registered geometry and noise operations."""

import hashlib
import re
import struct


def field(dtype, shape, data, key="samples", atomic=0):
    return {"key": key, "dtype": dtype, "shape": list(shape), "atomic": atomic}, data


def bundle(identity, *fields):
    members, data = zip(*fields)
    schema = {"id": identity, "version": 1, "tensors": list(members)}
    if identity.startswith("photospider.ops."):
        schema["publication_scopes"] = [
            {"policy": "complete_bundle", "members": list(range(len(fields)))}
        ]
    return schema, list(data)


def tensor(dtype, shape, data, atomic=0):
    return bundle("photospider.tensor", field(dtype, shape, data, atomic=atomic))


def core_path(vertices=((8, 8), (24, 8), (24, 24), (8, 24)), closed=True):
    c = len(vertices)
    v = c + int(closed)
    return bundle(
        "photospider.ops.path_core",
        field("u8", [v], [1] + [2] * (c - 1) + ([5] if closed else []), "verbs"),
        field(
            "i64",
            [v + 1],
            list(range(c + 1)) + ([c] if closed else []),
            "control_offsets",
        ),
        field("f64", [c, 2], [x for pt in vertices for x in pt], "controls", 1),
        field("i64", [2], [0, v], "subpath_offsets"),
        field("u8", [1], [int(closed)], "closed"),
        field("i64", [3], [v, c, 1], "counts", 1),
    )


def primitive_path():
    return bundle(
        "photospider.ops.path_primitives",
        field("i64", [1, 2], [1, 0], "references", 1),
        field("i64", [2], [0, 1], "subpath_offsets"),
        field("u8", [1], [0], "closed"),
        field("f64", [1, 2], [0, 0], "isolated_positions", 1),
        field("i64", [1], [1], "bezier_degrees"),
        field("f64", [1, 4, 2], [8, 8, 24, 8, 0, 0, 0, 0], "bezier_controls", 2),
        field("f64", [1, 8], [0], "arcs", 1),
        field("f64", [1, 4, 2], [0], "hermite_controls", 2),
        field("i64", [1, 5], [0], "splines", 1),
        field("f64", [1, 2], [0], "spline_controls", 1),
        field("f64", [1], [0], "spline_knots"),
        field("f64", [1], [0], "spline_weights"),
        field("i64", [8], [1, 1, 1, 0, 0, 0, 0, 0], "counts", 1),
    )


def dynamic_points(count=128):
    return bundle(
        "photospider.ops.dynamic_points",
        field(
            "f64",
            [count, 2],
            [
                v
                for i in range(count)
                for v in (i * 0.11 - 7, (47 * i % count) * 0.09 - 3)
            ],
            "positions",
            1,
        ),
        field("i64", [count], list(range(count)), "ids"),
        field("i64", [1], [count], "count"),
    )


def rgb_description(axis):
    text = lambda v: bytes([len(v)]) + v.encode()
    data = (
        b"TDM4"
        + bytes([axis])
        + bytes(12)
        + struct.pack("<H", 1)
        + text("color")
        + struct.pack("<H", 3)
    )
    for i, role in enumerate(("red", "green", "blue")):
        data += (
            struct.pack("<Q", i) + text("") + text(role) + text("relative") + bytes(3)
        )
    data += b"".join(map(text, ("rgb", "srgb_rec709", "linear", "scene", "straight")))
    return (
        data
        + b"\1"
        + struct.pack("<dd", 0.3127, 0.329)
        + bytes(2)
        + text("relative-v1")
        + bytes(5)
        + text("relative-v1")
        + bytes(2)
    ).hex()


def path_case(member, size):
    p = core_path()
    line = core_path(((8, 8), (24, 8)), False)
    primitive = primitive_path()
    scalar = lambda x: tensor("f64", [1], [x])
    geom = {"max_verbs": 64, "max_controls": 64, "max_subpaths": 16}
    edits = dict(geom, max_scratch_bytes=8 << 20)
    curved_stroke = dict(geom, max_segments=256, max_events=4096)
    stroke = dict(curved_stroke, max_scratch_bytes=8 << 20)
    raster = {"height": size, "width": size, "dtype": "float32"}
    trim = dict(edits, max_output_segments=32, limb_capacity=4)
    indices = lambda n: tensor("i64", [1024], [n])
    parameter = tensor("f64", [1024], [i / 1023 for i in range(1024)])
    controls = tensor("f64", [1, 4, 2], [0, 0, 1, 1, 2, 1, 3, 0], 2)
    locks = tensor("u8", [4], [1])
    if member in {"make_core_path", "make_primitive_path"}:
        shape, values = p if member == "make_core_path" else primitive
        return [
            tensor(m["dtype"], m["shape"], v, m["atomic"])
            for m, v in zip(shape["tensors"], values)
        ], {}
    if member == "linear_width_binding":
        return [
            p,
            tensor("i64", [1, 3], [1, 0, 2], 1),
            tensor("i64", [1, 3], [0, 0, 0], 1),
            tensor("f64", [2], [0, 1]),
            tensor("f64", [2], [1, 2]),
        ], {}
    if member == "fit_cubic_polyline_envelope_tangents":
        tangents = tensor(
            "f64", [4, 2, 2], [0, -1, 1, 0, 1, 0, 0, 1, 0, 1, -1, 0, -1, 0, 0, -1], 2
        )
        return [p, locks, tangents], dict(edits, endpoint_tangent_policy="explicit")
    if member == "publish_exact_geometry":
        coords = [8, 8, 24, 8, 24, 24, 8, 24]
        limbs = [
            q
            for v in coords
            for q in v.to_bytes(4, "little") + (1).to_bytes(4, "little")
        ]
        poly = bundle(
            "photospider.ops.exact_polygon",
            field("u8", [4, 2], [0], "coordinate_signs", 1),
            field("i64", [4, 2, 2], [1], "coordinate_sizes", 2),
            field("u8", [4, 2, 2, 1, 4], limbs, "coordinate_limbs", 4),
            field("i64", [2], [0, 4], "contour_offsets"),
            field("i64", [2], [4, 1], "counts", 1),
        )
        return [poly], dict(
            edits, max_vertices=32, max_contours=4, max_events=1024, limb_capacity=4
        )
    table = {
        "reverse_paths": ([p], {}),
        "concat_paths": ([p, line], {}),
        "split_subpaths": ([p, tensor("i64", [1], [0])], {"group_count": 1}),
        "evaluate_bezier_path": (
            [controls, indices(0), parameter],
            {"degree": 3, "dtype": "float32"},
        ),
        "evaluate_hermite_path": (
            [controls, indices(0), parameter],
            {"dtype": "float32"},
        ),
        "evaluate_elliptic_arc": (
            [
                tensor("f64", [1, 8], [0, 0, 2, 0, 0, 1, 0, 1.5], 1),
                indices(0),
                parameter,
            ],
            {"dtype": "float32"},
        ),
        "evaluate_bspline_path": (
            [
                tensor("i64", [1, 5], [1, 0, 2, 0, 1], 1),
                tensor("f64", [2, 2], [0, 0, 2, 0], 1),
                tensor("f64", [4], [0, 0, 1, 1]),
                tensor("f64", [2], [1, 3]),
                indices(0),
                parameter,
            ],
            {"dtype": "float32"},
        ),
        "evaluate_core_pathset": ([p, indices(1), parameter], {"dtype": "float32"}),
        "evaluate_primitive_pathset": (
            [primitive, indices(0), parameter],
            {"dtype": "float32"},
        ),
        "bezier_arc_length": ([p], {"max_table_rows": 32}),
        "primitive_arc_length": ([primitive], {"max_table_rows": 32}),
        "resample_uniform_t": ([p], {"samples_per_segment": 16, "max_count": 128}),
        "resample_uniform_arc": ([p], {"count_per_subpath": 16, "max_count": 64}),
        "resample_arc_spacing": ([p, scalar(2)], {"max_count": 64}),
        "width_profile_linear": (
            [
                parameter,
                scalar(1),
                tensor("f64", [2], [0, 1]),
                tensor("f64", [2], [1, 2]),
            ],
            {"dtype": "float32"},
        ),
        "width_query_operands": ([parameter, scalar(1)], {}),
        "transform_centerline": (
            [p, tensor("f64", [2, 3], [1, 0, 0.25, 0, 1, 0.5])],
            {},
        ),
        "centerline_distance": ([p], raster),
        "fill_polygon_area": ([p], raster),
        "fill_region_sdf": ([p], raster),
        "stroke_constant_area": ([line, scalar(1)], dict(stroke, **raster, cap="butt")),
        "stroke_region_sdf": ([p, scalar(1)], dict(curved_stroke, **raster)),
        "stroke_variable_round_area": (
            [p, tensor("f64", [4], [1, 2, 1, 2])],
            dict(curved_stroke, **raster),
        ),
        "stroke_outline_flatten": ([line, scalar(1)], dict(stroke, cap="butt")),
        "offset_euclidean_region": ([p, scalar(1)], stroke),
        "flatten_bezier_path": ([p], geom),
        "smooth_chaikin": ([p], geom),
        "simplify_polyline": ([p], edits),
        "simplify_polyline_locked": ([p, locks], edits),
        "fit_cubic_polyline_envelope": ([p], edits),
        "fit_cubic_polyline_envelope_locked": ([p, locks], edits),
        "trim_path": ([p, scalar(0.125), scalar(0.625)], trim),
        "dash_path": (
            [p, tensor("f64", [2], [4, 4]), scalar(0)],
            dict(trim, units="arc_px"),
        ),
    }
    if member.startswith("boolean_"):
        other = core_path(((16, 16), (32, 16), (32, 32), (16, 32)))
        return [p, other], dict(
            edits,
            max_vertices=32,
            max_contours=4,
            max_events=1024,
            limb_capacity=4,
            operation="intersection",
        )
    return table.get(member)


def perlin_case(size, field="periodic"):
    values = (
        "perlin_xyz"
        if field == "spatial"
        else [
            coordinate
            for i in range(128)
            for coordinate in ((i % 16) * 0.17 - 1.75, (i // 16) * 0.23 + 0.03125, 0.25)
        ]
    )
    return [tensor("f32", [size, size, 3], values, 1)], {"dtype": "float32"}


def additional_case(key, size):
    member = (
        re.sub(
            r"_(strict(?:_cpu_(?:tiled|whole)|_gpu)?|accelerated_apple_silicon|accelerated_x86_64)$",
            "",
            key,
        )
        .split(".")[1]
        .removesuffix("_v1")
    )
    if key.startswith("path."):
        return path_case(member, size)
    if member == "bind_point_generation_report":
        return [dynamic_points(), tensor("i64", [1], [0])], {}
    if member == "constant_image":
        return [tensor("f32", [3], [0.2, 0.3, 0.4])], dict(
            height=size,
            width=size,
            input_description=rgb_description(0),
            color_group="color",
        )
    if key.startswith("generation."):
        if member not in {
            "grid_points",
            "jittered_grid_points",
            "poisson_rejection_candidates",
            "bridson_candidates",
        }:
            return None
        bounds = tensor("f64", [4], [0, 0, 16, 16])
        r = tensor("f64", [1], [1])
        if member == "grid_points":
            return [bounds], {"nx": 16, "ny": 16}
        if member == "jittered_grid_points":
            return [bounds], dict(nx=16, ny=16, seed=42, stream=7, jitter=1.0)
        if member == "poisson_rejection_candidates":
            return [bounds, r], dict(
                seed=42, stream=7, candidate_count=1024, max_count=128
            )
        return [bounds, r], dict(seed=42, stream=7, k=30, max_count=64)
    if not key.startswith("noise."):
        return None
    rng = dict(seed=42, stream=7, frame=19)
    dtype = {"dtype": "float32"}
    xy = tensor(
        "f32",
        [size, size, 2],
        [
            q
            for i in range(128)
            for q in ((i % 16) * 0.17 - 1.75, (i // 16) * 0.23 + 0.03125)
        ],
        1,
    )
    signal = tensor("f32", [size, size, 1], [0.5, 0.75, 1.0, 1.25], 1)
    if member == "nearest_point_distances":
        return [xy, dynamic_points()], dtype
    if member == "artistic_grain_mix":
        return [
            tensor("f32", [size, size, 3], [0.2, 0.3, 0.4], 1),
            signal,
            tensor("f64", [1], [0.125]),
        ], dict(input_description=rgb_description(2), color_group="color")
    if member in {"grain_white", "gaussian_box_muller"}:
        params = dict(rng, **dtype, height=size, width=size)
        if member == "grain_white":
            return [], dict(params, channels=1)
        return [tensor("f64", [1], [0]), tensor("f64", [1], [1])], params
    if member in {"gradient2d_philox", "cellular2d_l2"}:
        return [xy], dict(dtype, **rng)
    if member == "perlin2002_3d":
        return perlin_case(size)
    if member == "temporal_perlin3d":
        return [xy] + [tensor("f64", [1], [v]) for v in [0.7, 0.25, -0.125]], dtype
    if member == "advected_gradient2d":
        return [xy, tensor("f64", [2], [0.3, -0.7]), tensor("f64", [1], [0.125])], dict(
            dtype, seed=42, stream=7, period_x=13, period_y=9
        )
    if member in {"fbm_sum", "turbulence_sum", "ridged_sum", "footprint_fbm"}:
        xs = [xy]
        if member == "footprint_fbm":
            xs.append(tensor("f32", [size, size], [0.125]))
        return xs, dict(dtype, **rng, octaves=4)
    if member == "poisson_icdf":
        return [tensor("f32", [size, size, 1], [i + 0.25 for i in range(15)], 1)], rng
    if member == "speckle_integer_looks":
        return [signal], dict(rng, **dtype, looks=8)
    if member == "correlate_kernel":
        return [signal, tensor("f64", [3, 3], [1, 2, 1, 2, 4, 2, 1, 2, 1])], dict(
            dtype, boundary="clamp", normalization="sum"
        )
    if member in {"rank_tile", "rank_volume", "rank_threshold_points"}:
        ranks = [(2053 * i + 7) % 4096 for i in range(4096)]
        raw = struct.pack("<4096q", *ranks)
        params = dict(
            height=size,
            width=size,
            resource_sha256=hashlib.sha256(raw).hexdigest(),
            resource_byte_length=len(raw),
            origin_x=-20,
            origin_y=-30,
            offset_x=13,
            offset_y=-7,
        )
        dims = [64, 64]
        if member == "rank_threshold_points":
            params.update(threshold_count=1024, max_count=size * size // 4)
        else:
            params.update(dtype)
        if member == "rank_volume":
            dims = [4, 32, 32]
            params.update(frame=21, offset_t=7)
        return [tensor("i64", dims, ranks)], params
    return None
