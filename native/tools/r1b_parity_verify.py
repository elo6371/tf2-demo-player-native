#!/usr/bin/env python3
"""r1b_parity_verify.py -- Reproducible R1-b self-test, 1000-ray parity, and bevel-off mutation check.

Runs from a clean checkout of task/r1bc without any .scratch/ dependency:
  1. Generates the deterministic 1000-ray hull corpus (LCG seed 0x5EED1234,
     expected sha256 7fa14840fbe0a52a85ceeafa0d3fb6a71098947581d693708d8c590e6d2a8590)
     and the dedicated cp_sunshine bevel control ray.
  2. Runs `collision_world_probe --self-test` and asserts SELFTEST=PASS.
  3. Runs `collision_world_probe` (1000 rays, --half-extent 6 --mask 0x0200400B)
     on cp_snakewater_final1.bsp and cp_sunshine.bsp, verifying compressed vs
     decompressed cp_sunshine parity (1000/1000 exact).
  4. Optionally verifies a product-side binary (`--product`) matches the probe
     value-for-value across all 1000 rays on both maps (exact 1000/1000).
  5. Optionally verifies [DA] `bsp_hull_dump.exe` (`--da`) using the two-tier
     R1-b gate (sunshine strict 1000/1000; snakewater ss=0 905/905 strict +
     ss=1 95/95 flags exact).
  6. Runs `--ignore-bevels` negative controls on snakewater (1000 rays) and
     sunshine (dedicated bevel control ray) and asserts the detector exits 1
     (verdict=FAIL) on both.

Modes:
  python native/tools/r1b_parity_verify.py --selftest
  python native/tools/r1b_parity_verify.py --detect <baseline.txt> <candidate.txt> [--tol 0.001]
  python native/tools/r1b_parity_verify.py --probe <collision_world_probe.exe>
      [--product <product_harness.exe>] [--da <bsp_hull_dump.exe>]
      [--snakewater <cp_snakewater_final1.bsp>] [--sunshine <cp_sunshine.bsp>]
      [--sunshine-decomp <cp_sunshine-decompressed.bsp>] [--out-dir <dir>]
"""
from __future__ import annotations

import argparse
import hashlib
import lzma
import math
import os
import re
import struct
import subprocess
import sys
import tempfile

SEED = 0x5EED1234
COUNT = 1000
EXPECTED_RAYS_SHA256 = "7fa14840fbe0a52a85ceeafa0d3fb6a71098947581d693708d8c590e6d2a8590"
DEFAULT_SNAKEWATER = "D:/SteamLibrary/steamapps/common/Team Fortress 2/tf/maps/cp_snakewater_final1.bsp"
DEFAULT_SUNSHINE = "D:/SteamLibrary/steamapps/common/Team Fortress 2/tf/maps/cp_sunshine.bsp"
BEVEL_CONTROL_RAY = "-2532.0 8376.0 105.0 -2532.0 8376.0 134.0"

LINE_RE = re.compile(
    r"ray=(\d+)\s+fraction=([-+0-9.eE]+)\s+"
    r"normal=([-+0-9.eE]+),([-+0-9.eE]+),([-+0-9.eE]+)\s+"
    r"startsolid=([01])\s+allsolid=([01])"
)


