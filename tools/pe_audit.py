#!/usr/bin/env python3
"""
pe_audit.py - validate a generated Siu PE file without external tooling.

Pure standard library. Reads the DOS header, COFF header, optional header,
section table, and import descriptors by hand, then checks the properties the
native backend is expected to guarantee.

Usage:
    python tools/pe_audit.py app.exe [--allow kernel32.dll] [--max-size 32768] [--json]

Exit code 0 when every check passes, 1 otherwise.
"""
import argparse
import json
import struct
import sys

IMAGE_FILE_MACHINE_AMD64 = 0x8664
PE32P_MAGIC = 0x20B


def align_up(value, alignment):
    if alignment <= 0:
        return value
    return (value + alignment - 1) // alignment * alignment


class PE:
    def __init__(self, path):
        self.path = path
        with open(path, "rb") as fh:
            self.data = fh.read()
        self._parse()

    def _u16(self, off):
        return struct.unpack_from("<H", self.data, off)[0]

    def _u32(self, off):
        return struct.unpack_from("<I", self.data, off)[0]

    def _u64(self, off):
        return struct.unpack_from("<Q", self.data, off)[0]

    def _parse(self):
        d = self.data
        if len(d) < 0x40 or d[0:2] != b"MZ":
            raise ValueError("not a DOS image")
        self.e_lfanew = self._u32(0x3C)
        if d[self.e_lfanew:self.e_lfanew + 4] != b"PE\0\0":
            raise ValueError("missing PE signature")
        coff = self.e_lfanew + 4
        self.machine = self._u16(coff)
        self.num_sections = self._u16(coff + 2)
        self.timestamp = self._u32(coff + 4)
        self.size_opt = self._u16(coff + 16)
        self.characteristics = self._u16(coff + 18)

        opt = coff + 20
        self.magic = self._u16(opt)
        if self.magic != PE32P_MAGIC:
            raise ValueError("not a PE32+ image (magic 0x%04x)" % self.magic)
        self.entry = self._u32(opt + 16)
        self.base_of_code = self._u32(opt + 20)
        self.image_base = self._u64(opt + 24)
        self.section_align = self._u32(opt + 32)
        self.file_align = self._u32(opt + 36)
        self.size_of_image = self._u32(opt + 56)
        self.size_of_headers = self._u32(opt + 60)
        self.checksum_off = opt + 64
        self.stored_checksum = self._u32(self.checksum_off)
        self.subsystem = self._u16(opt + 68)
        self.num_dirs = self._u32(opt + 108)
        self.data_dirs = []
        for i in range(min(self.num_dirs, 16)):
            self.data_dirs.append((self._u32(opt + 112 + i * 8),
                                   self._u32(opt + 116 + i * 8)))

        self.sections = []
        sec = opt + self.size_opt
        for i in range(self.num_sections):
            off = sec + i * 40
            name = d[off:off + 8].rstrip(b"\0").decode("ascii", "replace")
            vsize = self._u32(off + 8)
            vaddr = self._u32(off + 12)
            raw_size = self._u32(off + 16)
            raw_ptr = self._u32(off + 20)
            chars = self._u32(off + 36)
            self.sections.append({
                "name": name, "vsize": vsize, "vaddr": vaddr,
                "raw_size": raw_size, "raw_ptr": raw_ptr, "chars": chars,
            })

        self.imports = self._read_imports()

    def rva_to_off(self, rva):
        for s in self.sections:
            span = max(s["vsize"], s["raw_size"])
            if s["vaddr"] <= rva < s["vaddr"] + span:
                return rva - s["vaddr"] + s["raw_ptr"]
        return None

    def _read_imports(self):
        result = []
        if len(self.data_dirs) < 2:
            return result
        rva, size = self.data_dirs[1]
        if rva == 0:
            return result
        off = self.rva_to_off(rva)
        if off is None:
            return result
        while True:
            desc = struct.unpack_from("<IIIII", self.data, off)
            if not any(desc):
                break
            ilt, _, _, name_rva, ft = desc
            name_off = self.rva_to_off(name_rva)
            dll = self.data[name_off:self.data.index(b"\0", name_off)].decode("ascii", "replace") \
                if name_off is not None else "?"
            funcs = self._read_thunks(ilt if ilt else ft)
            result.append({"dll": dll, "functions": funcs})
            off += 20
        return result

    def _read_thunks(self, rva):
        names = []
        off = self.rva_to_off(rva)
        if off is None:
            return names
        while True:
            thunk = self._u64(off)
            if thunk == 0:
                break
            if thunk & (1 << 63):
                names.append("#ordinal_%d" % (thunk & 0xFFFF))
            else:
                name_off = self.rva_to_off(thunk & 0x7FFFFFFF)
                if name_off is None:
                    names.append("<?>")
                else:
                    start = name_off + 2
                    end = self.data.index(b"\0", start)
                    names.append(self.data[start:end].decode("ascii", "replace"))
            off += 8
        return names

    def checksum(self):
        data = bytearray(self.data)
        data[self.checksum_off:self.checksum_off + 4] = b"\0\0\0\0"
        total = 0
        n = len(data)
        limit = n - (n % 2)
        for i in range(0, limit, 2):
            total += data[i] | (data[i + 1] << 8)
            total = (total & 0xFFFFFFFF) + (total >> 32)
        if n % 2:
            total += data[n - 1]
            total = (total & 0xFFFFFFFF) + (total >> 32)
        total = (total & 0xFFFF) + (total >> 16)
        total = total + (total >> 16)
        total = (total & 0xFFFF) + n
        return total & 0xFFFFFFFF


