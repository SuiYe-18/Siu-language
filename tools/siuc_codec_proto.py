#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""siuc_codec_proto.py -- LOSSLESS prototype codec for .siuc containers.

This is a PROTOTYPE in tools/ only. It does NOT change the on-disk default
format, and the C reader (build/siu.exe) still only understands v1. The whole
point is to prove, on the real corpus, that a compact *binary* payload can
carry every byte of information the JSON payload currently carries -- i.e.
unpack(pack(x)) == x byte-for-byte.

Layout of the packed prototype file (magic "SIUP"):
    0    4  magic "SIUP"
    4    2  u16 version = 1
    6    2  u16 flags   = 0
    8    4  u32 header_len
    12   header_len        exact copy of the original v1 header JSON bytes
    12+hl  4 u32 blob_len
    16+hl  blob_len        compact binary payload (see below)
    16+hl+blob 4 u32 CRC32 over all preceding bytes

Compact binary payload (all ints little-endian where fixed-width; varint =
unsigned LEB128):
    string table:  u32 n ; for each: u32 bytelen + utf8 bytes
    spans:         u32 n ; per span:
                     varint file_str_idx, varint l, varint c, varint el, varint ec
    protos:        u32 n ; per proto:
                     varint name_idx, varint arity, varint nlocals, varint max_stack
                     params:  varint n ; n * varint name_idx
                     boxed:   varint n ; n * u8(0/1)
                     upvals:  varint n ; per: u8 from_local, varint index
                     exports: varint n ; per: varint name_idx, varint slot
                     consts:  varint n ; per: u8 type_tag, varint value_idx
                              (type_tag 0=nil[value_idx ignored],1=bool,2=int,
                               3=float,4=str)
                     code:    varint n ; per: u8 op, varint argcode, varint span
                              (argcode 0 = null arg; k>=1 means arg == k-1)
    modules:       u32 n ; per: varint path_idx, varint name_idx,
                     varint proto_idx, u8 is_entry

