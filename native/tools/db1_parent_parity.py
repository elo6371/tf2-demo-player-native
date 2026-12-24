#!/usr/bin/env python3
"""DB-1 parity: the cart prop parent chain and its attachments, three ticks.

Refuses to guess. Two inputs, both taken from a recorded demo:

  reference  the community reference parser's world transform, printed by the
             DB-1 harness around D:/tmp-analyser/db1-harness (its formula is
             src/player/recording.rs:861-878 of TF2 Demo Analyser: position =
             parent_position + parent_turn * origin, rotation = parent_turn *
             rotation, depth < 8, handle & 0x7ff).
  product    demo_open_probe --scan --parent-rows <tick[,tick,...]>, whose world
             position is tf2::native::resolveEntityWorldMatrix -- the same
             function the world pass draws with (native/src/main.cpp:14822).

The criterion is the task's, not a knob: max |world delta| <= 1.0 unit. There is
deliberately NO --max-delta switch; a tolerance you can type on the command line
is a tolerance that gets typed.

Exit codes: 0 PASS, 1 FAIL, 2 BLOCKED (an input is missing), 3 INVALID (the two
dumps do not describe the same thing, or nothing could be paired).
"""

import argparse
import math
import os
import re
import sys
import tempfile

MAX_DELTA = 1.0  # task-7 acceptance: 误差 <= 1 单位. Not overridable.

REF_HEADER = re.compile(r"^tick=(\d+)\s+entities=(\d+)\s*$")
REF_ROW = re.compile(
    r"^world\s+entity=(-?\d+)\s+class=(\S+)\s+local=(\S+)\s+parent=(-?\d+)\s+"
    r"depth=(-?\d+)\s+attach=(-?\d+)\s+ok=(\d+)\s+world=(\S+)\s+angles=(\S+)\s*$"
)
PRODUCT_ROW = "parent_row"
PRODUCT_SUMMARY = "parent_rows"
PRODUCT_COLUMNS = [
    "kind", "tick", "resolvedTick", "entity", "class", "local", "angles",
    "moveParentRaw", "parentIndex", "attachment", "ok", "world", "reason",
]


def parse_vec(text):
    parts = text.split(",")
    if len(parts) != 3:
        raise ValueError("not a 3-vector: %r" % (text,))
    return tuple(float(p) for p in parts)


def parse_reference(path):
    """-> {(tick, entity): dict(class, parent, attach, ok, world)} plus tick set."""
    rows = {}
    ticks = []
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        for line_no, line in enumerate(handle, 1):
            line = line.rstrip("\n")
            header = REF_HEADER.match(line)
            if header:
                ticks.append(int(header.group(1)))
                continue
            match = REF_ROW.match(line)
            if not match:
                continue
            tick = ticks[-1] if ticks else None
            if tick is None:
                raise ValueError("%s:%d: row before any tick header" % (path, line_no))
            entity = int(match.group(1))
            ok = int(match.group(7))
            row = {
                "class": match.group(2),
                "parent": int(match.group(4)),
                "attach": int(match.group(6)),
                "ok": ok,
                # An ok=0 reference row has no world ('none'): the reference did
                # not resolve it, so there is no vector to parse. compare() skips
                # ok!=1 rows; parsing them here refused the whole dump.
                "world": parse_vec(match.group(8)) if ok == 1 else None,
                "line": line_no,
            }
            rows[(tick, entity)] = row
    return rows, set(ticks)


