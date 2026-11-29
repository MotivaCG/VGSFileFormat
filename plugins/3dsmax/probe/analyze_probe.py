"""Compare a 3ds Max channel dump (probe_dump.ms) with the synthetic PLY's
expected values (make_probe_ply.py) and report which conventions hold.

Usage:
    python analyze_probe.py [vgs_probe.expected.json] [vgs_probe.max.json]

Every hypothesis is checked on all points; the report prints the worst error
of each, so a convention is only accepted when it fits every test point.
"""

import json
import math
import re
import sys
from pathlib import Path

import numpy as np

TOL = 1e-4
NAME_PREFIX = "Autodesk 3dsmax "


def load_dump(path: Path):
    text = path.read_text(encoding="utf-8", errors="replace")
    text = re.sub(r"(?<![\w.])-?nan(?![\w.])", "NaN", text, flags=re.I)
    text = re.sub(r"(?<![\w.])(-?)inf(?![\w.])", r"\1Infinity", text, flags=re.I)
    dump = json.loads(text)
    channels = {}
    for c in dump["channels"]:
        short = c["name"][len(NAME_PREFIX):] if c["name"].startswith(NAME_PREFIX) else c["name"]
        channels[short] = c
    return dump, channels


def sigmoid(x):
    return 1.0 / (1.0 + math.exp(-x))


def qmul(a, b):
    """Hamilton product, quaternions as (w, x, y, z)."""
    aw, ax, ay, az = a
    bw, bx, by, bz = b
    return np.array([
        aw * bw - ax * bx - ay * by - az * bz,
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
    ])


def mat_to_quat(m):
    """Rotation matrix (column vectors) -> (w, x, y, z)."""
    t = np.trace(m)
    if t > 0:
        s = math.sqrt(t + 1.0) * 2
        return np.array([0.25 * s, (m[2, 1] - m[1, 2]) / s, (m[0, 2] - m[2, 0]) / s, (m[1, 0] - m[0, 1]) / s])
    i = int(np.argmax(np.diag(m)))
    j, k = (i + 1) % 3, (i + 2) % 3
    s = math.sqrt(1.0 + m[i, i] - m[j, j] - m[k, k]) * 2
    q = np.zeros(4)
    q[0] = (m[k, j] - m[j, k]) / s
    q[1 + i] = 0.25 * s
    q[1 + j] = (m[j, i] + m[i, j]) / s
    q[1 + k] = (m[k, i] + m[i, k]) / s
    return q


def report(title, hypotheses):
    """hypotheses: list of (label, worst_error). Marks the ones within TOL."""
    print(f"\n{title}")
    best = min(hypotheses, key=lambda h: h[1])
    for label, err in hypotheses:
        mark = "OK " if err <= TOL else "   "
        print(f"  {mark}{label:<48} max err {err:.3g}")
    return best[0] if best[1] <= TOL else None


