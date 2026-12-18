#!/usr/bin/env bash
# build-nsl-blob.sh - Linux twin of tools/build_nsl_blob.ps1
#
# Compiles runtime/nsl/nsl.c into a relocatable, libc-free code block and
# regenerates src/nsl_blob.h. The block is copied verbatim into every generated
# ELF, so it must stay position independent and must not reference any external
# symbol: `nm -u` has to come back empty.
#
# Every helper is compiled with the MS x64 convention (see NSL_FN in nsl.c)
# because the emitter passes arguments in rcx/rdx/r8, the same layout the
# pre-existing Windows-built blob used. Re-run after touching nsl.c:
#
#   ./tools/build-nsl-blob.sh
set -euo pipefail
cd "$(dirname "$0")/.."

src=runtime/nsl/nsl.c
lds=runtime/nsl/nsl.ld
tmp=build/nsl_blob
out=src/nsl_blob.h

for tool in gcc ld objcopy nm objdump; do
  command -v "$tool" >/dev/null || { echo "missing $tool" >&2; exit 1; }
done

mkdir -p "$tmp"

flags=(
  -std=c11 -O2
  -ffreestanding -fno-builtin -fno-stack-protector
  -fno-asynchronous-unwind-tables -fno-unwind-tables
  -fno-zero-initialized-in-bss
  -fno-jump-tables
  -mno-red-zone
  -fcf-protection=none
  -fno-tree-loop-distribute-patterns
  # The runtime helpers the block calls (RT_LIST_NEW and friends) are hand
  # written and clobber the registers the MS x64 ABI calls callee-saved, so the
  # block must not rely on them being preserved. Same flags as the Windows build.
  -fcall-used-rdi -fcall-used-rsi -fcall-used-rbx
  -fcall-used-r12 -fcall-used-r13 -fcall-used-r14 -fcall-used-r15
  -Wall -Wextra
)

gcc "${flags[@]}" -c "$src" -o "$tmp/nsl.o"

undef="$(nm -u "$tmp/nsl.o" || true)"
if [ -n "$undef" ]; then
  echo "nsl.o has undefined symbols and cannot be embedded:" >&2
  echo "$undef" >&2
  exit 1
fi

ld -T "$lds" -e nsl_list_pop -o "$tmp/nsl.elf" "$tmp/nsl.o"
objcopy -O binary -j .nsl "$tmp/nsl.elf" "$tmp/nsl.bin"

secvma="$(objdump -h "$tmp/nsl.elf" | awk '$2==".nsl"{print $4}')"
[ -n "$secvma" ] || { echo ".nsl section not found" >&2; exit 1; }

size="$(stat -c %s "$tmp/nsl.bin")"
secvma=$((16#$secvma))

python3 - "$tmp" "$secvma" "$size" "$out" <<'PY'
import subprocess, sys
tmp, secvma, size, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
data = open(f"{tmp}/nsl.bin", "rb").read()
assert len(data) == size

nm = subprocess.check_output(["nm", "-n", f"{tmp}/nsl.elf"], text=True)
offs = {}
for line in nm.splitlines():
    parts = line.split()
    if len(parts) == 3:
        try:
            offs[parts[2]] = int(parts[0], 16) - secvma
        except ValueError:
            pass

names = {
    "nsl_list_pop": "POP", "nsl_list_insert": "INSERT", "nsl_list_remove_at": "REMOVEAT",
    "nsl_list_clear": "CLEAR", "nsl_list_index_of": "INDEXOF", "nsl_list_contains": "CONTAINS",
    "nsl_list_slice": "SLICE", "nsl_list_concat": "CONCAT", "nsl_list_reverse": "REVERSE",
    "nsl_list_flatten": "FLATTEN", "nsl_map_values": "VALUES", "nsl_map_entries": "ENTRIES",
    "nsl_map_remove": "REMOVE", "nsl_map_clear": "MCLEAR",
    "nsl_fmt_bin": "FMTBIN", "nsl_fmt_oct": "FMTOCT", "nsl_fmt_hex": "FMTHEX",
    "nsl_str_replace": "SREPLACE", "nsl_str_substring": "SSUBSTR",
    "nsl_str_chars": "SCHARS", "nsl_str_chr": "SCHR", "nsl_str_ord": "SORD",
    "nsl_str_repeat": "SREPEAT", "nsl_str_pad_start": "SPADSTART",
    "nsl_str_pad_end": "SPADEND", "nsl_str_parse_int": "SPARSEINT",
    "nsl_list_all": "ALL", "nsl_list_any": "ANY", "nsl_list_each": "EACH",
    "nsl_fs_exists": "FSEXISTS", "nsl_fs_is_file": "FSISFILE",
    "nsl_fs_is_dir": "FSISDIR", "nsl_fs_mkdir": "FSMKDIR",
    "nsl_fs_remove": "FSREMOVE", "nsl_fs_rename": "FSRENAME",
    "nsl_fs_size": "FSSIZE",
    "nsl_fmt_format": "FMTFORMAT",
    "nsl_list_sort_by": "SORTBY",
    "nsl_fs_append_text": "FSAPPEND",
    "nsl_fs_write_bytes": "FSWRITEBYTES",
    "nsl_global_range": "RANGE",
    "nsl_global_float": "FLOAT",
    "nsl_global_assert": "ASSERT",
    "nsl_global_error": "ERROR",
    "nsl_global_eprint": "EPRINT",
    "nsl_global_eprintln": "EPRINTLN",
    "nsl_test_assert_eq": "TESTEQ",
    "nsl_test_assert_true": "TESTTRUE",
    "nsl_test_fail": "TESTFAIL",
    "nsl_diag_warn": "DIAGWARN",
    "nsl_diag_info": "DIAGINFO",
    "nsl_net_url_encode": "NETURLENCODE",
}

missing = [n for n in names if n not in offs]
if missing:
    sys.exit("missing symbols: " + ", ".join(missing))
for n, o in offs.items():
    if n in names and (o < 0 or o >= size):
        sys.exit(f"{n} offset {o} out of range")

lines = [
    "/* Auto-generated, do not edit by hand: tools/build-nsl-blob.sh generated this from runtime/nsl/nsl.c */",
    "#ifndef SIU_NSL_BLOB_H",
    "#define SIU_NSL_BLOB_H",
    "",
    f"#define NSL_BLOB_LEN {size}",
]
for n in names:
    lines.append(f"#define NSL_OFF_{names[n]} {offs[n]}")
lines.append("")
lines.append("static const unsigned char g_nsl_blob[NSL_BLOB_LEN] = {")
row = []
for i, b in enumerate(data):
    row.append(f"0x{b:02x},")
    if i % 24 == 23 or i == size - 1:
        lines.append("    " + "".join(row))
        row = []
lines.append("};")
lines.append("")
lines.append("#endif")
open(out, "w").write("\n".join(lines) + "\n")
print(f"wrote {out}: {size} bytes")
PY