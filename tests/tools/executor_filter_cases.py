"""Finite image, spectrum and multiresolution fixtures for the CPU profiles."""

import re
import struct


def filter_case(key, n):
    family, op = key.split(".", 1)
    if family not in {"filter", "restoration", "frequency"}:
        return None
    op = re.sub(r"_(strict|accelerated_apple_silicon|accelerated_x86_64)$", "", op)
    axes = dict(x_axis=1, y_axis=0)
    box = dict(axes, width=3, height=3, anchor_x=1, anchor_y=1, boundary="reflect_half")
    fir = dict(axes, anchor_x=1, anchor_y=1, shape="same", boundary="reflect_half")
    v = ("f32", [n, n], None)
    scalar = lambda x: ("f64", [1], [x])
    vec = ("f64", [3], [1.0, 2.0, 1.0])
    kernel = ("f64", [3, 3], [1.0, 2.0, 1.0, 2.0, 4.0, 2.0, 1.0, 2.0, 1.0])
    wavelets = (
        "haar_mean_lifting_v1",
        "cdf53_float_lifting_v1",
        "stationary_haar_mean_v1",
    )

    def bands(profile):
        if profile == "pyramid_binomial5_v1":
            names = ["detail_0", "base"]
            side = [n, (n + 1) // 2]
        else:
            names = ["LH_y_1", "HL_x_1", "HH_1", "LL"]
            side = [n if profile.startswith("stationary_") else (n + 1) // 2] * 4
        members = [
            dict(key=name, dtype="f32", shape=[k, k]) for name, k in zip(names, side)
        ]
        values = [[0.125 * (-1) ** i, 0.25, 0.375] for i in range(len(names))]
        return (
            dict(id="photospider.filter_bands." + profile, version=1, tensors=members),
            values,
        ), [("f32", m["shape"], p) for m, p in zip(members, values)]

    def rgb(primaries, transfer, association, reference):
        text = lambda s: bytes([len(s)]) + s.encode()
        group = text("rgb") + struct.pack("<H", 3)
        for i, role in enumerate(("red", "green", "blue")):
            group += (
                struct.pack("<Q", i)
                + text("")
                + text(role)
                + text("relative")
                + bytes(3)
            )
        group += b"".join(
            map(text, ("rgb", primaries, transfer, reference, association))
        )
        group += (
            b"\x01"
            + struct.pack("<dd", 0.3127, 0.329)
            + bytes(2)
            + text("relative-v1")
            + bytes(3)
        )
        return (
            b"TDM4"
            + bytes([2])
            + bytes(12)
            + struct.pack("<H", 1)
            + group
            + bytes(2)
            + text("relative-v1")
            + bytes(2)
        ).hex()

    def image():
        layout = dict(spatial=True, height_axis=0, width_axis=1, channel_axis=2)
        return dict(
            id="photospider.tensor",
            version=1,
            tensors=[dict(key="samples", shape=[n, n, 3], dtype="f32", layout=layout)],
        ), [None]

    if family == "filter":
        conv = dict(fir, bias=0.0, normalization="sum", cval=0.0)
        blur = dict(axes, radius_x=1, radius_y=2, sigma_x=0.9, sigma_y=1.1)
        bilateral = dict(
            axes,
            radius_y=1,
            radius_x=1,
            sigma_space_y=1.2,
            sigma_space_x=0.8,
            sigma_range=0.7,
            metric_scale="1.0",
            boundary="reflect_half",
        )
        guided = dict(axes, radius_y=1, radius_x=1, epsilon=0.03)
        gather = dict(
            axes,
            component_axis=-1,
            max_radius=2.0,
            broadcast="scalar",
            boundary="clamp",
        )
        cases = {
            "convolve2d": ([v, kernel], conv),
            "correlate2d": ([v, kernel], conv),
            "normalized_convolution": (
                [v, ("f32", [n, n], [0.25, 0.75, 1.0]), kernel],
                dict(fir, empty="zero", cval=0.0),
            ),
            "positive_color_blur": (
                [image(), kernel],
                dict(
                    axes,
                    anchor_x=1,
                    anchor_y=1,
                    boundary="reflect_half",
                    group="rgb",
                    input_description=rgb("srgb_rec709", "linear", "straight", "scene"),
                    cval=0.0,
                ),
            ),
            "separable_convolution": ([v, vec, vec], conv),
            "separable_correlation": ([v, vec, vec], conv),
            "box_mean": ([v], dict(box, cval=0.0)),
            "box_sum": ([v], dict(box, cval=0.0)),
            "gaussian_coefficients": ([], dict(blur, x_axis=0)),
            "gaussian_filter": ([v], dict(blur, boundary="reflect_half", cval=0.0)),
            "canny_nms_quantized4": ([v, v, v], dict(axes, low=0.3, high=0.65)),
            "hysteresis_edges": (
                [("u8", [n, n], [0, 1, 1, 0]), ("u8", [n, n], [0, 0, 0, 1])],
                dict(axes, connectivity=8),
            ),
            "gabor_kernel": (
                [],
                dict(
                    frequency=0.2,
                    theta=0.3,
                    phase=0.7,
                    sigma=1.0,
                    aspect=0.8,
                    radius_y=1,
                    radius_x=1,
                    dc="remove",
                    normalization="l1_envelope",
                ),
            ),
            "gabor_response": (
                [
                    v,
                    kernel,
                    ("f64", [3, 3], [-1.0, -2.0, -1.0, 0.0, 0.0, 0.0, 1.0, 2.0, 1.0]),
                ],
                dict(axes, anchor_x=1, anchor_y=1),
            ),
            "gaussian_pyramid": ([v], dict(axes, levels=1)),
            "laplacian_pyramid": ([v], dict(axes, levels=1)),
            "reconstruct_laplacian": ([bands("pyramid_binomial5_v1")[0]], axes),
            "assemble_laplacian_bands": (
                bands("pyramid_binomial5_v1")[1],
                dict(axes, expected_shape=f"{n},{n}", expected_dtype="float32"),
            ),
            "select_band": ([bands("pyramid_binomial5_v1")[0]], {"band": "detail_0"}),
            "local_contrast_tanh": ([v, v], {"amount": 0.8, "detail_scale": 0.2}),
            "local_laplacian_reference": (
                [v],
                dict(
                    axes,
                    detail_exponent=1.0,
                    edge_slope=0.875,
                    edge_threshold=0.25,
                    levels=1,
                ),
            ),
            "directional_post_aa_v1": (
                [v, v],
                dict(axes, component_axis=-1, threshold=0.04, blend=0.8),
            ),
            "variable_box_gather": ([v, scalar(1.5)], gather),
            "variable_disk_gather": ([v, scalar(1.5)], gather),
            "smaa_1x_native": (
                [image()],
                dict(
                    axes,
                    group="rgb",
                    input_description=rgb("srgb", "srgb", "", "display"),
                    profile="smaa_1x_low_luma_v1",
                    resources="iryoku-smaa-71c806a8",
                    guide="internal_luma",
                ),
            ),
            "bilateral": ([v], bilateral),
            "joint_bilateral": ([v, v], dict(bilateral, component_axis=-1)),
            "guided_scalar": (
                [v, v],
                dict(guided, component_axis=-1, guide_metric_scale=1.5),
            ),
            "guided_vector": (
                [("f32", [1, n, n], None), ("f32", [2, n, n], None)],
                dict(
                    guided,
                    y_axis=1,
                    x_axis=2,
                    component_axis=0,
                    guide_metric_scale="1,1.5",
                ),
            ),
        }
        if op in cases:
            return cases[op]
        value = FIELD_PARAMS.get(op)
        if value:
            return [v] * value["input_ports"], value["parameters"]
    if family == "frequency":
        grid = dict(
            axes,
            original_shape=f"{n},{n}",
            schema_revision=1,
            packing="full",
            index_order="unshifted",
            norm="backward",
            unit="sample",
            grid_id="executor-spectrum",
            spacing_x=1.0,
            spacing_y=1.0,
            origin_x=0.0,
            origin_y=0.0,
        )
        bits = lambda f: str(struct.unpack("<Q", struct.pack("<d", f))[0])
        window = ("f64", [n, n], [0.25, 0.5, 0.7, 1.0])
        k = ("f64", [17, 17], [0.25, 0.5, 0.75, 1.0])
        conv = dict(axes, anchor_x=8, anchor_y=8, normalization="sum")
        cases = {
            "fft2": ([v, v], grid),
            "ifft2": ([v, v], grid),
            "rfft2": ([v], dict(grid, packing="r2c_x")),
            "irfft2": (
                [("f32", [n, n // 2 + 1], [0.5]), ("f32", [n, n // 2 + 1], [0.0])],
                dict(grid, packing="r2c_x"),
            ),
            "project_hermitian": ([v, v], grid),
            "fftshift": ([v, v], dict(grid, axes="0,1")),
            "ifftshift": ([v, v], dict(grid, index_order="shifted", axes="0,1")),
            "frequency_multiply": (
                [v, v, window, ("f64", [n, n], [0.0])],
                dict(grid, broadcast_axes="", response_unit="dimensionless"),
            ),
            "window2d": ([], dict(kind="hann", sampling="periodic", height=n, width=n)),
            "apply_window": ([v, window], dict(axes, broadcast_axes="")),
            "window_statistics": ([window], {}),
            "radial_frequency_response": (
                [],
                dict(grid, kind="ideal", cutoff=0.2, **{"pass": "low"}),
            ),
            "band_frequency_response": (
                [],
                dict(
                    grid,
                    kind="ideal",
                    cutoff_low=0.1,
                    cutoff_high=0.3,
                    **{"pass": "band"},
                ),
            ),
            "paired_notch_response": (
                [],
                dict(
                    grid,
                    sigma_x=0.04,
                    sigma_y=0.04,
                    depth=0.75,
                    centers_x_bits=bits(0.15),
                    centers_y_bits=bits(0.125),
                ),
            ),
            "dct2": ([v], dict(axes, type="II", norm="ortho")),
            "idct2": ([v], dict(axes, type="II", norm="ortho")),
            "linear_fft_convolution": (
                [v, k],
                dict(
                    conv,
                    shape="same",
                    fft_padding_height=2 * n,
                    fft_padding_width=2 * n,
                ),
            ),
            "circular_fft_convolution": ([v, k], conv),
            "overlap_add": (
                [v, k],
                dict(
                    conv,
                    shape="same",
                    fft_height=256,
                    fft_width=256,
                    block_payload_height=128,
                    block_payload_width=128,
                ),
            ),
            "overlap_save": (
                [v, k],
                dict(
                    conv,
                    shape="same",
                    fft_height=256,
                    fft_width=256,
                    block_payload_height=128,
                    block_payload_width=128,
                ),
            ),
        }
        for prof in wavelets:
            structured, fields = bands(prof)
            cases["decompose_" + prof] = ([v], dict(axes, first_level=0, levels=1))
            cases["inverse_" + prof] = (
                [structured],
                dict(
                    axes, first_level=0, levels=1, original_height=n, original_width=n
                ),
            )
            cases["select_" + prof] = ([structured], {"band": "LL"})
            cases["assemble_" + prof] = (fields, {})
        return cases.get(op)
    if family == "restoration":
        nlm = dict(
            axes,
            component_axis=-1,
            guide_components=1,
            h=0.23,
            metric_scale="1",
            patch_radius=1,
            search_radius=1,
        )
        tv = dict(
            axes,
            **{"lambda": 0.1},
            max_iterations=4,
            tau=0.1,
            sigma=1.2,
            theta=1.0,
            dx=1.0,
            dy=1.0,
        )
        bm3d = dict(
            axes,
            profile="haar_opponent_v1",
            block_size=4,
            search_radius=2,
            group_size=4,
            reference_step=4,
            match_hard=2500 / 65025,
            match_wiener=400 / 65025,
            hard_threshold=2.7,
            kaiser_beta=2.0,
        )
        cases = {
            "nlm_plain": ([v, v], nlm),
            "nlm_noise_corrected": ([v, v, scalar(0.08)], nlm),
            "noise_mad_highpass": ([v, ("u8", [n, n], [1])], dict(axes, min_samples=1)),
            "calibrated_noise_variance": (
                [v],
                dict(gain=2.0, offset=0.1, read_sigma=0.02, below_offset="clamp"),
            ),
            "bm3d_native": ([v, scalar(15 / 255)], bm3d),
            "cbm3d_native": (
                [image(), scalar(15 / 255)],
                dict(
                    bm3d,
                    group="rgb",
                    input_description=rgb("srgb", "srgb", "straight", "display"),
                ),
            ),
            "accumulate_native": ([v, v], dict(divisor=3.0)),
            "wrap_shift": (
                [v],
                dict(
                    axes,
                    shift_y=3,
                    shift_x=-2,
                    expected_shape=f"{n},{n}",
                    expected_dtype="float32",
                ),
            ),
            "threshold_wavelet_details": (
                [bands(wavelets[0])[0], ("f64", [1, 3], [0.05, 0.1, 0.15])],
                dict(
                    axes,
                    original_height=n,
                    original_width=n,
                    first_level=0,
                    total_levels=1,
                    mode="soft",
                ),
            ),
        }
        for mode in ("isotropic", "anisotropic"):
            cases["tv_rof_" + mode] = ([v], tv)
            cases["tv_rof_" + mode + "_early_stop"] = (
                [v],
                dict(tv, check_interval=1, atol=0.0, rtol=0.0),
            )
        return cases.get(op)
    return None


FIELD_PARAMS = {
    "central_gradient": {
        "input_ports": 1,
        "parameters": {
            "normalization": "unit_ramp",
            "spacing_x": 0.75,
            "spacing_y": 1.25,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "detail_gain": {"input_ports": 2, "parameters": {"gain": 0.8}},
    "difference_of_gaussians": {
        "input_ports": 1,
        "parameters": {
            "gain": 0.75,
            "radius_large": 3,
            "radius_small": 2,
            "ratio": 1.6,
            "sigma_small": 1.1,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "gradient_magnitude": {"input_ports": 2, "parameters": {"norm": "l2"}},
    "gradient_orientation": {"input_ports": 2, "parameters": {"unit": "radian"}},
    "hessian2d": {
        "input_ports": 1,
        "parameters": {"dx": 0.75, "dy": 1.25, "x_axis": 1, "y_axis": 0},
    },
    "laplacian4": {
        "input_ports": 1,
        "parameters": {"dx": 0.75, "dy": 1.25, "scale": 0.7, "x_axis": 1, "y_axis": 0},
    },
    "laplacian8_isotropic": {
        "input_ports": 1,
        "parameters": {"s": 0.75, "scale": 0.7, "x_axis": 1, "y_axis": 0},
    },
    "local_covariance": {
        "input_ports": 2,
        "parameters": {
            "anchor_x": 2,
            "anchor_y": 2,
            "boundary": "reflect_half",
            "ddof": 1,
            "height": 5,
            "width": 5,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "local_mean_variance": {
        "input_ports": 1,
        "parameters": {
            "anchor_x": 2,
            "anchor_y": 2,
            "boundary": "reflect_half",
            "ddof": 1,
            "height": 5,
            "width": 5,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "log_filter": {
        "input_ports": 1,
        "parameters": {
            "boundary": "reflect_half",
            "cval": 0.25,
            "radius": 3,
            "scale_normalized": True,
            "sigma": 1.1,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "log_kernel": {
        "input_ports": 0,
        "parameters": {"radius": 3, "scale_normalized": True, "sigma": 1.1},
    },
    "scharr_gradient": {
        "input_ports": 1,
        "parameters": {
            "normalization": "unit_ramp",
            "spacing_x": 0.75,
            "spacing_y": 1.25,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "sobel_gradient": {
        "input_ports": 1,
        "parameters": {
            "normalization": "unit_ramp",
            "spacing_x": 0.75,
            "spacing_y": 1.25,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "structure_tensor2d": {
        "input_ports": 2,
        "parameters": {
            "anchor_x": 2,
            "anchor_y": 2,
            "height": 5,
            "width": 5,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
    "symmetric_eigen2d": {"input_ports": 3, "parameters": {}},
    "unsharp_mask": {
        "input_ports": 1,
        "parameters": {
            "amount": 0.8,
            "boundary": "reflect_half",
            "cval": 0.25,
            "radius_x": 2,
            "radius_y": 2,
            "sigma_x": 1.1,
            "sigma_y": 0.9,
            "threshold": 0.2,
            "x_axis": 1,
            "y_axis": 0,
        },
    },
}
