#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""native_probe.py — 原生 EXE 量化取证探针（仅标准库）。

用法:
    python tools/native_probe.py <pe_path> [--raw-section-bytes]

输出（stdout，UTF-8）:
    - 文件大小
    - PE 类型 (PE32 / PE32+)、Machine、NumberOfSections
    - 入口点 RVA、SizeOfImage、SizeOfHeaders、Subsystem
    - 节表: 名字 / VA / VSize / RawPtr / RawSize / 权限 R/W/X
    - 导入表: DLL -> [函数名,...]
    - .siud（或其它非标准节）检测与载荷字节数
    - 可执行节中的指令字节统计（仅按节权限与文件大小计数，不做反汇编）
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
from typing import List, Tuple, Dict

# 常见 PE 节名（用于识别"自定义节"）
STANDARD_SECTIONS = {
    ".text", ".data", ".rdata", ".idata", ".edata", ".pdata",
    ".reloc", ".bss", ".tls", ".rsrc", ".CRT", ".debug",
    ".xdata", ".didat", ".gfids", ".00cfg", ".bss$01",
}

# Section Characteristics 位
SCN = {
    "CNT_CODE":               0x00000020,
    "CNT_INIT_DATA":          0x00000040,
    "CNT_UNINIT_DATA":        0x00000080,
    "MEM_DISCARDABLE":        0x02000000,
    "MEM_NOT_CACHED":         0x04000000,
    "MEM_NOT_PAGED":          0x08000000,
    "MEM_SHARED":             0x10000000,
    "MEM_EXECUTE":            0x20000000,
    "MEM_READ":               0x40000000,
    "MEM_WRITE":              0x80000000,
}

SUBSYSTEM_NAMES = {
    1: "NATIVE",
    2: "WINDOWS_GUI",
    3: "WINDOWS_CUI",
    5: "OS2_CUI",
    7: "POSIX_CUI",
    9: "WINDOWS_CE_GUI",
    10: "EFI_APPLICATION",
}

MACHINE_NAMES = {
    0x014C: "i386",
    0x8664: "AMD64",
    0x01C0: "ARM",
    0xAA64: "ARM64",
}


def rd16(b: bytes, o: int) -> int:
    return struct.unpack_from("<H", b, o)[0]


def rd32(b: bytes, o: int) -> int:
    return struct.unpack_from("<I", b, o)[0]


def rd64(b: bytes, o: int) -> int:
    return struct.unpack_from("<Q", b, o)[0]


def decode_cstring(b: bytes, o: int, max_len: int = 256) -> str:
    end = b.find(b"\x00", o, o + max_len)
    if end < 0:
        end = o + max_len
    try:
        return b[o:end].decode("utf-8", errors="replace")
    except Exception:
        return b[o:end].decode("latin-1", errors="replace")