def parse_product(path):
    rows = {}
    ticks = set()
    bad = []
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        for line_no, line in enumerate(handle, 1):
            line = line.rstrip("\n")
            if not line:
                continue
            columns = line.split("\t")
            if columns[0] == PRODUCT_SUMMARY:
                # parent_rows tick <t> resolved <r> available <a> rows <n> ok <k> ...
                if len(columns) < 8:
                    bad.append("%s:%d: short summary row" % (path, line_no))
                    continue
                ticks.add(int(columns[2]))
                continue
            if columns[0] != PRODUCT_ROW:
                continue
            if len(columns) != len(PRODUCT_COLUMNS):
                bad.append("%s:%d: %d columns, expected %d"
                           % (path, line_no, len(columns), len(PRODUCT_COLUMNS)))
                continue
            row = dict(zip(PRODUCT_COLUMNS, columns))
            try:
                key = (int(row["tick"]), int(row["entity"]))
                parsed = {
                    "class": row["class"],
                    "parentIndex": None if row["parentIndex"] == "-" else int(row["parentIndex"]),
                    "attachment": None if row["attachment"] == "-" else int(row["attachment"]),
                    "ok": int(row["ok"]),
                    "world": None if row["world"] == "-" else parse_vec(row["world"]),
                    "reason": row["reason"],
                    "line": line_no,
                }
            except ValueError as error:
                bad.append("%s:%d: %s" % (path, line_no, error))
                continue
            rows[key] = parsed
    return rows, ticks, bad


def compare(ref_rows, ref_ticks, prod_rows, prod_ticks, bad):
    report = {
        "ref_ticks": sorted(ref_ticks),
        "product_ticks": sorted(prod_ticks),
        "paired": 0,
        "delta_max": 0.0,
        "delta_max_key": None,
        "over": [],
        "unpaired_reference": [],
        "product_only": [],
        "parent_mismatch": [],
        "attachment_mismatch": [],
        "bad": list(bad),
    }
    if not ref_ticks:
        report["error"] = "reference dump declares no tick header"
        return report, 3
    if ref_ticks != prod_ticks:
        report["error"] = ("the two dumps were not taken at the same ticks: "
                           "reference %s, product %s"
                           % (sorted(ref_ticks), sorted(prod_ticks)))
        return report, 3

    for key in sorted(ref_rows):
        ref = ref_rows[key]
        prod = prod_rows.get(key)
        if prod is None:
            # A reference row the product never emitted is a hole in the corpus,
            # not a pass: the product has to speak about every entity the
            # reference names at that tick.
            report["unpaired_reference"].append(key)
            continue
        if ref["ok"] != 1:
            continue
        if prod["ok"] != 1:
            report["unpaired_reference"].append(key)
            continue
        report["paired"] += 1
        delta = math.sqrt(sum((a - b) ** 2 for a, b in zip(prod["world"], ref["world"])))
        if delta > report["delta_max"]:
            report["delta_max"] = delta
            report["delta_max_key"] = key
        if delta > MAX_DELTA:
            report["over"].append((key, delta, ref["class"]))
        if ref["parent"] >= 0 and prod["parentIndex"] != ref["parent"]:
            report["parent_mismatch"].append((key, ref["parent"], prod["parentIndex"]))
        if ref["attach"] != 0 and prod["attachment"] != ref["attach"]:
            report["attachment_mismatch"].append((key, ref["attach"], prod["attachment"]))

    for key in sorted(prod_rows):
        if key not in ref_rows:
            # DB-1 gate contract (2026-12-02, docs/reports/DB-1-ROOT-CAUSE):
            # the reference emits parented entities only -- its handle_target
            # returns None for an empty/invalid handle (db1-harness/src/main.rs:
            # 61-67, 267-271). demo_open_probe emits every live entity, so a
            # product row with no resolvable parent can never be named by the
            # reference; counting it as product-only made the gate structurally
            # red (~1716 rows). The exemption is deliberately narrow: a
            # product-only row WITH a parent index is still a failure, because
            # that is a row the parented-only reference should have named.
            if prod_rows[key]["parentIndex"] is None:
                continue
            report["product_only"].append(key)

    if report["paired"] == 0:
        report["error"] = "nothing could be paired: the two dumps share no (tick, entity) with ok=1"
        return report, 3
    failed = (report["over"] or report["unpaired_reference"] or report["parent_mismatch"]
              or report["attachment_mismatch"] or report["product_only"] or report["bad"])
    return report, (1 if failed else 0)