def audit(path, allowed_dlls, max_size):
    checks = []

    def check(name, ok, detail=""):
        checks.append({"check": name, "ok": bool(ok), "detail": detail})
        return ok

    try:
        pe = PE(path)
    except (ValueError, OSError) as exc:
        check("parse", False, str(exc))
        return None, checks

    size = len(pe.data)
    check("machine is AMD64", pe.machine == IMAGE_FILE_MACHINE_AMD64, hex(pe.machine))
    check("size <= %d" % max_size, size <= max_size, "%d B" % size)

    for label, align, limit in (("file_alignment", pe.file_align, 512),
                                ("section_alignment", pe.section_align, 4096)):
        ok = align >= limit and align & (align - 1) == 0
        check("%s is a power of two >= %d" % (label, limit), ok, hex(align))
    check("file_alignment <= section_alignment",
          pe.file_align <= pe.section_align, "")

    highest = 0
    prev_end = 0
    for s in pe.sections:
        end = s["vaddr"] + max(s["vsize"], s["raw_size"])
        highest = max(highest, end)
        raw_end = s["raw_ptr"] + s["raw_size"]
        if s["raw_size"] and raw_end > size:
            check("section %s raw data inside file" % s["name"], False,
                  "%d > %d" % (raw_end, size))
        if s["raw_ptr"] and s["raw_ptr"] < prev_end:
            check("section %s does not overlap previous raw data" % s["name"], False, "")
        prev_end = raw_end if s["raw_size"] else prev_end

    expected_image = align_up(highest, pe.section_align)
    check("SizeOfImage matches section layout",
          pe.size_of_image == expected_image,
          "stored 0x%x expected 0x%x" % (pe.size_of_image, expected_image))
    check("SizeOfHeaders is aligned",
          pe.size_of_headers % pe.file_align == 0, hex(pe.size_of_headers))
    entry_off = pe.rva_to_off(pe.entry)
    check("entry point maps into a section", entry_off is not None, hex(pe.entry))

    computed = pe.checksum()
    if pe.stored_checksum == 0:
        check("checksum", True, "unset (allowed for images)")
    else:
        check("checksum matches", computed == pe.stored_checksum,
              "stored 0x%x computed 0x%x" % (pe.stored_checksum, computed))

    dlls = [i["dll"] for i in pe.imports]
    unexpected = [d for d in dlls if d.lower() not in allowed_dlls]
    check("imports only allowed DLLs", not unexpected, ", ".join(unexpected) or "none")

    for imp in pe.imports:
        check("%s import table is readable" % imp["dll"],
              bool(imp["functions"]),
              "%d functions" % len(imp["functions"]))

    return pe, checks


def main(argv=None):
    ap = argparse.ArgumentParser(description="Audit a generated Siu PE file.")
    ap.add_argument("files", nargs="+")
    ap.add_argument("--allow", default="kernel32.dll",
                    help="comma separated DLL whitelist (default: kernel32.dll)")
    ap.add_argument("--max-size", type=int, default=32768)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    allowed = {a.strip().lower() for a in args.allow.split(",") if a.strip()}
    rows = []
    failed = 0
    for path in args.files:
        pe, checks = audit(path, allowed, args.max_size)
        bad = [c for c in checks if not c["ok"]]
        if bad:
            failed += 1
        rows.append({
            "file": path,
            "size": len(pe.data) if pe else None,
            "sections": [s["name"] for s in pe.sections] if pe else [],
            "text_size": next((s["raw_size"] for s in pe.sections if s["name"] == ".text"), None) if pe else None,
            "imports": {i["dll"]: i["functions"] for i in pe.imports} if pe else {},
            "checks": checks,
            "ok": not bad,
        })

    if args.json:
        print(json.dumps(rows, indent=2))
    else:
        for row in rows:
            status = "PASS" if row["ok"] else "FAIL"
            print("%s  %s  %d B" % (status, row["file"], row["size"] or 0))
            for dll, funcs in row["imports"].items():
                print("      %-14s %2d functions: %s" % (dll, len(funcs), ", ".join(funcs)))
            for c in row["checks"]:
                if not c["ok"]:
                    print("      ! %s (%s)" % (c["check"], c["detail"]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