def generate_rays_hull(path: str) -> str:
    state = SEED

    def rnd() -> float:
        nonlocal state
        state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
        return state / 4294967296.0

    rays: list[tuple[float, float, float, float, float, float]] = []
    for _ in range(600):
        sx = rnd() * 4000.0 - 2000.0
        sy = rnd() * 4000.0 - 2000.0
        sz = 1200.0 + rnd() * 800.0
        ex = sx + rnd() * 600.0 - 300.0
        ey = sy + rnd() * 600.0 - 300.0
        ez = -600.0 + rnd() * 600.0
        rays.append((sx, sy, sz, ex, ey, ez))
    for _ in range(400):
        sx = rnd() * 5000.0 - 2500.0
        sy = rnd() * 5000.0 - 2500.0
        sz = -200.0 + rnd() * 1400.0
        ex = rnd() * 5000.0 - 2500.0
        ey = rnd() * 5000.0 - 2500.0
        ez = -200.0 + rnd() * 1400.0
        rays.append((sx, sy, sz, ex, ey, ez))

    lines = [
        f"# r1b hull rays v1 count={len(rays)} seed=0x{SEED:08X} halfextent=6 mask=0x0200400B",
        "# columns: sx sy sz ex ey ez (world space floats)",
    ]
    for r in rays:
        lines.append("%.4f %.4f %.4f %.4f %.4f %.4f" % r)
    payload = ("\r\n".join(lines) + "\r\n").encode("ascii")
    with open(path, "wb") as fh:
        fh.write(payload)
    return hashlib.sha256(payload).hexdigest()


def generate_sunshine_bevel_ray(path: str) -> None:
    lines = [
        "# r1b bevel control ray v1 count=1 seed=derived halfextent=6 mask=0x0200400B",
        "# columns: sx sy sz ex ey ez (world space floats)",
        BEVEL_CONTROL_RAY,
    ]
    with open(path, "wb") as fh:
        fh.write(("\n".join(lines)).encode("ascii"))


def decompress_vbsp(src: str, dst: str) -> str:
    data = open(src, "rb").read()
    if data[:4] != b"VBSP":
        raise RuntimeError(f"not a VBSP file: {src}")
    entries = [list(struct.unpack("<iiii", data[8 + i * 16 : 8 + i * 16 + 16])) for i in range(64)]
    blobs: list[bytes] = []
    for offset, length, _ver, _fourcc in entries:
        if offset > 0 and length > 0:
            raw = data[offset : offset + length]
            if raw[:4] == b"LZMA":
                actual_size, lzma_size = struct.unpack("<ii", raw[4:12])
                payload = raw[17 : 17 + min(lzma_size, len(raw) - 17)]
                stream = raw[12:17] + struct.pack("<Q", actual_size) + payload
                blobs.append(lzma.decompress(stream, format=lzma.FORMAT_ALONE))
            else:
                blobs.append(raw)
        else:
            blobs.append(b"")

    offsets: list[int] = []
    cursor = 8 + 64 * 16
    for blob in blobs:
        if not blob:
            offsets.append(0)
            continue
        cursor += (-cursor) % 4
        offsets.append(cursor)
        cursor += len(blob)

    table = bytearray()
    for i, blob in enumerate(blobs):
        table += struct.pack("<iiii", offsets[i], len(blob), entries[i][2], entries[i][3])

    out = bytearray(data[:8])
    out += table
    for i, blob in enumerate(blobs):
        if not blob:
            continue
        out += b"\x00" * (offsets[i] - len(out))
        out += blob
    with open(dst, "wb") as fh:
        fh.write(out)
    return hashlib.sha256(out).hexdigest()


def load_rows(path: str) -> dict[int, tuple[float, tuple[float, float, float], int, int]]:
    rows: dict[int, tuple[float, tuple[float, float, float], int, int]] = {}
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = LINE_RE.search(line)
            if not m:
                continue
            idx = int(m.group(1))
            rows[idx] = (
                float(m.group(2)),
                (float(m.group(3)), float(m.group(4)), float(m.group(5))),
                int(m.group(6)),
                int(m.group(7)),
            )
    return rows


def angle_between(a: tuple[float, float, float], b: tuple[float, float, float]) -> float:
    if a == b:
        return 0.0
    na = math.sqrt(sum(v * v for v in a))
    nb = math.sqrt(sum(v * v for v in b))
    if na < 1e-9 or nb < 1e-9:
        return 0.0
    dot = sum(x * y for x, y in zip(a, b)) / (na * nb)
    return math.acos(max(-1.0, min(1.0, dot)))