Round-trip contract: unpack(pack(original)) MUST equal original byte-for-byte.
The unpack re-emits the v1 payload JSON with json.dumps(separators=(',',':'),
ensure_ascii=False) in the exact key order the C writer uses; this has been
verified to reproduce the on-disk payload for the whole corpus.
"""
import sys, os, struct, zlib, json

SIUC_MAGIC = b'SIUC'
SIUP_MAGIC = b'SIUP'

# SIUP flags bit0: set when the v1 payload was written with raw UTF-8
# (ensure_ascii=False). The bootstrap/stage1 writer emits \uXXXX escapes
# (flag=0); later self-hosted stages emit raw UTF-8 (flag=1). Detecting this
# from the input and re-emitting in the same mode is required for byte-exact
# round-trip.
FLAG_RAW_UTF8 = 0x0001

TYPE_TAGS = {'nil': 0, 'bool': 1, 'int': 2, 'float': 3, 'str': 4}
TAG_TYPES = {0: 'nil', 1: 'bool', 2: 'int', 3: 'float', 4: 'str'}


# ---------- varint ----------
def write_varint(n):
    out = bytearray()
    n &= 0xFFFFFFFFFFFFFFFF
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def zz_encode(n):
    """Zig-zag encode a signed integer -> unsigned."""
    return (n << 1) ^ (n >> 63) if -(1 << 63) <= n < (1 << 63) else _zz_big(n)


def _zz_big(n):
    return 2 * n if n >= 0 else 2 * (-n) - 1


def zz_decode(u):
    return (u >> 1) if (u & 1) == 0 else -((u + 1) >> 1)


class VarReader:
    def __init__(self, data, pos=0):
        self.d = data
        self.i = pos

    def varint(self):
        shift = 0
        result = 0
        while True:
            if self.i >= len(self.d):
                raise ValueError('varint overrun')
            b = self.d[self.i]
            self.i += 1
            result |= (b & 0x7F) << shift
            if not (b & 0x80):
                return result
            shift += 7

    def u8(self):
        v = self.d[self.i]
        self.i += 1
        return v

    def bytes(self, n):
        v = self.d[self.i:self.i+n]
        if len(v) != n:
            raise ValueError('bytes overrun')
        self.i += n
        return v


# ---------- v1 container read/write ----------
def read_v1(path):
    raw = open(path, 'rb').read()
    if raw[:4] != SIUC_MAGIC:
        raise ValueError('not a v1 .siuc: %r' % raw[:4])
    ver, flags = struct.unpack_from('<HH', raw, 4)
    hl, = struct.unpack_from('<I', raw, 8)
    header = raw[12:12+hl]
    plen_off = 12 + hl
    pl, = struct.unpack_from('<I', raw, plen_off)
    payload = raw[plen_off+4:plen_off+4+pl]
    crc_off = plen_off + 4 + pl
    crc_stored, = struct.unpack_from('<I', raw, crc_off)
    crc_calc = zlib.crc32(raw[:crc_off]) & 0xFFFFFFFF
    if crc_stored != crc_calc:
        raise ValueError('CRC mismatch on input v1 (refusing to pack corrupt file)')
    return raw, header, payload, ver, flags


def build_v1(header, payload, ver=1, flags=0):
    out = bytearray()
    out += SIUC_MAGIC
    out += struct.pack('<HH', ver, flags)
    out += struct.pack('<I', len(header))
    out += header
    out += struct.pack('<I', len(payload))
    out += payload
    body = bytes(out)
    out += struct.pack('<I', zlib.crc32(body) & 0xFFFFFFFF)
    return bytes(out)


# ---------- string table ----------
class StringTable:
    def __init__(self):
        self.idx = {}
        self.items = []

    def put(self, s):
        if s in self.idx:
            return self.idx[s]
        i = len(self.items)
        self.idx[s] = i
        self.items.append(s)
        return i

    def encode(self):
        out = bytearray()
        out += struct.pack('<I', len(self.items))
        for s in self.items:
            b = s.encode('utf-8')
            out += struct.pack('<I', len(b))
            out += b
        return bytes(out)

    def decode(self, r):
        n = struct.unpack_from('<I', r.d, r.i)[0]; r.i += 4
        self.items = []
        self.idx = {}
        for _ in range(n):
            ln = struct.unpack_from('<I', r.d, r.i)[0]; r.i += 4
            s = r.bytes(ln).decode('utf-8')
            self.idx[s] = len(self.items)
            self.items.append(s)


# ---------- pack ----------
def pack(path_in, path_out):
    raw, header, payload, ver, flags = read_v1(path_in)
    obj = json.loads(payload.decode('utf-8'))

    st = StringTable()
    blob = bytearray()

    # --- spans ---
    spans = obj['spans']
    blob += write_varint(len(spans))
    for sp in spans:
        fi = st.put(sp['f'])
        blob += write_varint(fi)
        blob += write_varint(sp['l'])
        blob += write_varint(sp['c'])
        blob += write_varint(sp['el'])
        blob += write_varint(sp['ec'])

    # --- protos ---
    protos = obj['protos']
    blob += write_varint(len(protos))
    for pr in protos:
        blob += write_varint(st.put(pr['name']))
        blob += write_varint(pr['arity'])
        blob += write_varint(pr['nlocals'])
        blob += write_varint(pr['max_stack'])
        # params
        params = pr.get('params', [])
        blob += write_varint(len(params))
        for p in params:
            blob += write_varint(st.put(p))
        # boxed
        boxed = pr.get('boxed', [])
        blob += write_varint(len(boxed))
        for b in boxed:
            blob.append(1 if b else 0)
        # upvals
        upvals = pr.get('upvals', [])
        blob += write_varint(len(upvals))
        for u in upvals:
            blob.append(1 if u['from_local'] else 0)
            blob += write_varint(u['index'])
        # exports
        exports = pr.get('exports', [])
        blob += write_varint(len(exports))
        for e in exports:
            blob += write_varint(st.put(e['name']))
            blob += write_varint(e['slot'])
        # consts
        consts = pr.get('consts', [])
        blob += write_varint(len(consts))
        for c in consts:
            t = c['t']
            tag = TYPE_TAGS[t]
            blob.append(tag)
            if t == 'nil':
                blob += write_varint(0)  # ignored
            elif t == 'bool':
                blob += write_varint(1 if c['v'] else 0)
            elif t == 'int':
                # v is already the decimal string in the JSON; intern verbatim
                blob += write_varint(st.put(c['v']))
            elif t == 'float':
                # store IEEE754 bits of the parsed float
                bits, = struct.unpack('<Q', struct.pack('<d', float(c['v'])))
                blob += write_varint(bits)
            elif t == 'str':
                blob += write_varint(st.put(c['v']))
            else:
                raise ValueError('bad const type %r' % t)
        # code
        code = pr['code']
        blob += write_varint(len(code))
        for ins in code:
            blob.append(ins['op'])
            arg = ins['arg']
            # 0 = null arg; k>=1 -> zigzag-decoded signed offset
            blob += write_varint(0 if arg is None else zz_encode(arg) + 1)
            blob += write_varint(ins['span'])

    # --- modules ---
    modules = obj['modules']
    blob += write_varint(len(modules))
    for m in modules:
        blob += write_varint(st.put(m['path']))
        blob += write_varint(st.put(m['name']))
        blob += write_varint(m['proto'])
        blob.append(1 if m['is_entry'] else 0)

    # assemble: string table THEN blocks
    body = st.encode() + bytes(blob)

    # detect writer escape mode: raw UTF-8 payload => set FLAG_RAW_UTF8
    raw_utf8 = any(b >= 0x80 for b in payload)
    out_flags = flags | (FLAG_RAW_UTF8 if raw_utf8 else 0)

    out = bytearray()
    out += SIUP_MAGIC
    out += struct.pack('<HH', ver, out_flags)
    out += struct.pack('<I', len(header))
    out += header
    out += struct.pack('<I', len(body))
    out += body
    final = bytes(out)
    out += struct.pack('<I', zlib.crc32(final) & 0xFFFFFFFF)
    open(path_out, 'wb').write(bytes(out))
    return len(raw), len(out)


# ---------- unpack ----------
def unpack(path_in, path_out):
    raw = open(path_in, 'rb').read()
    if raw[:4] != SIUP_MAGIC:
        raise ValueError('not a packed .siup: %r' % raw[:4])
    ver, flags = struct.unpack_from('<HH', raw, 4)
    hl, = struct.unpack_from('<I', raw, 8)
    header = raw[12:12+hl]
    blen_off = 12 + hl
    blen, = struct.unpack_from('<I', raw, blen_off)
    body = raw[blen_off+4:blen_off+4+blen]
    crc_off = blen_off + 4 + blen
    crc_stored, = struct.unpack_from('<I', raw, crc_off)
    crc_calc = zlib.crc32(raw[:crc_off]) & 0xFFFFFFFF
    if crc_stored != crc_calc:
        raise ValueError('packed file CRC mismatch')

    r = VarReader(body, 0)
    st = StringTable()
    st.decode(r)

    # spans
    nspans = r.varint()
    spans = []
    for _ in range(nspans):
        fi = r.varint(); l = r.varint(); c = r.varint(); el = r.varint(); ec = r.varint()
        spans.append({'f': st.items[fi], 'l': l, 'c': c, 'el': el, 'ec': ec})

    # protos
    nprotos = r.varint()
    protos = []
    for _ in range(nprotos):
        pr = {}
        pr['name'] = st.items[r.varint()]
        pr['arity'] = r.varint()
        pr['nlocals'] = r.varint()
        pr['max_stack'] = r.varint()
        np = r.varint(); pr['params'] = [st.items[r.varint()] for _ in range(np)]
        nb = r.varint(); pr['boxed'] = [r.u8() for _ in range(nb)]
        nu = r.varint()
        ups = []
        for _ in range(nu):
            fl = bool(r.u8()); ix = r.varint(); ups.append({'from_local': fl, 'index': ix})
        pr['upvals'] = ups
        ne = r.varint()
        exps = []
        for _ in range(ne):
            nm = st.items[r.varint()]; sl = r.varint(); exps.append({'name': nm, 'slot': sl})
        pr['exports'] = exps
        nc = r.varint()
        consts = []
        for _ in range(nc):
            tag = r.u8(); vi = r.varint()
            t = TAG_TYPES[tag]
            if t == 'nil':
                consts.append({'t': 'nil'})
            elif t == 'bool':
                consts.append({'t': 'bool', 'v': bool(vi)})
            elif t == 'int':
                consts.append({'t': 'int', 'v': st.items[vi]})
            elif t == 'float':
                fval, = struct.unpack('<d', struct.pack('<Q', vi))
                consts.append({'t': 'float', 'v': fval})
            elif t == 'str':
                consts.append({'t': 'str', 'v': st.items[vi]})
        pr['consts'] = consts
        ncode = r.varint()
        code = []
        for _ in range(ncode):
            op = r.u8(); ac = r.varint(); sp = r.varint()
            arg = None if ac == 0 else zz_decode(ac - 1)
            code.append({'op': op, 'arg': arg, 'span': sp})
        pr['code'] = code
        protos.append(pr)

    # modules
    nm = r.varint()
    modules = []
    for _ in range(nm):
        p = st.items[r.varint()]; n = st.items[r.varint()]
        pi = r.varint(); ie = bool(r.u8())
        modules.append({'path': p, 'name': n, 'proto': pi, 'is_entry': ie})

    obj = {'spans': spans, 'protos': protos, 'modules': modules}
    # Re-emit in the SAME escape mode the original writer used (per-file flag).
    ascii_out = not (flags & FLAG_RAW_UTF8)
    payload = json.dumps(obj, ensure_ascii=ascii_out, separators=(',', ':')).encode('utf-8')
    out_bytes = build_v1(header, payload, ver, flags & 0xFF00)  # v1 flags stay 0
    open(path_out, 'wb').write(out_bytes)
    return len(raw), len(out_bytes)


def main():
    if len(sys.argv) < 3:
        print('usage: siuc_codec_proto.py pack <in.siuc> <out.siup>')
        print('       siuc_codec_proto.py unpack <in.siup> <out.siuc>')
        print('       siuc_codec_proto.py roundtrip <in.siuc> [--quiet]')
        sys.exit(2)
    cmd = sys.argv[1]
    if cmd == 'pack':
        a, b = pack(sys.argv[2], sys.argv[3])
        print('packed %d -> %d bytes (ratio %.2f%%)' % (a, b, 100.0*b/a))
    elif cmd == 'unpack':
        a, b = unpack(sys.argv[2], sys.argv[3])
        print('unpacked %d -> %d bytes' % (a, b))
    elif cmd == 'roundtrip':
        import tempfile
        inp = sys.argv[2]
        quiet = '--quiet' in sys.argv
        d = tempfile.mkdtemp(prefix='siuc_rt_')
        p1 = os.path.join(d, 'x.siup')
        p2 = os.path.join(d, 'y.siuc')
        orig_size, pack_size = pack(inp, p1)
        _, unpack_size = unpack(p1, p2)
        orig = open(inp, 'rb').read()
        back = open(p2, 'rb').read()
        ok = (orig == back)
        if not quiet:
            print('%-50s orig=%9d packed=%9d (%.2f%%) roundtrip=%s' % (
                os.path.basename(inp), orig_size, pack_size, 100.0*pack_size/orig_size,
                'BYTE-IDENTICAL' if ok else 'DIFF!'))
        if not ok:
            # locate first diff for diagnostics
            n = min(len(orig), len(back))
            i = 0
            while i < n and orig[i] == back[i]:
                i += 1
            print('  first diff at byte %d; orig len=%d back len=%d' % (i, len(orig), len(back)))
            print('  orig context: %r' % orig[max(0,i-30):i+30])
            print('  back context: %r' % back[max(0,i-30):i+30])
            sys.exit(1)
    else:
        print('unknown cmd', cmd)
        sys.exit(2)


if __name__ == '__main__':
    main()
