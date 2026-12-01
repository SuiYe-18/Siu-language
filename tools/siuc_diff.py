#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""siuc_diff.py -- byte-level + semantic diff of two .siuc containers.

Compares a stage0 (reference compiler) .siuc against a stage1 (minisiu) .siuc
and classifies every difference into one of the fixed whitelist categories:

    header.created_at_utc   header timestamp (expected, wall-clock)
    header.other            any other header field that differs
    spans                   span-table entries AND per-instruction span_index refs
    constants               per-proto constant pool entries
    code                    per-instruction opcode / operand (executable behavior)
    crc                     trailing CRC32 (always follows from above)
    json_formatting         byte-level serialization noise that does NOT survive
                            JSON parsing (whitespace / key order / number repr)
    unexplained             anything the classifier cannot bucket (exit 2)

Exit code:
    0  every difference is bucketed (unexplained == 0)
    2  at least one unexplained difference (details printed)

Usage:
    python tools/siuc_diff.py <ref.siuc> <st1.siuc> [--json]
"""
import sys, os, json, struct, zlib

CATS = [
    "header.created_at_utc",
    "header.other",
    "spans",
    "constants",
    "code",
    "crc",
    "json_formatting",
    "unexplained",
]


# ---------------------------------------------------------------------------
# container parsing
# ---------------------------------------------------------------------------
def load_siuc(path):
    raw = open(path, "rb").read()
    if raw[:4] != b"SIUC":
        raise SystemExit("%s: bad magic" % path)
    ver, flags = struct.unpack_from("<HH", raw, 4)
    hl, = struct.unpack_from("<I", raw, 8)
    hdr_bytes = raw[12:12 + hl]
    pl_off = 12 + hl
    pl_len, = struct.unpack_from("<I", raw, pl_off)
    pay_bytes = raw[pl_off + 4:pl_off + 4 + pl_len]
    crc_off = pl_off + 4 + pl_len
    crc_stored, = struct.unpack_from("<I", raw, crc_off)
    crc_calc = zlib.crc32(raw[:crc_off]) & 0xFFFFFFFF
    return {
        "raw": raw,
        "ver": ver, "flags": flags,
        "header_len": hl,
        "header_text": hdr_bytes.decode("utf-8"),
        "header_json": json.loads(hdr_bytes.decode("utf-8")),
        "payload_len": pl_len,
        "payload_text": pay_bytes.decode("utf-8"),
        "payload_json": json.loads(pay_bytes.decode("utf-8")),
        "crc_off": crc_off,
        "crc_stored": crc_stored,
        "crc_calc": crc_calc,
        "total": len(raw),
    }


# ---------------------------------------------------------------------------
# classification of a single payload JSON path
# ---------------------------------------------------------------------------
def classify_payload_path(path):
    """path is a list like ['protos', 0, 'code', 3, 'arg'].
    Returns a category string."""
    if not path:
        return "unexplained"
    head = path[0]
    if head == "spans":
        return "spans"
    if head == "modules":
        # modules[*].name / .path / .proto / .is_entry -- not in fixed categories
        return "unexplained"
    if head == "protos":
        # protos[i].<field>
        if len(path) >= 3:
            field = path[2]
            if field == "code":
                # protos[i].code[j].{op,arg,span}
                if len(path) >= 5:
                    sub = path[4]
                    if sub in ("op", "arg"):
                        return "code"
                    if sub == "span":
                        return "spans"
                return "code"
            if field == "consts":
                return "constants"
            # name/arity/nlocals/max_stack/params/boxed/upvals/exports
            return "unexplained"
        return "unexplained"
    return "unexplained"


# ---------------------------------------------------------------------------
# recursive JSON diff: yields (path, ref_val, st1_val) for every leaf diff
# ---------------------------------------------------------------------------
def diff_json(ref, st1, path=()):
    if type(ref) != type(st1):
        yield (path, ref, st1); return
    if isinstance(ref, dict):
        keys_r = list(ref.keys())
        keys_s = list(st1.keys())
        if keys_r != keys_s:
            yield (path + ("<keys>",), keys_r, keys_s)
            return
        for k in keys_r:
            yield from diff_json(ref[k], st1[k], path + (k,))
    elif isinstance(ref, list):
        if len(ref) != len(st1):
            yield (path + ("<len>",), len(ref), len(st1))
            return
        for i, (a, b) in enumerate(zip(ref, st1)):
            yield from diff_json(a, b, path + (i,))
    else:
        if ref != st1:
            yield (path, ref, st1)


# ---------------------------------------------------------------------------
# byte-size helpers (serialized compact JSON length of a subtree)
# ---------------------------------------------------------------------------
def jlen(obj):
    return len(json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    as_json = "--json" in sys.argv
    if len(args) != 2:
        raise SystemExit("usage: siuc_diff.py <ref.siuc> <st1.siuc> [--json]")
    ref_path, st1_path = args
    R = load_siuc(ref_path)
    S = load_siuc(st1_path)

    # buckets: category -> list of (path_str, ref_val, st1_val, byte_delta)
    buckets = {c: [] for c in CATS}
    unexplained = []

    # ---- container header (binary fixed fields) ----
    if R["ver"] != S["ver"]:
        buckets["unexplained"].append((["version"], R["ver"], S["ver"], 0))
    if R["flags"] != S["flags"]:
        buckets["unexplained"].append((["flags"], R["flags"], S["flags"], 0))

    # ---- header JSON fields ----
    hr, hs = R["header_json"], S["header_json"]
    if list(hr.keys()) != list(hs.keys()):
        buckets["unexplained"].append(
            (["<header_keys>"], list(hr.keys()), list(hs.keys()), 0))
    for k in hr:
        if k not in hs:
            continue
        if hr[k] == hs[k]:
            continue
        if k == "created_at_utc":
            cat = "header.created_at_utc"
        else:
            cat = "header.other"
        rd = jlen(hr[k]); sd = jlen(hs[k])
        buckets[cat].append((["header", k], hr[k], hs[k], abs(rd - sd)))

    # ---- payload JSON recursive diff ----
    for path, rv, sv in diff_json(R["payload_json"], S["payload_json"]):
        cat = classify_payload_path(path)
        # byte delta: serialized length of the differing leaf value
        try:
            bd = abs(jlen(rv) - jlen(sv))
        except Exception:
            bd = 0
        buckets[cat].append((list(path), rv, sv, bd))
        if cat == "unexplained":
            unexplained.append((list(path), rv, sv))

    # ---- CRC ----
    if R["crc_stored"] != S["crc_stored"]:
        buckets["crc"].append(
            (["crc"], "%08x" % R["crc_stored"], "%08x" % S["crc_stored"], 4))

    # ---- json_formatting check ----
    # Both sides produce compact JSON; if the parsed objects are identical but
    # the raw payload bytes differ, that residual is formatting. We already
    # captured every semantic leaf diff above; formatting = (raw payload size
    # delta) - (sum of byte deltas from semantic diffs).
    # Simplest faithful check: re-canonicalize both payloads and see if the
    # re-canonicalized strings differ from the originals.
    fmt_bytes = 0
    for side in (R, S):
        recan = json.dumps(side["payload_json"], ensure_ascii=False,
                           separators=(",", ":"))
        if recan != side["payload_text"]:
            fmt_bytes += abs(len(recan) - side["payload_len"])
    if fmt_bytes:
        buckets["json_formatting"].append(
            (["<payload_formatting>"], "recanon_delta", "", fmt_bytes))

    # ---- emit report ----
    out = []
    out.append("== siuc_diff: %s  vs  %s ==" % (os.path.basename(ref_path),
                                            os.path.basename(st1_path)))
    out.append("ref : %d bytes  hdr_len=%d  payload_len=%d  crc=%08x(%s)" % (
        R["total"], R["header_len"], R["payload_len"], R["crc_stored"],
        "OK" if R["crc_stored"] == R["crc_calc"] else "BAD"))
    out.append("st1 : %d bytes  hdr_len=%d  payload_len=%d  crc=%08x(%s)" % (
        S["total"], S["header_len"], S["payload_len"], S["crc_stored"],
        "OK" if S["crc_stored"] == S["crc_calc"] else "BAD"))
    out.append("size delta: ref - st1 = %d bytes" % (R["total"] - S["total"]))
    out.append("")
    out.append("== segment offsets (ref / st1) ==")
    out.append("  magic+ver+flags+hdrlen : [0,12)  (identical layout)")
    out.append("  header JSON             : ref [12,%d)  st1 [12,%d)" % (
        12 + R["header_len"], 12 + S["header_len"]))
    out.append("  payload_len u32         : ref [%d,%d)  st1 [%d,%d)" % (
        12 + R["header_len"], 16 + R["header_len"],
        12 + S["header_len"], 16 + S["header_len"]))
    out.append("  payload JSON            : ref [%d,%d)  st1 [%d,%d)" % (
        16 + R["header_len"], 16 + R["header_len"] + R["payload_len"],
        16 + S["header_len"], 16 + S["header_len"] + S["payload_len"]))
    out.append("  CRC32 u32               : ref [%d,%d)  st1 [%d,%d)" % (
        R["crc_off"], R["crc_off"] + 4, S["crc_off"], S["crc_off"] + 4))
    out.append("")

    total_delta = 0
    for cat in CATS:
        items = buckets[cat]
        bd = sum(i[3] for i in items)
        total_delta += bd
        out.append("-- %-22s  leaves=%-4d  est_byte_delta=%d" % (cat, len(items), bd))
        for (path, rv, sv, _bd) in items:
            ps = ".".join(str(p) for p in path)
            rs = repr(rv); ss = repr(sv)
            if len(rs) > 80: rs = rs[:77] + "..."
            if len(ss) > 80: ss = ss[:77] + "..."
            out.append("     %-40s ref=%s  st1=%s" % (ps, rs, ss))
        out.append("")

    # ---- section byte sizes (serialized compact length of each payload top key) ----
    out.append("")
    out.append("== payload section byte sizes (compact JSON) ==")
    for key in ("spans", "protos", "modules"):
        rb = jlen(R["payload_json"].get(key))
        sb = jlen(S["payload_json"].get(key))
        out.append("  %-8s ref=%-6d st1=%-6d delta=%+d" % (key, rb, sb, rb - sb))
    out.append("  %-8s ref=%-6d st1=%-6d delta=%+d" % (
        "HEADER", R["header_len"], S["header_len"], R["header_len"] - S["header_len"]))
    out.append("")

    out.append("== summary ==")
    out.append("unexplained leaves: %d" % len(unexplained))
    if unexplained:
        out.append("UNEXPLAINED DETAIL:")
        for (path, rv, sv) in unexplained:
            out.append("   %s: ref=%r st1=%r" % (
                ".".join(str(p) for p in path), rv, sv))

    text = "\n".join(out) + "\n"
    if as_json:
        # machine-readable summary line
        print(json.dumps({
            "ref_size": R["total"], "st1_size": S["total"],
            "ref_hdr_len": R["header_len"], "st1_hdr_len": S["header_len"],
            "ref_pl_len": R["payload_len"], "st1_pl_len": S["payload_len"],
            "sections": {k: {"ref": jlen(R["payload_json"].get(k)),
                             "st1": jlen(S["payload_json"].get(k))}
                         for k in ("spans", "protos", "modules")},
            "buckets": {c: {"leaves": len(buckets[c]),
                            "byte_delta": sum(i[3] for i in buckets[c])}
                        for c in CATS},
            "unexplained": [{"path": ".".join(str(p) for p in pth),
                             "ref": rv, "st1": sv}
                            for (pth, rv, sv) in unexplained],
        }, ensure_ascii=False, indent=2))
    else:
        sys.stdout.write(text)

    sys.exit(2 if unexplained else 0)


if __name__ == "__main__":
    main()