def print_report(report, code):
    print("db1-parent-parity: max_delta=%.6f paired=%d over=%d unpaired=%d product_only=%d "
          "parent_mismatch=%d attachment_mismatch=%d bad_rows=%d"
          % (report["delta_max"], report["paired"], len(report["over"]),
             len(report["unpaired_reference"]), len(report["product_only"]),
             len(report["parent_mismatch"]), len(report["attachment_mismatch"]),
             len(report["bad"])))
    if report.get("delta_max_key") is not None:
        print("db1-parent-parity: worst tick,entity=%s" % (report["delta_max_key"],))
    for key, delta, name in report["over"][:20]:
        print("FAIL over-tolerance tick,entity=%s delta=%.6f class=%s" % (key, delta, name))
    for key in report["unpaired_reference"][:20]:
        print("FAIL unpaired tick,entity=%s (reference row the product did not resolve)" % (key,))
    for key in report["product_only"][:20]:
        print("FAIL product-only tick,entity=%s (row the reference never named)" % (key,))
    for key, want, got in report["parent_mismatch"][:20]:
        print("FAIL parent-index tick,entity=%s reference=%s product=%s" % (key, want, got))
    for key, want, got in report["attachment_mismatch"][:20]:
        print("FAIL attachment tick,entity=%s reference=%s product=%s" % (key, want, got))
    for text in report["bad"][:20]:
        print("FAIL malformed %s" % (text,))
    if report.get("error"):
        print("db1-parent-parity: %s" % (report["error"],))
    verdict = {0: "PASS", 1: "FAIL", 2: "BLOCKED", 3: "INVALID"}[code]
    print("DB1-PARENT-PARITY=%s ticks=%s max_delta=%.6f paired=%d"
          % (verdict, ",".join(str(t) for t in report["ref_ticks"]), report["delta_max"],
             report["paired"]))


def write_fixture(base, product_shift=0.0, drop_parented=False, product_attach=None,
                  product_extra_unparented=False, product_extra_parented=False):
    """Synthetic dumps. Only used by --self-test: they exist to make this script
    itself go red, so that a PASS elsewhere means something."""
    ticks = [10, 20, 30]
    ref_lines = []
    prod_lines = []
    for tick in ticks:
        ref_lines.append("tick=%d entities=3" % tick)
        rows = [
            (1, "CDynamicProp", (100.0, 200.0, 50.0), -1, 0),
            (2, "CDynamicProp", (5.0, 0.0, 2.0), 1, 0),
            (3, "CTFWearable", (0.0, 0.0, 0.0), 2, 3),
        ]
        for entity, name, world, parent, attach in rows:
            # The reference always names the entity; drop_parented removes only the
            # PRODUCT row, which is exactly the hole the gate must catch.
            ref_lines.append("world entity=%d class=%s local=0.0000,0.0000,0.0000 "
                             "parent=%d depth=0 attach=%d ok=1 world=%.4f,%.4f,%.4f "
                             "angles=0.0000,0.0000,0.0000"
                             % (entity, name, parent, attach, world[0], world[1], world[2]))
            if drop_parented and entity == 2:
                continue
            prod_world = (world[0] + product_shift, world[1], world[2])
            prod_attach = attach if product_attach is None else product_attach
            reason = "bone" if attach else "-"
            prod_lines.append("\t".join([
                PRODUCT_ROW, str(tick), str(tick), str(entity), name,
                "0.0000,0.0000,0.0000", "0.0000,0.0000,0.0000",
                "0" if parent < 0 else "2049", "-" if parent < 0 else str(parent),
                str(prod_attach), "1",
                "%.4f,%.4f,%.4f" % prod_world,
                reason if attach else "-",
            ]))
        # Two rows the reference never names. The unparented one must be
        # exempt (the reference only emits parented rows); the parented one must
        # still fail. Together they prove the exemption is not a blanket
        # product_only mute.
        if product_extra_unparented:
            prod_lines.append("\t".join([
                PRODUCT_ROW, str(tick), str(tick), "99", "CDynamicProp",
                "0.0000,0.0000,0.0000", "0.0000,0.0000,0.0000",
                "0", "-", "-", "1", "0.0000,0.0000,0.0000", "-",
            ]))
        if product_extra_parented:
            prod_lines.append("\t".join([
                PRODUCT_ROW, str(tick), str(tick), "98", "CDynamicProp",
                "0.0000,0.0000,0.0000", "0.0000,0.0000,0.0000",
                "2049", "1", "-", "1", "0.0000,0.0000,0.0000", "-",
            ]))
        prod_lines.append("parent_rows\ttick\t%d\tresolved\t%d\tavailable\t1\trows\t%d\tok\t%d\t"
                          "refused\t0\tparented\t2\tattachment\t1" % (tick, tick, len(rows), len(rows)))
    ref_path = os.path.join(base, "ref.txt")
    prod_path = os.path.join(base, "product.txt")
    with open(ref_path, "w", encoding="utf-8") as handle:
        handle.write("\n".join(ref_lines) + "\n")
    with open(prod_path, "w", encoding="utf-8") as handle:
        handle.write("\n".join(prod_lines) + "\n")
    return ref_path, prod_path


