"""Write a tiny 3DGS PLY whose every value is known, to learn how 3ds Max 2027.3
maps PLY attributes onto its Gaussian Splat channels.

Each point tests one convention (scale, opacity, rotation, colour, SH order).
The normals carry an identity tag (nx = 1000 + i, ny = 2000 + i, nz = 3000 + i)
so the analyzer can match Max's points back to the file even if Max reorders
them. Expected raw values are written next to the PLY as JSON.

Usage:
    python make_probe_ply.py [out.ply] [--sh-degree 0..3]
"""

import argparse
import json
import math
import struct
import sys
from pathlib import Path

C0 = 0.28209479177387814


def logit(p: float) -> float:
    return math.log(p / (1.0 - p))


def normalized(q):
    n = math.sqrt(sum(c * c for c in q))
    return [c / n for c in q]


def build_points(sh_rest: int):
    """Return a list of (label, attributes) with PLY-space raw values."""
    base = {
        "scale": [math.log(0.1)] * 3,
        "opacity": 0.0,  # logit(0.5)
        "rot": [1.0, 0.0, 0.0, 0.0],  # rot_0..3 as in the PLY (w first in INRIA)
        "f_dc": [0.0, 0.0, 0.0],
        "f_rest": [0.0] * sh_rest,
    }
    q = normalized([0.7, 0.1, 0.3, 0.5])
    tests = [
        ("base", {}),
        ("scale_aniso", {"scale": [math.log(0.1), math.log(0.2), math.log(0.4)]}),
        ("opacity_025", {"opacity": logit(0.25)}),
        ("opacity_090", {"opacity": logit(0.9)}),
        ("rot_unit", {"rot": q}),
        ("rot_nonunit", {"rot": [2.0 * c for c in q]}),
        ("dc_mid", {"f_dc": [1.0, 0.0, -1.0]}),
        ("dc_out_of_range", {"f_dc": [3.0, 2.0, -3.0]}),
        ("sh_ramp", {"f_rest": [0.01 * (k + 1) for k in range(sh_rest)]}),
        ("scale_unit", {"scale": [0.0, 0.0, 0.0]}),
    ]
    points = []
    for i, (label, over) in enumerate(tests):
        p = {k: (list(v) if isinstance(v, list) else v) for k, v in base.items()}
        p.update(over)
        # Non-collinear, non-symmetric positions so an affine fit is well posed.
        p["pos"] = [float(i + 1), ((i * 7) % 5) + 0.5, ((i * 3) % 4) + 0.25]
        p["normal"] = [1000.0 + i, 2000.0 + i, 3000.0 + i]
        points.append((label, p))
    return points


def write_ply(path: Path, points, sh_rest: int):
    props = ["x", "y", "z", "nx", "ny", "nz", "f_dc_0", "f_dc_1", "f_dc_2"]
    props += [f"f_rest_{k}" for k in range(sh_rest)]
    props += ["opacity", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3"]
    header = ["ply", "format binary_little_endian 1.0", f"element vertex {len(points)}"]
    header += [f"property float {p}" for p in props]
    header.append("end_header")
    with open(path, "wb") as f:
        f.write(("\n".join(header) + "\n").encode("ascii"))
        for _, p in points:
            row = p["pos"] + p["normal"] + p["f_dc"] + p["f_rest"] + [p["opacity"]] + p["scale"] + p["rot"]
            f.write(struct.pack(f"<{len(row)}f", *row))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", nargs="?", default=str(Path(__file__).with_name("vgs_probe.ply")))
    ap.add_argument("--sh-degree", type=int, default=2, choices=[0, 1, 2, 3])
    args = ap.parse_args()

    sh_rest = 3 * ((args.sh_degree + 1) ** 2 - 1)
    points = build_points(sh_rest)
    out = Path(args.out)
    write_ply(out, points, sh_rest)

    expected = {
        "sh_degree": args.sh_degree,
        "sh_rest": sh_rest,
        "C0": C0,
        "points": [dict(label=label, **p) for label, p in points],
    }
    out.with_suffix(".expected.json").write_text(json.dumps(expected, indent=1), encoding="utf-8")
    print(f"wrote {out} ({len(points)} points, SH degree {args.sh_degree}) and {out.with_suffix('.expected.json').name}")


if __name__ == "__main__":
    sys.exit(main())
