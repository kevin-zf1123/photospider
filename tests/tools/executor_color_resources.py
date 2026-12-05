"""Construct the resource manifests consumed by external-color benchmark DAGs."""

import ctypes as C
import ctypes.util
import hashlib
import json
from pathlib import Path
import struct


def sig(data):
    return f"{len(data)}:{hashlib.sha256(data).hexdigest()}"


def profiles():
    lib = C.CDLL(ctypes.util.find_library("lcms2"))
    U = C.c_uint32
    P = C.c_void_p

    def bind(name, result, *args):
        f = getattr(lib, name)
        f.restype = result
        f.argtypes = args
        return f

    class XY(C.Structure):
        _fields_ = [(c, C.c_double) for c in "xyY"]

    make = bind(
        "cmsCreateRGBProfile", P, C.POINTER(XY), C.POINTER(XY * 3), C.POINTER(P)
    )
    tone = bind("cmsBuildGamma", P, P, C.c_double)
    release = bind("cmsFreeToneCurve", None, P)

    def rgb(gamma, narrow):
        curve = tone(None, gamma)
        if not curve:
            raise RuntimeError("unable to create tone curve")
        white = XY(0.3127, 0.329, 1)
        primaries = (XY * 3)(
            XY(0.60 if narrow else 0.64, 0.33, 1),
            XY(0.30, 0.57 if narrow else 0.60, 1),
            XY(0.15, 0.10 if narrow else 0.06, 1),
        )
        try:
            return make(
                C.byref(white), C.byref(primaries), (P * 3)(curve, curve, curve)
            )
        finally:
            release(curve)

    handles = [bind("cmsCreate_sRGBProfile", P)(), rgb(1.0, False), rgb(2.2, True)]
    close = bind("cmsCloseProfile", C.c_int, P)
    try:
        if not all(handles):
            raise RuntimeError("unable to create RGB fixture profiles")
        fmt = (1 << 22) | (4 << 16) | (3 << 3)
        transform = bind("cmsCreateTransform", P, P, U, P, U, U, U)(
            handles[0], fmt, handles[1], fmt, 1, 0x140
        )
        if not transform:
            raise RuntimeError("unable to create fixture transform")
        try:
            handles.append(
                bind("cmsTransform2DeviceLink", P, P, C.c_double, U)(
                    transform, 4.3, 128
                )
            )
        finally:
            bind("cmsDeleteTransform", None, P)(transform)
        save = bind("cmsSaveProfileToMem", C.c_int, P, P, C.POINTER(U))
        results = []
        for handle in handles:
            size = U()
            if not handle or not save(handle, None, C.byref(size)):
                raise RuntimeError("invalid ICC fixture size")
            buf = C.create_string_buffer(size.value)
            if not save(handle, buf, C.byref(size)):
                raise RuntimeError("invalid ICC fixture")
            raw = bytearray(buf.raw)
            raw[24:36] = struct.pack(">6H", 2026, 1, 1, 0, 0, 0)
            raw[84:100] = bytes(16)
            results.append(bytes(raw))
        return results
    finally:
        for h in handles:
            if h:
                close(h)


def endpoint(transfer):
    text = lambda x: bytes([len(x)]) + x.encode()
    info = (
        b"".join(map(text, ("rgb", "srgb_rec709", transfer, "scene", "straight")))
        + b"\1"
        + struct.pack("<dd", 0.3127, 0.329)
        + bytes(2)
    )
    ext = text("relative-v1") + bytes(2)
    group = (
        text("color")
        + struct.pack("<H", 3)
        + b"".join(
            struct.pack("<Q", i) + text(role) * 2 + text("relative") + bytes(3)
            for i, role in enumerate(("red", "green", "blue"))
        )
    )
    return (
        b"TDM4"
        + bytes(5)
        + info
        + struct.pack("<H", 1)
        + group
        + info
        + ext
        + bytes(3)
        + ext
    ).hex()


CONFIG = b"""ocio_profile_version: 2.5
environment: {}
search_path: ''
roles: {default: src, scene_linear: dst}
file_rules:
  - !<Rule> {name: Default, colorspace: src}
displays:
  oracle_display:
    - !<View> {name: oracle_view, colorspace: dst}
looks:
  - !<Look>
    name: oracle_look
    process_space: dst
    transform: !<MatrixTransform> {matrix: [1.05, 0, 0, 0, 0, 0.95, 0, 0, 0, 0, 1.10, 0, 0, 0, 0, 1], offset: [0.02, 0.01, -0.01, 0]}
named_transforms:
  - !<NamedTransform>
    name: oracle_named
    transform: !<MatrixTransform> {matrix: [0.75, 0.10, 0, 0, 0, 1.20, 0.05, 0, 0.04, 0, 0.90, 0, 0, 0, 0, 1], offset: [0.03, -0.01, 0.02, 0]}
colorspaces:
  - !<ColorSpace>
    name: src
    bitdepth: 32f
    isdata: false
    allocation: uniform
    to_scene_reference: !<MatrixTransform> {matrix: [0.90, 0.05, 0, 0, 0.02, 1.10, 0.03, 0, 0, 0.04, 0.80, 0, 0, 0, 0, 1], offset: [0.01, -0.02, 0.03, 0]}
  - !<ColorSpace> {name: dst, bitdepth: 32f, isdata: false, allocation: uniform}
"""
LUT = b"Version 1\nFrom 0 1\nLength 2\nComponents 3\n{\n0 0.1 0.2\n1 0.9 0.8\n}\n"
TREE = b"""!<GroupTransform>
  children:
    - !<MatrixTransform> {matrix: [0.85, 0.08, 0, 0, 0, 1.05, 0.02, 0, 0.03, 0, 0.95, 0, 0, 0, 0, 1], offset: [0.01, 0.02, 0.03, 0]}
    - !<ExposureContrastTransform> {style: linear, exposure: 0.25, contrast: 1.1, gamma: 0.9, pivot: 0.18}
"""