def evaluate_parity(
    ours_rows: dict[int, tuple[float, tuple[float, float, float], int, int]],
    ref_rows: dict[int, tuple[float, tuple[float, float, float], int, int]],
    tol: float = 1e-3,
    subset: list[int] | None = None,
) -> dict[str, object]:
    keys = subset if subset is not None else sorted(set(ours_rows) & set(ref_rows))
    max_df = 0.0
    worst_ray = -1
    max_angle = 0.0
    max_dn = 0.0
    ss_mismatch = 0
    allsolid_mismatch = 0
    class_mismatch = 0
    over = 0
    exact = 0
    for i in keys:
        af, an, ass, aall = ours_rows[i]
        bf, bn, bss, ball = ref_rows[i]
        df = abs(af - bf)
        dn = max(abs(an[k] - bn[k]) for k in range(3))
        ang = angle_between(an, bn)
        if df > max_df:
            max_df = df
            worst_ray = i
        max_angle = max(max_angle, ang)
        max_dn = max(max_dn, dn)
        if af == bf and an == bn and ass == bss and aall == ball:
            exact += 1
        if ass != bss:
            ss_mismatch += 1
        if aall != ball:
            allsolid_mismatch += 1
        if (af < 1.0) != (bf < 1.0):
            class_mismatch += 1
        if df > tol or (dn > tol if tol == 0.0 else ang > tol):
            over += 1
    passed = (
        len(keys) > 0
        and len(ours_rows) == len(ref_rows)
        and over == 0
        and ss_mismatch == 0
        and allsolid_mismatch == 0
        and class_mismatch == 0
    )
    return {
        "rows": len(keys),
        "ours": len(ours_rows),
        "ref": len(ref_rows),
        "exact": exact,
        "max_df": max_df,
        "worst_ray": worst_ray,
        "max_angle": max_angle,
        "max_dn": max_dn,
        "ss_mismatch": ss_mismatch,
        "allsolid_mismatch": allsolid_mismatch,
        "class_mismatch": class_mismatch,
        "over_tol": over,
        "tol": tol,
        "verdict": "PASS" if passed else "FAIL",
    }


def detect_files(baseline_path: str, candidate_path: str, tol: float) -> int:
    a = load_rows(baseline_path)
    b = load_rows(candidate_path)
    if not a or not b:
        print(f"PARITY=BAD_INPUT ours={len(a)} da={len(b)}")
        return 2
    res = evaluate_parity(a, b, tol=tol)
    print(
        f"rows ours={res['ours']} da={res['ref']} common={res['rows']} "
        f"max_dfraction={res['max_df']:.9f} worst_ray={res['worst_ray']} "
        f"max_dnormal={res['max_angle']:.9f}"
    )
    print(
        f"startsolid_mismatch={res['ss_mismatch']} "
        f"allsolid_mismatch={res['allsolid_mismatch']} "
        f"class_mismatch={res['class_mismatch']} "
        f"over_tol={res['over_tol']} tol={tol:g} verdict={res['verdict']}"
    )
    return 0 if res["verdict"] == "PASS" else 1


def run_cmd(cmd: list[str], stdout_path: str | None = None) -> tuple[int, str]:
    env = os.environ.copy()
    env["MSYS2_ARG_CONV_EXCL"] = "*"
    proc = subprocess.run(cmd, capture_output=True, text=True, env=env)
    if stdout_path is not None:
        with open(stdout_path, "w", encoding="utf-8") as fh:
            fh.write(proc.stdout)
    return proc.returncode, proc.stdout + proc.stderr


