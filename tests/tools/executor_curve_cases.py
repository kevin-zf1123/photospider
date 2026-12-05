"""Curve/array and transform inputs with native control types and arities."""

import hashlib
import itertools
import re
import struct
from executor_generation_cases import tensor, bundle, field


def color_tuple(model, hue="radian", profile=None):
    roles = dict(
        rgb="red green blue",
        cmyk="cyan magenta yellow black",
        xyz="x y z",
        cielab="l a b",
        cielch="l c h",
        oklab="l a b",
        oklch="l c h",
        hsl="hue saturation lightness",
        ycbcr="y cb cr",
    )
    extended = model in ("xyz", "ycbcr")
    rgb = model in ("rgb", "hsl", "ycbcr")

    def text(s):
        return bytes([len(s)]) + s.encode()

    data = (b"TDM5" if extended else b"TDM4") + bytes(13) + struct.pack("<H", 1)
    data += text("color") + struct.pack("<H", len(roles[model].split()))
    for i, role in enumerate(roles[model].split()):
        data += (
            struct.pack("<Q", i)
            + text("")
            + text(role)
            + text(hue if role in ("h", "hue") else "1")
            + bytes(3)
        )
    data += b"".join(
        map(
            text,
            (
                model,
                "srgb_rec709" if rgb else "",
                "srgb" if model == "ycbcr" else "linear" if rgb else "",
                "profile" if profile else "scene",
                "straight",
            ),
        )
    )
    if profile:
        data += (
            bytes([0, 0, 1])
            + struct.pack("<Q", len(profile))
            + hashlib.sha256(profile).digest()
            + text("icc-native")
            + bytes(2)
        )
    else:
        data += (
            b"\x01"
            + struct.pack("<dd", 0.3127, 0.329)
            + bytes(2)
            + text("relative-v1")
            + bytes(2)
        )
    if extended:
        data += (
            b"\x01" + text("relative" if model == "xyz" else "") + text("") + text("")
        )
        data += (
            b"\x01" + struct.pack("<dd", 0.2126, 0.0722)
            if model == "ycbcr"
            else bytes(1)
        )
    return (data + bytes(3) + text("relative-v1") + bytes(2 + extended)).hex()