def export_resources(runner, basedir):
    from executor_benchmark_cases import write_case

    srgb, linear, narrow, link = profiles()

    def profile(data):
        models = {b"RGB ": "rgb", b"XYZ ": "xyz", b"Lab ": "cielab"}
        return (
            "icc-v1:"
            + models[data[16:20]]
            + ":"
            + models[data[20:24]]
            + ":"
            + data[12:16].decode()
            + ":"
            + sig(data)
        )

    chain = (
        b"PSICC1"
        + struct.pack("<BBH", 1, 1, 2)
        + b"".join(
            struct.pack("<BBBQ", d, 1, 2, len(p)) + p
            for d, p in ((0, srgb), (1, linear))
        )
    )
    engine = next(runner.resolve().parent.glob("libphotospider_color_engine.*1*"))
    identify = C.CDLL(str(engine)).ps_color_engine_identity_v1
    identify.restype = C.c_char_p
    identify.argtypes = []
    fields = [
        (b"identity", b"engine", b"2.5.2"),
        (b"identity", b"build", identify()),
        (b"identity", b"settings", b"closed-rgb-v1"),
        (b"config", b"", CONFIG),
        (b"spaces", b"dst", b"scene"),
        (b"spaces", b"src", b"scene"),
    ]
    config = b"".join(struct.pack("<Q", len(v)) + v for row in fields for v in row)
    ref = lambda blob: "resource-v1:" + sig(blob)
    ep = endpoint("linear")
    cases = {
        "icc_transform_lcms2_19_1_cpu": (
            dict(source_profile=profile(srgb), destination_profile=profile(linear)),
            [srgb, linear],
        ),
        "icc_apply_devicelink_lcms2_19_1_cpu": (
            dict(
                link_profile=profile(link), entry_space=endpoint("srgb"), exit_space=ep
            ),
            [link],
        ),
        "icc_transform_chain_lcms2_19_1_cpu": (
            dict(stages="chain-v1:rgb:rgb:0:0:" + sig(chain)),
            [chain],
        ),
        "softproof_lcms2_19_1_cpu": (
            dict(
                source_profile=profile(srgb),
                proof_profile=profile(narrow),
                display_profile=profile(linear),
            ),
            [srgb, narrow, linear],
        ),
        "gamut_alarm_lcms2_19_1_source_dims_v1_cpu": (
            dict(source_profile=profile(srgb), proof_profile=profile(narrow)),
            [srgb, narrow],
        ),
        "ocio_convert_space_2_5_2_cpu": (
            dict(
                config=ref(config),
                source_space="name:src",
                destination_space="name:dst",
            ),
            [config],
        ),
        "ocio_display_view_2_5_2_cpu": (
            dict(
                config=ref(config),
                source_space="name:src",
                display="oracle_display",
                view="oracle_view",
            ),
            [config],
        ),
        "ocio_looks_2_5_2_cpu": (
            dict(
                config=ref(config),
                source_space="name:src",
                destination_space="name:dst",
                looks="+oracle_look",
            ),
            [config],
        ),
        "ocio_named_transform_2_5_2_cpu": (
            dict(
                config=ref(config),
                named_transform="name:oracle_named",
                entry_space=ep,
                exit_space=ep,
            ),
            [config],
        ),
        "ocio_file_transform_2_5_2_cpu": (
            dict(
                file="file-v1:" + b"oracle.spi1d".hex() + ":" + sig(LUT),
                interpolation="linear",
                entry_space=ep,
                exit_space=ep,
            ),
            [LUT],
        ),
        "ocio_transform_tree_2_5_2_cpu": (
            dict(tree=ref(TREE), entry_space=ep, exit_space=ep),
            [TREE],
        ),
    }
    for base, (params, blobs) in cases.items():
        key = "color." + base
        folder = basedir / key
        input_ref = (
            "f32",
            [1024, 1024, 3],
            [0.18, 0.35, 0.70, 0.8, 0.15, 0.42, 0.48, 0.52, 0.67],
        )
        write_case(
            folder,
            key,
            1,
            ["mask" if base.startswith("gamut_alarm") else "values"],
            ([input_ref], dict(params, axis=2, components="0,1,2")),
        )
        manifest = dict(format="photospider.resources", version=1, resources=[])
        for raw in blobs:
            digest = hashlib.sha256(raw).hexdigest()
            (basedir / (digest + ".resource")).write_bytes(raw)
            manifest["resources"].append(
                dict(
                    path="../" + digest + ".resource",
                    byte_length=len(raw),
                    sha256=digest,
                )
            )
        (folder / "resources.json").write_text(json.dumps(manifest))


if __name__ == "__main__":
    import sys

    export_resources(Path(sys.argv[1]), Path(sys.argv[2]))
