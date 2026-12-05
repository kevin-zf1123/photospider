"""Profile-specific scalar, channel and native color fixture declarations."""

import hashlib
import re
import struct


def text(s):
    return bytes([len(s)]) + s.encode("ascii")


def rgba_group(enabled):
    directory = [
        ("R", "red", "relative"),
        ("G", "green", "relative"),
        ("B", "blue", "relative"),
        ("A", "alpha", "coverage"),
    ]
    entries = [b"".join(map(text, c)) + bytes(3) for c in directory]
    encoded = (
        b"TDM4"
        + struct.pack("<BH", 2, 4)
        + b"".join(entries)
        + bytes(10)
        + struct.pack("<H", int(enabled))
    )
    if enabled:
        encoded += text("rgb") + struct.pack("<H", 3)
        for i, entry in enumerate(entries[:3]):
            encoded += struct.pack("<Q", i) + entry
        encoded += b"".join(
            map(text, ("rgb", "srgb", "linear", "", "straight"))
        ) + bytes(3)
        encoded += text("relative-v1") + bytes(2) + struct.pack("<BQ", 1, 3)
    return (encoded + bytes(2) + text("relative-v1") + bytes(2)).hex()


def source_assertion(size):
    def prefix(s):
        if isinstance(s, str):
            s = s.encode("ascii")
        return struct.pack("<Q", len(s)) + s

    schema = (
        prefix("photospider.result-schema.v6")
        + prefix("photospider.tensor")
        + struct.pack("<2Q", 1, 1)
        + prefix("samples")
        + struct.pack("<12Q", 0, 0, 1, 4, 3, size, size, 4, 0, 1, 3, 0)
    )
    return (
        "result-v1:64:"
        + hashlib.sha256(
            prefix("photospider.fmt.result-schema.v1") + prefix(schema)
        ).hexdigest()
        + ":5:0:1:2"
    )


def color_case(key, size):
    name = re.sub(
        r"_(strict|fast|accelerated_apple_silicon|accelerated_x86_64)$", "", key
    )
    domain, member = name.split(".", 1)
    image = lambda channels, pattern=None: ("f32", [size, size, channels], pattern)
    scalar = lambda v: ("f32", [1], [v])
    rgba = image(
        4, [0.18, 0.35, 0.70, 0.25, 0.8, 0.15, 0.42, 0.9, 0.48, 0.52, 0.67, 0.55]
    )
    if domain == "alpha":
        if member in {"associate", "unassociate"}:
            return [rgba], dict(
                input_structure="channels",
                axis=2,
                components="0,1,2",
                alpha_source="internal",
                alpha_match="index",
                alpha_selector="3",
            )
        if member == "set":
            return [rgba, scalar(0.75)], dict(
                group="rgb",
                alpha_source="scalar",
                placement="preserve",
                layout="materialize",
                input_description=rgba_group(True),
            )
    if domain == "channel":
        if member == "extract_index":
            return [rgba], dict(axis=2, index=3, keepdims=False, layout="materialize")
        if member == "extract_named":
            return [rgba], dict(
                input_description=rgba_group(False),
                match="name",
                selector="A",
                keepdims=False,
                layout="materialize",
            )
        if member == "assemble":
            return [("f32", [size, size], None)] * 2, dict(axis=2, layout="materialize")
        if member == "concatenate":
            return [image(3), image(1)], dict(
                output_axis=2, input_axes="v1;2;2", layout="materialize"
            )
        if member == "assemble_mapped":
            return [rgba], dict(
                output_axis=2,
                input_structure="v1;h2",
                mapping="v1;0,index,32,0;0,index,31,1;0,index,30,2",
                layout="materialize",
            )
        if member == "scalar_literal":
            return [], dict(dtype=4, bits="0000803f")
        if member == "literal_like":
            return [rgba], dict(
                axis=2,
                keepdims=False,
                bits="0000803f",
                layout="materialize",
                authoring_member="FMT-05B",
                expected_inputs=source_assertion(size),
            )
    if domain != "color" or any(x in member for x in ("ocio_", "lcms2")):
        return None
    p = dict(axis=2, components="0,1,2")
    pattern = [0.18, 0.35, 0.70, 0.8, 0.15, 0.42, 0.48, 0.52, 0.67]
    channels = 3
    if member == "rgb_to_xyz":
        p["source_basis"] = "srgb_rec709"
    if member in {
        "xyz_to_rgb",
        "reduce_oklab_chroma_v1",
        "compress_rgb_chroma_v1",
        "map_luminance_v1",
    }:
        p["target_basis"] = "srgb_rec709"
    if member == "adapt_xyz_white":
        p.update(source_white="d65", target_white="d50", method="bradford")
    if member in {"transfer_decode", "transfer_encode"}:
        p["curve"] = "srgb"
    if member in {
        "reduce_oklab_chroma_v1",
        "compress_rgb_chroma_v1",
        "clip_rgb_gamut",
        "check_rgb_gamut",
    }:
        pattern += [-0.12, 0.45, 1.12]
    if member == "map_luminance_v1":
        p.update(model="rgb", reference="scene", units="relative", gain=1.2)
        pattern += [1.35, 1.8, 0.7]
    if member == "convert_display_luminance":
        p.update(
            model="rgb",
            reference="display",
            units="relative",
            direction="relative_to_nits",
            black_nits=0.1,
            white_nits=160.0,
        )
    if member == "color_to_gray":
        p["gray_kind"] = "linear_y"
    if member == "gray_to_color":
        channels = 1
        p.update(
            components="0",
            gray_kind="linear_y",
            gray_white_x=0.3127,
            gray_white_y=0.329,
        )
    if member == "black_white_to_gray":
        channels = 1
        pattern = [0, 1]
        p.update(components="0", black_value="f32:3dcccccd", white_value="f32:3f4ccccd")
    if member in {"xyz_to_cielab", "cielab_to_xyz", "xyz_to_xyy"}:
        p.update(white_x=0.3127, white_y=0.329)
    if member in {"cielab_to_cielch", "oklab_to_oklch", "rgb_to_hsl", "rgb_to_hsv"}:
        p["output_hue_unit"] = "radian"
    if member in {"cielch_to_cielab", "oklch_to_oklab", "hsl_to_rgb", "hsv_to_rgb"}:
        p["input_hue_unit"] = "radian"
    if member in {"rgb_to_ycbcr_ncl", "ycbcr_ncl_to_rgb"}:
        p["ncl_matrix"] = "bt709"
    if member.startswith(("cielab_to", "oklab_to", "ycbcr_ncl_to")):
        pattern = [0.42, 0.07, -0.15, 0.58, 0.12, 0.04, 0.65, -0.2, 0.12]
    if member.startswith(("cielch_to", "oklch_to")):
        pattern = [0.42, 0.07, 2.5, 0.58, 0.12, -1.3, 0.65, 0.20, 0.71]
    if member == "xyy_to_xyz":
        pattern = [0.28, 0.31, 0.18, 0.34, 0.52, 0.68, 0.45, 0.25, 0.51]
    if member.startswith(("hsl_to", "hsv_to")):
        pattern = [0.18, 0.43, 0.30, 2.1, 0.35, 0.42, 5.52, 0.65, 0.67]
    return [image(channels, pattern)], p