def extra_math(key, size):
    name = re.sub(
        r"_(strict|fast|accelerated_apple_silicon|accelerated_x86_64)$", "", key
    )
    base = name.split(".")[1]
    f = lambda shape, data=None: ("f32", shape, data)
    d = lambda shape, data=None: ("f64", shape, data)
    integer = lambda shape, data: ("i64", shape, data)
    scalar = lambda v: f([1], [v])
    if key == "core.identity":
        return [f([size, size])], {}
    if key == "math.add":
        return [d([1], [0.25]), d([1], [0.375])], {}
    if name.startswith("array."):
        if base == "slice":
            return [f([size, size]), integer([2], [0]), integer([2], [1])], dict(
                counts=f"{size},{size}"
            )
        if base.startswith("scatter_") or base == "gather":
            inputs = [f([size, size]), integer([size], list(reversed(range(size))))]
            if base != "gather":
                inputs.append(f([size, size]))
            return inputs, dict(axis=0)
    count = size * size
    if name.startswith("numeric."):
        if base.endswith("_rational"):
            return [
                integer([size, size], [1, 2, 3, 4]),
                integer([size, size], [7]),
            ], dict(dtype="float32")
        if base in ("linspace", "arange"):
            return [scalar(0), scalar(1 if base == "linspace" else 1 / size)], dict(
                dtype="float32", count=count
            )
        if key == "numeric.sample_expression":
            return [d([1], [0.5])], dict(
                count=count, expression="x+1", start=0.0, step=1.0 / size
            )
        if base == "sample_expression":
            return [scalar(0), scalar(1)], dict(
                count=count, dtype="float32", expression="x*x+1", coefficient_names=""
            )
        if base == "reduce_maximum" or base == "reduce_minimum":
            return [f([size, size])], dict(axes="1")
        if base == "quantile":
            return [f([size, size]), scalar(0.375)], dict(axis=1, dtype="float32")
        if base in ("derivative_1d", "integrate_1d"):
            vals = [f([count]), scalar(1 / size)]
            if base == "integrate_1d":
                vals.append(scalar(0.25))
            return vals, {}
        if base in ("mean", "variance"):
            return [f([size, size])], {}
        if base == "ordered_scan":
            return [d([count])], {}
    if not name.startswith("curve."):
        return None
    xy = f([4, 2], [0, 0, 0.25, 0.125, 0.75, 0.625, 1, 1])
    x = f([4], [0, 0.25, 0.5, 1])
    y = f([4], [0, 0.25, 0.75, 1])
    q = f([count])
    params = dict(dtype="float32", out_of_domain="clamp")
    if base in (
        "interpolate_linear",
        "interpolate_pchip",
        "invert_linear",
        "invert_pchip",
    ):
        return [x, y, q], params
    if base in ("interpolate_linear_multi", "interpolate_pchip_multi"):
        return [x, xy, q], params
    if base in ("sample_linear", "sample_monotone"):
        return [xy], dict(
            domain_min=0.0, domain_max=1.0, out_of_domain="clip", count=count
        )
    if base == "sample_bezier_function":
        return [
            f([2, 2], [0, 0, 1, 1]),
            f([1, 1, 2], [0.5, 0.625]),
            scalar(0),
            scalar(1),
        ], dict(params, count=count, degree=2)
    if base == "evaluate_bezier":
        return [
            f([2, 2], [0, 0, 1, 1]),
            f([1, 1, 2], [0.5, 0.625]),
            integer([count], [0]),
            q,
        ], dict(dtype="float32", degree=2)
    if base.startswith("apply_lut1d"):
        table = f([4, 3], [0.125, 0.25, 0.5, 0.875])
        src = f([size, size, 3]) if base.endswith("channels") else f([size, size])
        if base == "apply_lut1d":
            table = f([4], [0.125, 0.25, 0.5, 0.875])
        return [src, table, d([3], [0, 1, 1 / 3])], params
    if base.startswith("lowpass_"):
        nonuniform = base.startswith("lowpass_nonuniform_")
        p = dict(axis=1, boundary="reflect")
        if nonuniform:
            p["support_radius"] = 0.875
        else:
            p["radius"] = 3
        if base.endswith("gaussian"):
            p["sigma"] = 0.75
        else:
            p["cutoff"] = 0.2
        if "kaiser" in base:
            p["beta"] = 4.0
        return (
            [f([size], [(i + i // 4) / 4 for i in range(size)]), f([size, size])]
            if nonuniform
            else [f([size, size])]
        ), p
    if base.startswith("color_ramp_"):
        model = base.removeprefix("color_ramp_").split("_")[0]
        if model == "cmyk":
            return None
        hue = (
            "rational_pi"
            if base.endswith("_rational_pi")
            else "pi_multiple"
            if base.endswith("_pi")
            else "radian"
        )
        p = dict(params, color_description=color_tuple(model, hue))
        inputs = [
            f([size, size]),
            f([2], [0, 1]),
            f([2, 3], [0.2, 0.25, 0.3, 0.31, 0.35, 0.4]),
        ]
        if model in ("cielch", "oklch", "hsl"):
            p["output_hue_unit"] = "radian"
        if hue == "rational_pi":
            inputs[2] = f([2, 2], [0.2, 0.25, 0.3, 0.31])
            inputs.extend([integer([2], [1, 2]), integer([2], [7, 7])])
        return inputs, p
    grid = d([3, 3], [0, 1, 1] * 3)
    colors = [v for p in itertools.product((0.0, 1.0), repeat=3) for v in p]
    table = f([2, 2, 2, 3], colors)
    space = color_tuple("rgb")
    if base.startswith("apply_lut3d_"):
        return [f([size, size, 3]), table, grid], dict(
            params, input_color_description=space, output_color_description=space
        )
    if base == "bake_lut3d_color":
        return [f([size, size, 3])], dict(dtype="float32", color_description=space)
    if base.startswith("bake_lut3d_"):
        p = dict(n0=2, n1=2, n2=2, input_color_description=space)
        inputs = [grid]
        if "points" in base:
            p["extra_count"] = int(base.endswith("_extra"))
        if base.endswith("_extra"):
            inputs.append(d([1, 3], [0.25] * 3))
        return inputs, p
    if base in ("pack_lut3d", "unpack_lut3d", "measure_lut3d"):
        owned = (
            dict(
                id="curve.bake_lut3d.table",
                version=4,
                tensors=[dict(key="colors", shape=[2, 2, 2, 3], dtype="f32", atomic=1)],
            ),
            [colors],
        )
        p = dict(
            n0=2,
            n1=2,
            n2=2,
            input_color_description=space,
            output_color_description=space,
            extra_count=0,
            interpolation="trilinear",
            dtype="float32",
            source_dtype="float32",
            source_recipe="0" * 64,
            atol=0.0,
            rtol=0.0,
        )
        if base == "measure_lut3d":
            return [
                grid,
                d([2, 2, 2, 3], colors),
                owned,
                d([1, 3], [0.5] * 3),
                f([1, 3], [0.5] * 3),
                f([1, 3], [0.5] * 3),
            ], p
        return [table if base == "pack_lut3d" else owned], p
    return None


def transform_case(key, size):
    if not key.startswith("transform."):
        return None
    op = key.split(".")[1]
    src = size
    target = size
    if op == "crop_integer":
        src += 8
    if op == "pad_canvas":
        src -= 8
    if op.startswith("resize_"):
        src = size + size // 4
    image, vals = tensor("f32", [src, src, 1], None, 1)
    image["tensors"][0].update(
        key="values",
        layout=dict(spatial=True, height_axis=0, width_axis=1, channel_axis=2),
    )
    args = [(image, vals)]
    frame = f"0,0,{src},{src},1"
    dest = f"0,0,{target},{target},1"
    p = dict(source_frame=frame)
    border = ("f32", [1], [0.25])
    if op == "crop_integer":
        return args, dict(p, bounds=f"3,3,{size + 3},{size + 3}")
    if op == "pad_canvas":
        return args + [border], dict(
            p,
            target_canvas=f"-4,-4,{size},{size},1",
            boundary_x="constant",
            boundary_y="constant",
        )
    if op == "flip_axes":
        return args, dict(p, axis="horizontal")
    if op == "transpose_xy":
        return args, p
    if op == "rotate_quarter_turns":
        return args, dict(p, turns_clockwise=1)
    if op.startswith("resize_"):
        p.update(target_canvas=dest, boundary_x="clamp", boundary_y="clamp")
        if op == "resize_separable":
            p.update(kernel="linear", antialias=True)
        return args + [border], p
    if op == "make_affine_map":
        return [("f64", [2, 3], [0.997, 0.1234, -0.27, -0.0613, 1.003, 0.55])], dict(
            p, direction="inverse", target_canvas=dest, map_dtype="float32"
        )
    if op == "make_reformat_map":
        return [], dict(p, mode="fit", target_canvas=dest, map_dtype="float32")
    if op in ("remap_filtered_raw", "remap_nearest_raw", "sample_ewa_gaussian"):

        def spatial(key, dtype, shape, values, atomic):
            m, data = field(dtype, shape, values, key, atomic)
            m["layout"] = dict(spatial=True, height_axis=0, width_axis=1)
            if len(shape) > 2:
                m["layout"]["channel_axis"] = 2
            return bundle("photospider.tensor", (m, data))

        args += [
            spatial("map", "f32", [size, size, 2], "affine_xy", 1),
            spatial("valid", "u8", [size, size], [1], 0),
        ]
        p.update(boundary_x="clamp", boundary_y="clamp")
        if op == "remap_filtered_raw":
            p.update(kernel="linear")
        if op == "sample_ewa_gaussian":
            args += [
                spatial("jacobian", "f32", [size, size, 2, 2], [1, 0, 0, 1], 2),
                spatial("valid", "u8", [size, size], [1], 0),
            ]
        return args + [border, ("f32", [1], [-0.5])], p
    return None
