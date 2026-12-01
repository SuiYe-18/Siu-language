#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""siuc_size_report.py -- really parse a .siuc container and report on-disk
byte attribution of every segment (header / spans / proto consts / proto code /
proto metadata / modules / container overhead).

No estimation: every number is measured by (a) slicing the raw container bytes
at the documented offsets, and (b) scanning the payload JSON with a
string-aware bracket matcher to locate each top-level / nested array region.

Usage:
    python tools/siuc_size_report.py <file.siuc> [--json out.json]
"""
import sys, os, struct, zlib, json, io

# ---- container layout (docs/05 §8), little-endian, no padding ----
# 0   4  magic "SIUC"
# 4   2  version u16
# 6   2  flags u16
# 8   4  header_len u32
# 12  header_len      header JSON
# 12+hl 4 payload_len u32
# 16+hl payload_len   payload JSON
# 16+hl+pl 4 CRC32 u32 over all preceding bytes
FIXED_HEAD = 12          # magic+ver+flags+header_len field
LEN_FIELD = 4            # payload_len field
CRC_LEN = 4
MIN_FILE = FIXED_HEAD + LEN_FIELD + CRC_LEN  # 20


def load_container(path):
    raw = open(path, 'rb').read()
    info = {}
    info['file'] = path
    info['total'] = len(raw)
    if len(raw) < MIN_FILE:
        info['error'] = 'file shorter than minimum container (%d < %d)' % (len(raw), MIN_FILE)
        return info, None
    info['magic'] = raw[0:4].decode('latin1')
    info['magic_ok'] = (raw[0:4] == b'SIUC')
    ver, flags = struct.unpack_from('<HH', raw, 4)
    info['version'] = ver
    info['flags'] = flags
    hl, = struct.unpack_from('<I', raw, 8)
    info['header_len'] = hl
    hdr = raw[FIXED_HEAD:FIXED_HEAD + hl]
    info['header_bytes'] = len(hdr)
    try:
        info['header_json'] = json.loads(hdr.decode('utf-8'))
    except Exception as e:
        info['header_json'] = None
        info['header_parse_error'] = str(e)
    plen_off = FIXED_HEAD + hl
    pl, = struct.unpack_from('<I', raw, plen_off)
    info['payload_len_field'] = pl
    payload_start = plen_off + LEN_FIELD
    payload = raw[payload_start:payload_start + pl]
    info['payload_bytes'] = len(payload)
    crc_off = payload_start + pl
    if crc_off + CRC_LEN <= len(raw):
        crc_stored, = struct.unpack_from('<I', raw, crc_off)
        crc_calc = zlib.crc32(raw[:crc_off]) & 0xffffffff
        info['crc_stored'] = crc_stored
        info['crc_calc'] = crc_calc
        info['crc_ok'] = (crc_stored == crc_calc)
        info['trailing_bytes'] = len(raw) - (crc_off + CRC_LEN)
    else:
        info['crc_ok'] = None
        info['payload_truncated'] = True
    info['fixed_overhead'] = len(raw) - len(hdr) - len(payload)
    return info, payload


# ---- string-aware bracket matcher ----
def scan_region(s, start):
    """s[start] is the opener ('[' or '{'). Return index one past its matching
    close bracket, honouring JSON strings/escapes. Uses balanced bracket
    counting (well-formed JSON guarantees every { has a matching } and every [
    a matching ])."""
    depth = 1
    i = start + 1
    in_str = False
    esc = False
    while i < len(s):
        ch = s[i]
        if in_str:
            if esc:
                esc = False
            elif ch == '\\':
                esc = True
            elif ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            i += 1
            continue
        if ch in '[{':
            depth += 1
        elif ch in ']}':
            depth -= 1
            if depth == 0:
                return i + 1
        i += 1
    return -1


def find_key_region(s, key):
    """Locate "key":[ or "key":{ at top level of the payload object.
    Return (region_start, region_end) byte offsets measured from start of s,
    where region includes the brackets themselves. Only scans a shallow prefix
    strategy: we know payload is {"spans":[...],"protos":[...],"modules":[...]}
    so find the literal key then the following opener."""
    needle = '"%s":' % key
    idx = s.find(needle)
    if idx < 0:
        return None
    j = idx + len(needle)
    while j < len(s) and s[j] in ' \t\r\n':
        j += 1
    if j >= len(s) or s[j] not in '[{':
        return None
    end = scan_region(s, j)
    if end < 0:
        return None
    return (j, end)


def analyze_payload(payload_bytes):
    s = payload_bytes.decode('utf-8')
    rep = {}
    # top-level regions
    spans_r = find_key_region(s, 'spans')
    protos_r = find_key_region(s, 'protos')
    modules_r = find_key_region(s, 'modules')
    rep['spans_region'] = spans_r
    rep['protos_region'] = protos_r
    rep['modules_region'] = modules_r
    rep['spans_bytes'] = (spans_r[1] - spans_r[0]) if spans_r else 0
    rep['protos_bytes'] = (protos_r[1] - protos_r[0]) if protos_r else 0
    rep['modules_bytes'] = (modules_r[1] - modules_r[0]) if modules_r else 0
    # outer overhead: whole payload minus the three regions
    accounted = rep['spans_bytes'] + rep['protos_bytes'] + rep['modules_bytes']
    rep['payload_overhead_bytes'] = len(s.encode('utf-8')) - accounted

    # ---- spans detail ----
    if spans_r:
        seg = s[spans_r[0]:spans_r[1]]  # includes [ ... ]
        # count spans: count objects by counting '{' at depth 1
        n = 0
        in_str = False; esc = False
        depth = 0
        for ch in seg:
            if in_str:
                if esc: esc = False
                elif ch == '\\': esc = True
                elif ch == '"': in_str = False
                continue
            if ch == '"': in_str = True; continue
            if ch == '[': depth += 1
            elif ch == ']': depth -= 1
            elif ch == '{' and depth == 1: n += 1
        rep['span_count'] = n
        # measure repeated file path literals: count occurrences of '"f":"'
        path_key = '"f":"'
        occ = seg.count(path_key)
        rep['span_path_field_occurrences'] = occ
        # total bytes of the "f":"..." literal including key+quotes (approx via
        # re-serialization below is more accurate; here count raw occurrences)
        # Extract distinct paths by walking
        distinct = set()
        i = 0
        while True:
            j = seg.find(path_key, i)
            if j < 0: break
            start = j + len(path_key)
            # read until closing unescaped quote
            k = start; esc = False
            while k < len(seg):
                c = seg[k]
                if esc: esc = False
                elif c == '\\': esc = True
                elif c == '"': break
                k += 1
            distinct.add(seg[start:k])
            i = k + 1
        rep['span_distinct_files'] = len(distinct)
        # bytes occupied by the path value strings alone (unescaped content)
        path_value_bytes = 0
        path_literal_bytes = 0  # including quotes+key as stored
        i = 0
        while True:
            j = seg.find(path_key, i)
            if j < 0: break
            start = j + len(path_key)
            k = start; esc = False
            while k < len(seg):
                c = seg[k]
                if esc: esc = False
                elif c == '\\': esc = True
                elif c == '"': break
                k += 1
            # stored literal from j to k+1 includes "f":"..."
            path_literal_bytes += (k + 1) - j
            # unescaped value byte length (utf-8)
            raw_val = seg[start:k]
            path_value_bytes += len(json.loads('"%s"' % raw_val).encode('utf-8')) if False else len(_unescape(raw_val).encode('utf-8'))
            i = k + 1
        rep['span_path_value_bytes'] = path_value_bytes
        rep['span_path_literal_bytes'] = path_literal_bytes
    else:
        rep['span_count'] = 0

    # ---- protos detail: split consts vs code vs other ----
    if protos_r:
        seg = s[protos_r[0]:protos_r[1]]
        # count protos
        nproto = 0
        in_str = False; esc = False; depth = 0
        for ch in seg:
            if in_str:
                if esc: esc = False
                elif ch == '\\': esc = True
                elif ch == '"': in_str = False
                continue
            if ch == '"': in_str = True; continue
            if ch == '[': depth += 1
            elif ch == ']': depth -= 1
            elif ch == '{' and depth == 1: nproto += 1
        rep['proto_count'] = nproto
        # For each proto object (depth==1), find "consts":[ and "code":[
        consts_bytes = 0
        code_bytes = 0
        other_bytes = 0
        # iterate depth-1 objects
        idx = 0
        in_str = False; esc = False; depth = 0
        proto_starts = []
        for pos, ch in enumerate(seg):
            if in_str:
                if esc: esc = False
                elif ch == '\\': esc = True
                elif ch == '"': in_str = False
                continue
            if ch == '"': in_str = True; continue
            if ch == '[': depth += 1
            elif ch == ']': depth -= 1
            elif ch == '{' and depth == 1:
                proto_starts.append(pos)
        # For each proto slice, compute regions
        for pi, ps in enumerate(proto_starts):
            pe = proto_starts[pi+1] if pi+1 < len(proto_starts) else len(seg)
            # but pe should be the matching '}' at depth 1; next proto start is
            # right after, so slice [ps:pe] is fine (includes trailing comma)
            pseg = seg[ps:pe]
            cr = find_key_region(pseg, 'consts')
            dr = find_key_region(pseg, 'code')
            cb = (cr[1]-cr[0]) if cr else 0
            db = (dr[1]-dr[0]) if dr else 0
            consts_bytes += cb
            code_bytes += db
        rep['proto_consts_bytes'] = consts_bytes
        rep['proto_code_bytes'] = code_bytes
        rep['proto_other_bytes'] = rep['protos_bytes'] - consts_bytes - code_bytes

        # count instructions & consts via JSON
        try:
            payload = json.loads(s)
            nins = sum(len(pr.get('code', [])) for pr in payload['protos'])
            nconst = sum(len(pr.get('consts', [])) for pr in payload['protos'])
            rep['instruction_count'] = nins
            rep['const_count'] = nconst
        except Exception as e:
            rep['instruction_count'] = None
            rep['const_count'] = None
    else:
        rep['proto_count'] = 0
    return rep


def _unescape(raw):
    # minimal JSON string unescape for the path values we extracted
    out = []
    i = 0
    while i < len(raw):
        c = raw[i]
        if c == '\\' and i+1 < len(raw):
            nxt = raw[i+1]
            mapping = {'n':'\n','t':'\t','r':'\r','"':'"','\\':'\\','/':'/','b':'\b','f':'\f'}
            if nxt in mapping:
                out.append(mapping[nxt]); i += 2; continue
            out.append(nxt); i += 2; continue
        out.append(c); i += 1
    return ''.join(out)


def human(n):
    for unit in ['B','KiB','MiB','GiB']:
        if n < 1024 or unit == 'GiB':
            return '%.2f %s' % (n, unit)
        n /= 1024.0


def main():
    path = sys.argv[1]
    out_json = None
    if '--json' in sys.argv:
        out_json = sys.argv[sys.argv.index('--json')+1]
    info, payload = load_container(path)
    result = dict(info)
    if payload is not None and info.get('magic_ok'):
        rep = analyze_payload(payload)
        result.update(rep)
    # print report
    print('== .siuc size report ==')
    print('file: %s' % os.path.abspath(path))
    print('total size      : %d bytes (%s)' % (info['total'], human(info['total'])))
    print('magic           : %s  ok=%s' % (info.get('magic'), info.get('magic_ok')))
    print('version         : %s  flags=%s' % (info.get('version'), info.get('flags')))
    print('CRC32           : stored=%08x calc=%08x  %s' % (
        info.get('crc_stored',0), info.get('crc_calc',0),
        'OK' if info.get('crc_ok') else ('MISMATCH' if info.get('crc_ok') is False else 'n/a')))
    print()
    total = info['total']
    def pct(b): return (100.0*b/total) if total else 0.0
    print('%-28s %12s %8s' % ('segment', 'bytes', '%file'))
    print('%-28s %12d %8.2f' % ('container fixed overhead', info.get('fixed_overhead',0), pct(info.get('fixed_overhead',0))))
    print('%-28s %12d %8.2f' % ('header JSON', info.get('header_bytes',0), pct(info.get('header_bytes',0))))
    print('%-28s %12d %8.2f' % ('payload JSON (total)', info.get('payload_bytes',0), pct(info.get('payload_bytes',0))))
    print('%-28s %12d %8.2f' % ('  spans region', result.get('spans_bytes',0), pct(result.get('spans_bytes',0))))
    print('%-28s %12d %8.2f' % ('  protos region', result.get('protos_bytes',0), pct(result.get('protos_bytes',0))))
    print('%-28s %12d %8.2f' % ('    proto consts', result.get('proto_consts_bytes',0), pct(result.get('proto_consts_bytes',0))))
    print('%-28s %12d %8.2f' % ('    proto code (insns)', result.get('proto_code_bytes',0), pct(result.get('proto_code_bytes',0))))
    print('%-28s %12d %8.2f' % ('    proto other meta', result.get('proto_other_bytes',0), pct(result.get('proto_other_bytes',0))))
    print('%-28s %12d %8.2f' % ('  modules region', result.get('modules_bytes',0), pct(result.get('modules_bytes',0))))
    print('%-28s %12d %8.2f' % ('  payload outer overhead', result.get('payload_overhead_bytes',0), pct(result.get('payload_overhead_bytes',0))))
    print()
    print('span_count            : %s' % result.get('span_count'))
    print('span distinct files   : %s' % result.get('span_distinct_files'))
    print('span path literal bytes: %s (incl key+quotes, repeated per span)' % result.get('span_path_literal_bytes'))
    print('proto_count           : %s' % result.get('proto_count'))
    print('instruction_count     : %s' % result.get('instruction_count'))
    print('const_count           : %s' % result.get('const_count'))
    if out_json:
        json.dump(result, open(out_json,'w',encoding='utf-8'), ensure_ascii=False, indent=2)
        print('wrote %s' % out_json)

if __name__ == '__main__':
    main()