def main():
    here = Path(__file__).parent
    exp_path = Path(sys.argv[1]) if len(sys.argv) > 1 else here / "vgs_probe.expected.json"
    dump_path = Path(sys.argv[2]) if len(sys.argv) > 2 else exp_path.with_name(exp_path.name.replace(".expected.json", ".max.json"))
    exp = json.loads(exp_path.read_text(encoding="utf-8"))
    dump, ch = load_dump(dump_path)
    pts = exp["points"]
    n = len(pts)
    props = dump.get("properties", {})

    print(f"dump: {dump_path.name}  loaded by: {dump.get('loadedBy')}  class: {dump.get('sourceClass')}")
    print(f"system unit: {dump.get('systemUnit')} x{dump.get('systemScale')}  "
          f"upAxis: {props.get('UpAxis')}  units: {props.get('units')}  preset: {props.get('preSet')}")
    print(f"points: {dump['count']} (expected {n})")
    print("channels: " + ", ".join(f"{k}[{c['id']}:{c['type']}]" for k, c in ch.items()))
    if dump["count"] != n:
        print("point count differs; aborting")
        return 1

    # --- Point matching through the normal tags (nx = 1000 + i ...).
    order = list(range(n))
    tag = ch.get("GS-nx")
    if tag:
        idx = [int(round(v)) - 1000 for v in tag["values"]]
        if sorted(idx) == list(range(n)):
            order = idx
            print("point order: " + ("file order" if idx == list(range(n)) else f"permuted {idx}"))
    ref = [pts[i] for i in order]

    # --- Positions: fit max = M @ file (no translation expected).
    P = np.array([p["pos"] for p in ref])
    Q = np.array(dump["positions"], dtype=float)
    A = np.hstack([P, np.ones((n, 1))])
    sol, *_ = np.linalg.lstsq(A, Q, rcond=None)
    M = sol[:3].T
    t = sol[3]
    fit_err = float(np.abs(A @ sol - Q).max())
    s = abs(np.linalg.det(M)) ** (1 / 3)
    R = M / s
    print("\nPositions: max = s * R @ file + t")
    print(f"  s = {s:.9g} (1/s = {1 / s:.6g})  t = {np.round(t, 6).tolist()}  fit err {fit_err:.3g}")
    print("  R = " + "  ".join(str(np.round(r, 6).tolist()) for r in R))
    ortho = float(np.abs(R @ R.T - np.eye(3)).max())
    print(f"  R orthonormal err {ortho:.3g}, det {np.linalg.det(R):+.6f}")
    qR = mat_to_quat(R)
    print(f"  frame rotation as quat (w,x,y,z) = {np.round(qR, 6).tolist()}")

    # --- Scale.
    sc = np.array(ch["GS-Scale"]["values"], dtype=float)[:, :3]
    raw = np.array([p["scale"] for p in ref])
    report("GS-Scale (point3)", [
        ("s * exp(scale_i), same axis order", float(np.abs(sc - s * np.exp(raw)).max())),
        ("exp(scale_i), no unit factor", float(np.abs(sc - np.exp(raw)).max())),
        ("raw log scale", float(np.abs(sc - raw).max())),
        ("s * exp(scale) axes permuted by R", float(np.abs(sc - s * np.abs(np.exp(raw) @ R.T)).max())),
    ])

    # --- Opacity.
    op = np.array(ch["GS-Opacity"]["values"], dtype=float)
    raw = np.array([p["opacity"] for p in ref])
    report("GS-Opacity (F32)", [
        ("sigmoid(opacity)", float(np.abs(op - [sigmoid(x) for x in raw]).max())),
        ("raw logit", float(np.abs(op - raw).max())),
    ])

    # --- Orientation. Max prints Quat as (x, y, z, w).
    qm = np.array(ch["GS-Orientation"]["values"], dtype=float)
    qm = np.column_stack([qm[:, 3], qm[:, 0], qm[:, 1], qm[:, 2]])  # -> (w, x, y, z)

    def qerr(f):
        worst = 0.0
        for k, p in enumerate(ref):
            q = np.array(p["rot"], dtype=float)
            q = f(q / np.linalg.norm(q))
            worst = max(worst, min(np.abs(qm[k] - q).max(), np.abs(qm[k] + q).max()))
        return float(worst)

    conj = lambda q: q * np.array([1, -1, -1, -1])
    report("GS-Orientation (Quat), file rot_0..3 read as (w, x, y, z)", [
        ("qR * q   (frame change applied, Hamilton)", qerr(lambda q: qmul(qR, q))),
        ("q * qR", qerr(lambda q: qmul(q, qR))),
        ("conj(qR * q)  (Max inverse convention)", qerr(lambda q: conj(qmul(qR, q)))),
        ("q unchanged", qerr(lambda q: q)),
        ("q unchanged, rot_0..3 read as (x, y, z, w)", qerr(lambda q: np.array([q[3], q[0], q[1], q[2]]))),
    ])
    nonunit = [i for i, p in enumerate(ref) if abs(np.linalg.norm(p["rot"]) - 1) > 1e-3]
    if nonunit:
        k = nonunit[0]
        print(f"  non-unit file quat (point {ref[k]['label']}): stored |q| = {np.linalg.norm(qm[k]):.6f}")

    # --- Colour. MAXScript Color is 0..255.
    col = np.array(ch["Color"]["values"], dtype=float)[:, :3] / 255.0
    dc = np.array([p["f_dc"] for p in ref])
    C0 = exp["C0"]
    lin = 0.5 + C0 * dc
    report("Color (BMMColorFloat via MAXScript Color / 255)", [
        ("clamp01(0.5 + C0 * f_dc)", float(np.abs(col - np.clip(lin, 0, 1)).max())),
        ("0.5 + C0 * f_dc (unclamped)", float(np.abs(col - lin).max())),
        ("raw f_dc", float(np.abs(col - dc).max())),
        ("sRGB->linear(clamp01(0.5 + C0 * f_dc))",
         float(np.abs(col - np.where(np.clip(lin, 0, 1) <= 0.04045, np.clip(lin, 0, 1) / 12.92,
                                     ((np.clip(lin, 0, 1) + 0.055) / 1.055) ** 2.4)).max())),
    ])

    # --- SH rest coefficients.
    sh_rest = exp["sh_rest"]
    names = [f"GS-f_rest_{k}" for k in range(sh_rest)]
    missing = [nm for nm in names if nm not in ch]
    if missing:
        print(f"\nSH: missing channels {missing[:4]}{'...' if len(missing) > 4 else ''}")
    else:
        got = np.array([ch[nm]["values"] for nm in names], dtype=float).T
        raw = np.array([p["f_rest"] for p in ref])
        report(f"SH f_rest_0..{sh_rest - 1} (F32 each)", [
            ("raw, same index", float(np.abs(got - raw).max())),
            ("scaled by s", float(np.abs(got - s * raw).max())),
        ])
        extra = [k for k in ch if k.startswith("GS-f_rest_") and k not in names]
        if extra:
            print(f"  extra SH channels: {extra}")

    # --- Normals.
    if all(k in ch for k in ("GS-nx", "GS-ny", "GS-nz")):
        nm = np.column_stack([ch[k]["values"] for k in ("GS-nx", "GS-ny", "GS-nz")]).astype(float)
        raw = np.array([p["normal"] for p in ref])
        report("GS-nx/ny/nz (F32 each)", [
            ("raw, untouched", float(np.abs(nm - raw).max())),
            ("rotated by R", float(np.abs(nm - raw @ R.T).max())),
        ])
    return 0


if __name__ == "__main__":
    sys.exit(main())