def run_self_test():
    cases = [
        ("identical", dict(), 0),
        ("shift-0.9", dict(product_shift=0.9), 0),
        ("shift-1.5", dict(product_shift=1.5), 1),
        ("dropped-parented-row", dict(drop_parented=True), 1),
        ("attachment-lost", dict(product_attach=0), 1),
        # DB-1 contract: an unparented product-only row is exempt; a parented
        # one is not. Without the second case the exemption could mute the
        # product_only check entirely and this test would not notice.
        ("extra-unparented-product-row", dict(product_extra_unparented=True), 0),
        ("extra-parented-product-row", dict(product_extra_parented=True), 1),
    ]
    failures = 0
    for label, kwargs, want in cases:
        with tempfile.TemporaryDirectory() as base:
            ref_path, prod_path = write_fixture(base, **kwargs)
            ref_rows, ref_ticks = parse_reference(ref_path)
            prod_rows, prod_ticks, bad = parse_product(prod_path)
            report, code = compare(ref_rows, ref_ticks, prod_rows, prod_ticks, bad)
            ok = (code == want)
            print("db1-parent-parity-self-test case=%s want=%d got=%d %s"
                  % (label, want, code, "PASS" if ok else "FAIL"))
            if not ok:
                failures += 1
    if failures:
        print("DB1-PARENT-PARITY-SELFTEST=FAIL %d failures" % failures)
        return 1
    print("DB1-PARENT-PARITY-SELFTEST=PASS %d/%d cases" % (len(cases), len(cases)))
    return 0


def main(argv):
    parser = argparse.ArgumentParser(add_help=True)
    parser.add_argument("--reference", help="db1-harness dump (world rows, 3 ticks)")
    parser.add_argument("--product", help="demo_open_probe --scan --parent-rows output")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test:
        return run_self_test()
    if not args.reference or not args.product:
        print("db1-parent-parity: need --reference and --product (or --self-test)")
        return 2
    for path in (args.reference, args.product):
        if not os.path.isfile(path):
            print("db1-parent-parity: BLOCKED, missing input %s" % (path,))
            print("DB1-PARENT-PARITY=BLOCKED ticks= max_delta=0.000000 paired=0")
            return 2
    try:
        ref_rows, ref_ticks = parse_reference(args.reference)
        prod_rows, prod_ticks, bad = parse_product(args.product)
    except ValueError as error:
        print("db1-parent-parity: INVALID: %s" % (error,))
        print("DB1-PARENT-PARITY=INVALID ticks= max_delta=0.000000 paired=0")
        return 3
    report, code = compare(ref_rows, ref_ticks, prod_rows, prod_ticks, bad)
    print_report(report, code)
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