def parse_pe(path: str) -> Dict:
    with open(path, "rb") as f:
        data = f.read()

    out: Dict = {"path": path, "file_size": len(data)}

    if data[0:2] != b"MZ":
        raise SystemExit(f"not MZ: {path}")
    e_lfanew = rd32(data, 0x3C)
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        raise SystemExit(f"missing PE signature: {path}")

    fh_off = e_lfanew + 4
    machine = rd16(data, fh_off + 0)
    num_sec = rd16(data, fh_off + 2)
    opt_size = rd16(data, fh_off + 16)
    chars = rd16(data, fh_off + 18)

    oh_off = fh_off + 20
    magic = rd16(data, oh_off + 0)
    is_pe32plus = (magic == 0x20B)
    out["pe_type"] = "PE32+" if is_pe32plus else "PE32"
    out["machine"] = f"{machine:#06x} ({MACHINE_NAMES.get(machine, '?')})"
    out["number_of_sections"] = num_sec
    out["characteristics"] = f"{chars:#06x}"

    entry_rva = rd32(data, oh_off + 0x10)
    size_of_image = rd32(data, oh_off + 0x38)
    size_of_hdrs = rd32(data, oh_off + 0x3C)
    subsystem = rd16(data, oh_off + 0x44)
    dll_chars = rd16(data, oh_off + 0x46)

    out["entry_rva"] = f"{entry_rva:#010x}"
    out["size_of_image"] = size_of_image
    out["size_of_headers"] = size_of_hdrs
    out["subsystem"] = f"{subsystem} ({SUBSYSTEM_NAMES.get(subsystem, '?')})"
    out["dll_characteristics"] = f"{dll_chars:#06x}"
    out["aslr_disabled"] = bool(not (dll_chars & 0x0040))
    out["aslr_high_entropy_disabled"] = bool(not (dll_chars & 0x0020))

    # 数据目录
    if is_pe32plus:
        dd_off = oh_off + 0x70
    else:
        dd_off = oh_off + 0x60
    # 0=export, 1=import, 2=resource, ...
    import_rva = rd32(data, dd_off + 1 * 8 + 0)
    import_size = rd32(data, dd_off + 1 * 8 + 4)
    out["import_dir_rva"] = f"{import_rva:#010x}"
    out["import_dir_size"] = import_size

    # 节表
    sect_tab = oh_off + opt_size
    sections: List[Dict] = []
    for i in range(num_sec):
        s = sect_tab + i * 40
        name_raw = data[s:s + 8]
        if name_raw.endswith(b"\x00"):
            name = name_raw.split(b"\x00", 1)[0].decode("latin-1", errors="replace")
        else:
            name = name_raw.decode("latin-1", errors="replace")
        vsize = rd32(data, s + 0x08)
        vaddr = rd32(data, s + 0x0C)
        rawsize = rd32(data, s + 0x10)
        rawptr = rd32(data, s + 0x14)
        schar = rd32(data, s + 0x24)
        perm = ("R" if schar & SCN["MEM_READ"] else "-") + \
               ("W" if schar & SCN["MEM_WRITE"] else "-") + \
               ("X" if schar & SCN["MEM_EXECUTE"] else "-")
        is_code = bool(schar & SCN["CNT_CODE"])
        sections.append({
            "name": name, "vsize": vsize, "vaddr": vaddr,
            "rawsize": rawsize, "rawptr": rawptr,
            "chars": schar, "perm": perm, "is_code": is_code,
        })
    out["sections"] = sections

    # RVA -> 文件偏移
    def rva_to_off(rva: int) -> int:
        for sec in sections:
            if sec["vaddr"] <= rva < sec["vaddr"] + max(sec["vsize"], sec["rawsize"]):
                return sec["rawptr"] + (rva - sec["vaddr"])
        return -1

    # 导入表
    imports: Dict[str, List[str]] = {}
    if import_rva:
        imp_off = rva_to_off(import_rva)
        if imp_off >= 0:
            i = 0
            while True:
                desc = imp_off + i * 20
                if desc + 20 > len(data):
                    break
                ilt_rva = rd32(data, desc + 0)
                name_rva = rd32(data, desc + 12)
                iat_rva = rd32(data, desc + 16)
                if ilt_rva == 0 and name_rva == 0 and iat_rva == 0:
                    break
                dll_name = decode_cstring(data, rva_to_off(name_rva)) if name_rva else "?"
                funcs: List[str] = []
                thunk_rva = ilt_rva if ilt_rva else iat_rva
                if thunk_rva:
                    thunk_off = rva_to_off(thunk_rva)
                    if thunk_off >= 0:
                    # thunk 数组，每项 8 (PE32+) 或 4 (PE32)
                        step = 8 if is_pe32plus else 4
                        j = 0
                        while True:
                            t = thunk_off + j * step
                            if t + step > len(data):
                                break
                            if is_pe32plus:
                                val = rd64(data, t)
                                if val == 0:
                                    break
                                if val & (1 << 63):
                                    funcs.append(f"#ord:{val & 0xFFFF}")
                                else:
                                    hint_rva = val & 0x7FFFFFFF
                                    hint_off = rva_to_off(hint_rva)
                                    if hint_off >= 0:
                                        funcs.append(decode_cstring(data, hint_off + 2))
                                    else:
                                        funcs.append(f"?hint:{hint_rva:#x}")
                            else:
                                val = rd32(data, t)
                                if val == 0:
                                    break
                                if val & 0x80000000:
                                    funcs.append(f"#ord:{val & 0xFFFF}")
                                else:
                                    hint_off = rva_to_off(val)
                                    if hint_off >= 0:
                                        funcs.append(decode_cstring(data, hint_off + 2))
                                    else:
                                        funcs.append(f"?hint:{val:#x}")
                            j += 1
                imports[dll_name] = funcs
                i += 1
    out["imports"] = imports

    # .siud / 自定义节检测
    custom_sections: List[Dict] = []
    code_bytes_total = 0
    code_sections: List[str] = []
    for sec in sections:
        if sec["name"] not in STANDARD_SECTIONS:
            custom_sections.append(sec)
        if sec["is_code"] or "X" in sec["perm"]:
            code_bytes_total += sec["rawsize"]
            code_sections.append(f"{sec['name']}({sec['rawsize']}B)")
    out["custom_sections"] = custom_sections
    out["code_raw_bytes_total"] = code_bytes_total
    out["code_sections"] = code_sections

    # .siud 载荷解析（若存在）
    siud_info = None
    for sec in sections:
        if sec["name"] == ".siud":
            off = sec["rawptr"]
            payload = data[off:off + sec["rawsize"]]
            info = {"section_raw_size": sec["rawsize"], "virtual_size": sec["vsize"]}
            if payload[0:4] == b"SIUD":
                ver = rd32(payload, 4)
                siuc_len = rd32(payload, 8)
                crc = rd32(payload, 12)
                srcpkg_len = rd32(payload, 16)
                info["magic"] = "SIUD"
                info["version"] = ver
                info["siuc_len"] = siuc_len
                info["crc32"] = f"{crc:#010x}"
                info["srcpkg_len"] = srcpkg_len
                info["header_len"] = 20
                info["payload_total"] = 20 + siuc_len + srcpkg_len
            siud_info = info
            break
    out["siud"] = siud_info

    return out


