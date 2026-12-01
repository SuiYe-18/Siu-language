#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Dump a .siuc container's payload JSON in human-readable form.
Usage: python tools/siuc_dump.py <file.siuc> [--proto name] [--consts] [--upvals]
"""
import sys, json, struct, zlib

NAMES = ["HALT","CONST","LOAD_LOCAL","STORE_LOCAL","LOAD_UPVAL","STORE_UPVAL",
         "LOAD_BUILTIN","POP","DUP","MAKE_LIST","MAKE_MAP","MAKE_CLOSURE",
         "GET_FIELD","SET_FIELD","GET_INDEX","SET_INDEX",
         "ADD","SUB","MUL","DIV","MOD","NEG","NOT",
         "EQ","NE","LT","LE","GT","GE","CONCAT",
         "JUMP","JUMP_IF_FALSE","JUMP_IF_TRUE","CALL",
         "RETURN","RETURN_NIL","ITER_NEW","ITER_NEXT","IMPORT",
         "CHECK_BOOL","NOP","NEWCELL"]

def load(path):
    raw = open(path,'rb').read()
    assert raw[:4]==b'SIUC', "bad magic"
    ver, flags = struct.unpack_from('<HH', raw, 4)
    hl, = struct.unpack_from('<I', raw, 8)
    header = raw[12:12+hl].decode('utf-8')
    pl, = struct.unpack_from('<I', raw, 12+hl)
    payload = raw[12+hl+4:12+hl+4+pl].decode('utf-8')
    crc_stored, = struct.unpack_from('<I', raw, 12+hl+4+pl)
    crc_calc = zlib.crc32(raw[:12+hl+4+pl]) & 0xffffffff
    return json.loads(header), json.loads(payload), crc_stored, crc_calc

def const_repr(c):
    t = c.get('t')
    if t=='nil': return 'nil'
    if t=='bool': return 'true' if c.get('v') else 'false'
    if t=='int': return str(c.get('v'))
    if t=='float': return str(c.get('v'))
    if t=='str': return '"%s"'%c.get('v')
    return str(c)

def main():
    path = sys.argv[1]
    opts = set(sys.argv[2:])
    h, p, crc_s, crc_c = load(path)
    print("== HEADER ==")
    print(json.dumps(h, ensure_ascii=False))
    print("CRC stored=%08x calc=%08x %s" % (crc_s, crc_c, "OK" if crc_s==crc_c else "MISMATCH"))
    print("nspans=%d nprotos=%d nmodules=%d" % (len(p['spans']), len(p['protos']), len(p['modules'])))
    for i, pr in enumerate(p['protos']):
        print("\n== PROTO[%d] name=%r arity=%d nlocals=%d max_stack=%d nupvals=%d nconsts=%d ncode=%d" % (
            i, pr['name'], pr['arity'], pr['nlocals'], pr['max_stack'],
            len(pr.get('upvals',[])), len(pr.get('consts',[])), len(pr['code'])))
        if pr.get('upvals'):
            print("  upvals:", [(u['from_local'], u['index']) for u in pr['upvals']])
        if pr.get('boxed'):
            bx = pr['boxed']
            print("  boxed:", bx, "boxed_slots=", [k for k,v in enumerate(bx) if v])
        if pr.get('exports'):
            print("  exports:", [(e['name'], e['slot']) for e in pr['exports']])
        if '--consts' in opts or pr['name'] in opts:
            for k,c in enumerate(pr.get('consts',[])):
                print("    k%-3d %s" % (k, const_repr(c)))
        code = pr['code']
        for k, ins in enumerate(code):
            op = ins['op']
            nm = NAMES[op] if 0 <= op < len(NAMES) else '?'
            arg = ins['arg']
            ann = ""
            if nm in ('CONST','GET_FIELD','SET_FIELD','IMPORT') and arg is not None:
                cs = pr.get('consts',[])
                if 0 <= arg < len(cs): ann = " ; k=%s" % const_repr(cs[arg])
            if nm in ('JUMP','JUMP_IF_FALSE','JUMP_IF_TRUE','ITER_NEXT') and arg is not None:
                tgt = k+1+arg
                ann = " ; ->%d" % tgt
            if nm == 'CALL': ann = " ; nargs=%s" % arg
            if nm == 'MAKE_MAP': ann = " ; npairs=%s" % arg
            if nm == 'MAKE_LIST': ann = " ; nelem=%s" % arg
            if nm == 'MAKE_CLOSURE' and arg is not None:
                ann = " ; proto=%s" % p['protos'][arg]['name']
            print("  %4d: %-14s arg=%-5s span=%-4d%s" % (k, nm, arg, ins['span'], ann))
    print("\n== MODULES ==")
    for m in p['modules']:
        print("  name=%r path=%r proto=%d entry=%s" % (m['name'], m['path'], m['proto'], m['is_entry']))

if __name__=='__main__':
    main()
