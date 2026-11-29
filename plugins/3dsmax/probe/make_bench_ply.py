"""Write a random 3DGS PLY of realistic size for bench_fp.ms (per-frame write cost).

Usage:
    python make_bench_ply.py [out.ply] [--count 288000] [--sh-degree 3]
"""

import argparse
from pathlib import Path

import numpy as np


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", nargs="?", default=str(Path(__file__).with_name("bench.ply")))
    ap.add_argument("--count", type=int, default=288000)
    ap.add_argument("--sh-degree", type=int, default=3, choices=[0, 1, 2, 3])
    args = ap.parse_args()

    n = args.count
    rest = 3 * ((args.sh_degree + 1) ** 2 - 1)
    props = ["x", "y", "z", "nx", "ny", "nz", "f_dc_0", "f_dc_1", "f_dc_2"]
    props += [f"f_rest_{k}" for k in range(rest)]
    props += ["opacity", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3"]

    rng = np.random.default_rng(1)
    a = np.zeros((n, len(props)), np.float32)
    a[:, 0:3] = rng.normal(0, 1, (n, 3))
    a[:, 6:9] = rng.normal(0, 0.5, (n, 3))
    a[:, 9:9 + rest] = rng.normal(0, 0.05, (n, rest))
    a[:, 9 + rest] = rng.normal(0, 2, n)
    a[:, 10 + rest:13 + rest] = np.log(rng.uniform(0.002, 0.02, (n, 3)))
    q = rng.normal(0, 1, (n, 4))
    a[:, 13 + rest:] = q / np.linalg.norm(q, axis=1, keepdims=True)

    header = f"ply\nformat binary_little_endian 1.0\nelement vertex {n}\n"
    header += "".join(f"property float {p}\n" for p in props) + "end_header\n"
    with open(args.out, "wb") as f:
        f.write(header.encode("ascii"))
        f.write(a.tobytes())
    print(f"wrote {args.out}: {n} splats, SH degree {args.sh_degree}, {len(props)} floats each")


if __name__ == "__main__":
    main()