def run_selftest_unit() -> int:
    with tempfile.TemporaryDirectory(prefix="r1b_selftest_") as tmp:
        rays_path = os.path.join(tmp, "rays-hull.txt")
        sha = generate_rays_hull(rays_path)
        if sha != EXPECTED_RAYS_SHA256:
            print(f"FAIL rays-hull sha256={sha} expected={EXPECTED_RAYS_SHA256}")
            return 1
        a_path = os.path.join(tmp, "a.txt")
        b_path = os.path.join(tmp, "b.txt")
        c_path = os.path.join(tmp, "c.txt")
        with open(a_path, "w", encoding="utf-8") as fh:
            fh.write("ray=0 fraction=0.500000000 normal=0.000000000,0.000000000,1.000000000 startsolid=0 allsolid=0\n")
        with open(b_path, "w", encoding="utf-8") as fh:
            fh.write("ray=0 fraction=0.500000000 normal=0.000000000,0.000000000,1.000000000 startsolid=0 allsolid=0\n")
        with open(c_path, "w", encoding="utf-8") as fh:
            fh.write("ray=0 fraction=0.300000000 normal=0.000000000,0.000000000,1.000000000 startsolid=0 allsolid=0\n")
        if detect_files(a_path, b_path, 1e-3) != 0:
            print("FAIL identical rows did not pass")
            return 1
        if detect_files(a_path, c_path, 1e-3) != 1:
            print("FAIL mutated row did not fail")
            return 1
    print("R1B_VERIFY_SELFTEST=PASS")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="R1-b reproducible parity & bevel mutation verifier")
    parser.add_argument("--selftest", action="store_true", help="run internal self-test")
    parser.add_argument("--detect", nargs=2, metavar=("BASELINE", "CANDIDATE"), help="compare two trace outputs (0=PASS, 1=FAIL)")
    parser.add_argument("--tol", type=float, default=1e-3, help="tolerance for --detect (default 0.001)")
    parser.add_argument("--probe", help="path to collision_world_probe.exe")
    parser.add_argument("--product", help="optional path to product_harness.exe")
    parser.add_argument("--da", help="optional path to [DA] bsp_hull_dump.exe")
    parser.add_argument("--snakewater", default=DEFAULT_SNAKEWATER)
    parser.add_argument("--sunshine", default=DEFAULT_SUNSHINE)
    parser.add_argument("--sunshine-decomp", help="optional pre-decompressed cp_sunshine.bsp")
    parser.add_argument("--out-dir", help="directory for generated outputs (default temp dir)")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest_unit()

    if args.detect:
        return detect_files(args.detect[0], args.detect[1], args.tol)

    if not args.probe:
        parser.error("--probe is required unless --selftest or --detect is used")

    for label, p in [("probe", args.probe), ("snakewater", args.snakewater), ("sunshine", args.sunshine)]:
        if not os.path.isfile(p):
            print(f"FAIL missing {label}: {p}")
            return 2

    temp_ctx = tempfile.TemporaryDirectory(prefix="r1b_verify_") if not args.out_dir else None
    out_dir = args.out_dir if args.out_dir else temp_ctx.name
    os.makedirs(out_dir, exist_ok=True)

    try:
        # 1. Self-test
        rc, self_out = run_cmd([args.probe, "--self-test"])
        print(self_out.strip())
        if rc != 0 or "SELFTEST=PASS" not in self_out:
            print(f"FAIL collision_world_probe --self-test rc={rc}")
            return 1

        # 2. Deterministic ray files
        rays_path = os.path.join(out_dir, "rays-hull.txt")
        rays_sha = generate_rays_hull(rays_path)
        print(f"rays_hull sha256={rays_sha}")
        if rays_sha != EXPECTED_RAYS_SHA256:
            print(f"FAIL rays-hull sha256 mismatch (expected {EXPECTED_RAYS_SHA256})")
            return 1

        bevel_ray_path = os.path.join(out_dir, "rays-bevel-sunshine.txt")
        generate_sunshine_bevel_ray(bevel_ray_path)

        # 3. Probe sweeps + compressed vs decompressed sunshine check
        probe_snake = os.path.join(out_dir, "probe-snakewater.txt")
        probe_sun = os.path.join(out_dir, "probe-sunshine.txt")
        probe_sun_dec = os.path.join(out_dir, "probe-sunshine-decompressed.txt")
        sun_decomp = args.sunshine_decomp or os.path.join(out_dir, "cp_sunshine-decompressed.bsp")
        if not args.sunshine_decomp:
            dec_sha = decompress_vbsp(args.sunshine, sun_decomp)
            print(f"sunshine_decomp sha256={dec_sha}")

        for label, bsp_path, out_file in [
            ("snakewater", args.snakewater, probe_snake),
            ("sunshine", args.sunshine, probe_sun),
            ("sunshine-decompressed", sun_decomp, probe_sun_dec),
        ]:
            rc, out = run_cmd(
                [args.probe, bsp_path, "--rays", rays_path, "--half-extent", "6", "--mask", "0x0200400B"],
                out_file,
            )
            if rc != 0:
                print(f"FAIL probe {label} rc={rc}\n{out}")
                return 1
            summary = [ln for ln in out.splitlines() if ln.startswith("hull:")]
            print(f"[{label}] {summary[-1] if summary else 'ok'}")

        snake_rows = load_rows(probe_snake)
        sun_rows = load_rows(probe_sun)
        sun_dec_rows = load_rows(probe_sun_dec)
        cmp_dec = evaluate_parity(sun_rows, sun_dec_rows, tol=0.0)
        print(f"sunshine compressed vs decompressed: exact={cmp_dec['exact']}/{cmp_dec['rows']} max_df={cmp_dec['max_df']:.9f}")
        if cmp_dec["exact"] != COUNT or cmp_dec["verdict"] != "PASS":
            print("FAIL sunshine compressed vs decompressed mismatch")
            return 1

        # 4. Product vs probe exact 1000-ray parity (if product harness provided)
        if args.product:
            for label, bsp_path, probe_rows in [
                ("snakewater", args.snakewater, snake_rows),
                ("sunshine", args.sunshine, sun_rows),
            ]:
                prod_file = os.path.join(out_dir, f"product-{label}.txt")
                rc, out = run_cmd([args.product, bsp_path, "--rays", rays_path, "--half-extent", "6"], prod_file)
                if rc != 0:
                    print(f"FAIL product {label} rc={rc}\n{out}")
                    return 1
                prod_rows = load_rows(prod_file)
                exact_res = evaluate_parity(prod_rows, probe_rows, tol=0.0)
                print(
                    f"PRODUCT_VS_PROBE_{label}: rows={exact_res['rows']} exact={exact_res['exact']} "
                    f"max_df={exact_res['max_df']:.9f} max_dn={exact_res['max_dn']:.9f} "
                    f"ss_mismatch={exact_res['ss_mismatch']} allsolid_mismatch={exact_res['allsolid_mismatch']}"
                )
                if exact_res["exact"] != COUNT or exact_res["verdict"] != "PASS":
                    print(f"FAIL product vs probe {label}")
                    return 1

        # 5. DA two-tier parity (if bsp_hull_dump.exe provided)
        if args.da:
            da_snake = os.path.join(out_dir, "da-snakewater.txt")
            da_sun = os.path.join(out_dir, "da-sunshine.txt")
            for label, bsp_path, out_file in [("snakewater", args.snakewater, da_snake), ("sunshine", sun_decomp, da_sun)]:
                rc, out = run_cmd([args.da, bsp_path, "--rays", rays_path, "--half-extent", "6", "--mask", "0x0200400B"], out_file)
                if rc != 0:
                    print(f"FAIL DA {label} rc={rc}\n{out}")
                    return 1

            da_sun_rows = load_rows(da_sun)
            sun_da_res = evaluate_parity(sun_rows, da_sun_rows, tol=1e-3)
            print(
                f"DA_PARITY_sunshine: rows={sun_da_res['rows']} max_df={sun_da_res['max_df']:.9f} "
                f"max_ang={sun_da_res['max_angle']:.9f} over_tol={sun_da_res['over_tol']} "
                f"ss_mismatch={sun_da_res['ss_mismatch']} allsolid_mismatch={sun_da_res['allsolid_mismatch']} "
                f"verdict={sun_da_res['verdict']}"
            )
            if sun_da_res["verdict"] != "PASS":
                print("FAIL DA sunshine strict parity")
                return 1

            da_snake_rows = load_rows(da_snake)
            ss0_idx = [i for i in sorted(snake_rows) if snake_rows[i][2] == 0]
            ss1_idx = [i for i in sorted(snake_rows) if snake_rows[i][2] == 1]
            t1 = evaluate_parity(snake_rows, da_snake_rows, tol=1e-3, subset=ss0_idx)
            t2_ss = sum(1 for i in ss1_idx if snake_rows[i][2] != da_snake_rows[i][2])
            t2_all = sum(1 for i in ss1_idx if snake_rows[i][3] != da_snake_rows[i][3])
            strict_all = evaluate_parity(snake_rows, da_snake_rows, tol=1e-3)
            print(
                f"DA_PARITY_snakewater_tier1(ss=0): rows={t1['rows']} max_df={t1['max_df']:.9f} "
                f"max_ang={t1['max_angle']:.9f} over_tol={t1['over_tol']} verdict={t1['verdict']}"
            )
            print(
                f"DA_PARITY_snakewater_tier2(ss=1): rows={len(ss1_idx)} "
                f"ss_mismatch={t2_ss} allsolid_mismatch={t2_all} (strict all over_tol={strict_all['over_tol']})"
            )
            if t1["verdict"] != "PASS" or t2_ss != 0 or t2_all != 0:
                print("FAIL DA snakewater two-tier parity")
                return 1

        # 6. Bevel-off negative controls (detector MUST exit 1 / FAIL)
        mut_snake = os.path.join(out_dir, "mutated-snakewater.txt")
        rc, _ = run_cmd(
            [args.probe, args.snakewater, "--rays", rays_path, "--half-extent", "6", "--mask", "0x0200400B", "--ignore-bevels"],
            mut_snake,
        )
        if rc != 0:
            print(f"FAIL mutated snakewater probe exited rc={rc}")
            return 1
        print("-- bevel-off mutation detector: snakewater 1000 rays --")
        snake_det_rc = detect_files(probe_snake, mut_snake, tol=1e-3)
        if snake_det_rc != 1:
            print(f"FAIL snakewater bevel-off mutation did not trigger red (rc={snake_det_rc})")
            return 1

        ctrl_sun = os.path.join(out_dir, "bevel-control-sunshine.txt")
        ctrl_sun_mut = os.path.join(out_dir, "bevel-control-sunshine-mutated.txt")
        rc1, _ = run_cmd(
            [args.probe, args.sunshine, "--rays", bevel_ray_path, "--half-extent", "6", "--mask", "0x0200400B"],
            ctrl_sun,
        )
        rc2, _ = run_cmd(
            [args.probe, args.sunshine, "--rays", bevel_ray_path, "--half-extent", "6", "--mask", "0x0200400B", "--ignore-bevels"],
            ctrl_sun_mut,
        )
        if rc1 != 0 or rc2 != 0:
            print(f"FAIL sunshine bevel control probe rc=({rc1},{rc2})")
            return 1
        print("-- bevel-off mutation detector: sunshine control ray --")
        sun_det_rc = detect_files(ctrl_sun, ctrl_sun_mut, tol=1e-3)
        if sun_det_rc != 1:
            print(f"FAIL sunshine bevel-off control did not trigger red (rc={sun_det_rc})")
            return 1

        print("R1B_FULL_VERIFICATION=PASS")
        return 0
    finally:
        if temp_ctx is not None:
            temp_ctx.cleanup()


if __name__ == "__main__":
    sys.exit(main())