def report(info: Dict) -> str:
    L: List[str] = []
    p = L.append
    p(f"# native_probe — {info['path']}")
    p(f"file_size           : {info['file_size']} bytes ({info['file_size']:,})")
    p(f"pe_type             : {info['pe_type']}")
    p(f"machine             : {info['machine']}")
    p(f"number_of_sections  : {info['number_of_sections']}")
    p(f"characteristics     : {info['characteristics']}")
    p(f"entry_rva           : {info['entry_rva']}")
    p(f"size_of_image       : {info['size_of_image']} ({info['size_of_image']:,})")
    p(f"size_of_headers     : {info['size_of_headers']}")
    p(f"subsystem           : {info['subsystem']}")
    p(f"dll_characteristics : {info['dll_characteristics']}  "
      f"(ASLR_disabled={info['aslr_disabled']}, HIGH_ENTROPY_disabled={info['aslr_high_entropy_disabled']})")
    p(f"import_dir_rva      : {info['import_dir_rva']}  size={info['import_dir_size']}")
    p("")
    p("## Sections")
    p(f"{'idx':>3} {'name':<10} {'VAddr':>10} {'VSize':>10} {'RawPtr':>10} {'RawSize':>10}  perm chars")
    for i, s in enumerate(info["sections"]):
        p(f"{i:>3} {s['name']:<10} {s['vaddr']:#010x} {s['vsize']:>10} "
          f"{s['rawptr']:#010x} {s['rawsize']:>10}  {s['perm']}   {s['chars']:#010x}")
    p("")
    p("## Executable (code) sections")
    p(f"code_raw_bytes_total : {info['code_raw_bytes_total']} bytes "
      f"({info['code_raw_bytes_total']:,})")
    p(f"code_sections        : {', '.join(info['code_sections'])}")
    p("")
    p("## Custom (non-standard) sections")
    if not info["custom_sections"]:
        p("(none)")
    for s in info["custom_sections"]:
        p(f"  {s['name']:<10} VAddr={s['vaddr']:#x} VSize={s['vsize']} "
          f"RawPtr={s['rawptr']:#x} RawSize={s['rawsize']} perm={s['perm']}")
    p("")
    p("## .siud payload")
    if info["siud"] is None:
        p("(no .siud section)")
    else:
        si = info["siud"]
        for k, v in si.items():
            p(f"  {k:<18}: {v}")
    p("")
    p("## Imports")
    if not info["imports"]:
        p("(no imports)")
    else:
        for dll, funcs in info["imports"].items():
            p(f"  {dll}  ({len(funcs)} funcs)")
            for fn in funcs:
                p(f"      - {fn}")
    return "\n".join(L)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("pe")
    args = ap.parse_args()
    info = parse_pe(args.pe)
    sys.stdout.reconfigure(encoding="utf-8")
    print(report(info))
    return 0


if __name__ == "__main__":
    sys.exit(main())
