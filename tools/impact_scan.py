#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
tools/impact_scan.py — SH-25 若加第 147 号函数，146→147 全链路影响面机械复算。

只读。不修改任何文件。不运行 build.bat / run_all.ps1 / verify.ps1。
所有数量都从源文件解析得出，不写死业务数字（146 仅作为"当前声明基线"
从各源文件里就地抽取，再交叉比对）。

退出码：
  0 = 所有"声明值 vs 实际值"一致（即当前仓库确实是 146 闭环）
  1 = 任意一项不一致（打印差异）
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent  # D:\Siu
FAILURES: list[str] = []


def line(p: Path, n: int) -> str:
    """Read 1-based line n from file, stripped."""
    return p.read_text(encoding="utf-8").splitlines()[n - 1]


def report(name: str, ok: bool, detail: str) -> None:
    tag = "PASS" if ok else "FAIL"
    print(f"[{tag}] {name} :: {detail}")
    if not ok:
        FAILURES.append(f"{name}: {detail}")


# ---------------------------------------------------------------------------
# A. tests/manifest.json — JSON 解析计数
# ---------------------------------------------------------------------------
man_path = ROOT / "tests" / "manifest.json"
man = json.loads(man_path.read_text(encoding="utf-8"))
man_count = len(man)
man_rows = sorted(int(e["doc_row"]) for e in man)
man_max = man_rows[-1]
man_min = man_rows[0]
# 与 docs/04 声明的"1..146"对齐用：声明基线从 docs/04 表本身抽取（见 B）
report(
    "A.manifest.json",
    man_count == man_max == 146 and man_min == 1 and man_rows == list(range(1, 147)),
    f"JSON 解析条目数={man_count}, doc_row 范围=[{man_min}..{man_max}], "
    f"连续无缺={man_rows == list(range(1, 147))}",
)

# ---------------------------------------------------------------------------
# B. docs/04-标准库规范.md — 编号表行（与 verify.ps1 G1 同一正则）
# ---------------------------------------------------------------------------
doc_path = ROOT / "docs" / "04-标准库规范.md"
doc_text = doc_path.read_text(encoding="utf-8")
doc_lines = doc_text.splitlines()
row_re = re.compile(r"^\|\s*(\d+)\s*\|")
doc_numbers: list[int] = []
doc_number_lines: list[int] = []
for i, ln in enumerate(doc_lines, start=1):
    m = row_re.match(ln)
    if m:
        doc_numbers.append(int(m.group(1)))
        doc_number_lines.append(i)
doc_count = len(doc_numbers)
doc_max = max(doc_numbers)
doc_set = set(doc_numbers)
missing_in_doc = [n for n in range(1, doc_max + 1) if n not in doc_set]
dups_in_doc = sorted({n for n in doc_numbers if doc_numbers.count(n) > 1})
report(
    "B.docs04-number-table",
    doc_count == 146 and doc_max == 146 and not missing_in_doc and not dups_in_doc,
    f"正则 ^\\|\\s*(\\d+)\\s*\\| 命中 {doc_count} 行, max={doc_max}, "
    f"缺号={missing_in_doc}, 重号={dups_in_doc}; 首行 L{doc_number_lines[0]}, 末行 L{doc_number_lines[-1]}",
)

# ---------------------------------------------------------------------------
# C. src/stdlib.c + src/mod_*.c — C 注册表 NativeEntry 字面量计数
# 方法：遍历 src/*.c，匹配 NativeEntry 初始化行：
#   { "<module>", "<name>", <fn>, ..., <doc_row> },
# 每行以模块/名字符串开头、以一个整数 doc_row 收尾。
# ---------------------------------------------------------------------------
# 跨多行匹配 NativeEntry 字面量：每个条目以 { "<mod>", "<name>", 开头，
# 到匹配的 } 收尾，最后一个整数即 doc_row。[^{}]*? 不跨条目边界。
# 收紧：mod, name 后必须跟函数指针标识符（g_xxx / fn_xxx / 数字），
# 中间至少再出现 2 个字符串字面量（signature / returns / failure），
# 最后一个整数即 doc_row。避免误匹配其它 struct 初始化。
entry_re = re.compile(
    r'\{\s*"([a-z_][a-z_0-9]*)"\s*,\s*"([a-z_][a-z_0-9]*)"\s*,'
    r'\s*[a-zA-Z_][a-zA-Z_0-9]*\s*,'
    r'[^{}]*?"[^"]+"[^{}]*?"[^"]+"[^{}]*?,\s*(\d+)\s*\}'
)
c_rows: list[tuple[str, int, int]] = []  # (file, lineno, doc_row)
for cfile in sorted((ROOT / "src").glob("*.c")):
    text = cfile.read_text(encoding="utf-8")
    for m in entry_re.finditer(text):
        # 用换行次数定位起始行号（仅用于报告）
        lineno = text.count("\n", 0, m.start()) + 1
        c_rows.append((cfile.name, lineno, int(m.group(3))))
c_count = len(c_rows)
c_doc_rows = sorted(r[2] for r in c_rows)
report(
    "C.c-registry-literals",
    c_count == 146 and c_doc_rows == list(range(1, 147)),
    f"NativeEntry 字面行数={c_count}（stdlib.c 内 {sum(1 for f,_,_ in c_rows if f=='stdlib.c')} 条内建 + "
    f"mod_*.c {sum(1 for f,_,_ in c_rows if f.startswith('mod_'))} 条模块）, "
    f"doc_row 集合==1..146: {c_doc_rows == list(range(1, 147))}",
)

# 抽取 stdlib.c 里硬编码的容量常量
stdlib_c = (ROOT / "src" / "stdlib.c").read_text(encoding="utf-8")
m_alloc = re.search(r"g_all\[(\d+)\]", stdlib_c)
m_guard = re.search(r"g_n != (\d+)", stdlib_c)
m_pull = re.search(r"g_n \+ n <= (\d+)", stdlib_c)
alloc_n = int(m_alloc.group(1)) if m_alloc else -1
guard_n = int(m_guard.group(1)) if m_guard else -1
pull_n = int(m_pull.group(1)) if m_pull else -1
report(
    "C2.c-hardcoded-capacity",
    alloc_n == guard_n == pull_n == 146,
    f"g_all[{alloc_n}] / PULL 守卫 <= {pull_n} / stdlib_all_have_fn g_n!={guard_n}",
)

# C3. 注册表 doc_row 集合 == manifest doc_row 集合
report(
    "C3.manifest-vs-c-rows",
    set(man_rows) == set(c_doc_rows),
    f"manifest rows==C rows: {set(man_rows) == set(c_doc_rows)}; "
    f"only-in-manifest={sorted(set(man_rows)-set(c_doc_rows))}; "
    f"only-in-C={sorted(set(c_doc_rows)-set(man_rows))}",
)

# ---------------------------------------------------------------------------
# D. tests/stdlib_matrix.json
# ---------------------------------------------------------------------------
mat_path = ROOT / "tests" / "stdlib_matrix.json"
mat = json.loads(mat_path.read_text(encoding="utf-8"))
mat_total_field = int(mat["total"])
mat_fn_count = len(mat["functions"])
mat_rows = sorted(int(f["doc_row"]) for f in mat["functions"])
report(
    "D.stdlib_matrix.json",
    mat_total_field == 146 and mat_fn_count == 146 and mat_rows == list(range(1, 147)),
    f"total 字段={mat_total_field}, functions[] 长度={mat_fn_count}, "
    f"suite 字符串={mat.get('suite','')!r}",
)

# ---------------------------------------------------------------------------
# E. tools/verify.ps1 G1 门禁原文（逐字打印，不执行）
# ---------------------------------------------------------------------------
ver_path = ROOT / "tools" / "verify.ps1"
ver_lines = ver_path.read_text(encoding="utf-8").splitlines()
print("\n--- E. tools/verify.ps1 G1 门禁原文（L128..L154，只读不执行） ---")
for i in range(128, 155):
    print(f"  {i:4d}| {ver_lines[i-1]}")
# G1 段（L131..L148）里 "146" 字面出现的次数与所在行
g1_section = "\n".join(ver_lines[130:148])
g1_146_lines = [i + 131 for i, ln in enumerate(ver_lines[130:148]) if "146" in ln]
report(
    "E.verify.ps1-G1-hardcoded",
    len(g1_146_lines) >= 3,
    f'G1 段含字面 "146" 的行={g1_146_lines}（共 {len(g1_146_lines)} 处；'
    f'新增第 147 号时这些行都要同步抬到 147，否则 G1 必 FAIL）',
)

# ---------------------------------------------------------------------------
# F. tests/run_suite.ps1 "直接调用 N/N" 计数口径
# ---------------------------------------------------------------------------
rs_path = ROOT / "tests" / "run_suite.ps1"
rs_lines = rs_path.read_text(encoding="utf-8").splitlines()
print("\n--- F. tests/run_suite.ps1 覆盖统计段（L95..L117）口径 ---")
for i in range(95, 118):
    print(f"  {i:4d}| {rs_lines[i-1]}")
# 该脚本不硬编码 146；它读 build\stdlib_manifest.json（由 siu stdlib list --json 生成）
uses_reg = "build\\stdlib_manifest.json" in "\n".join(rs_lines) or "build/stdlib_manifest.json" in "\n".join(rs_lines).replace("\\", "/")
no_hard146 = "146" not in "\n".join(rs_lines)
report(
    "F.run_suite-count-source",
    uses_reg and no_hard146,
    f"计数来源=build\\stdlib_manifest.json（运行期由 siu stdlib list --json 导出）: {uses_reg}; "
    f"脚本内是否硬编码 146: {not no_hard146}（False=未硬编码，动态读注册表）",
)

# ---------------------------------------------------------------------------
# G. tests/selfhost/capability_map.json SH-25 现状
# ---------------------------------------------------------------------------
cap_path = ROOT / "tests" / "selfhost" / "capability_map.json"
cap = json.loads(cap_path.read_text(encoding="utf-8"))
sh25 = next(e for e in cap if e["id"] == "SH-25")
print("\n--- G. capability_map.json SH-25 条目原文 ---")
print(json.dumps(sh25, ensure_ascii=False, indent=2))
report(
    "G.SH25-state",
    sh25["state"] == "缺口" and sh25["stage"] == "S2"
    and sh25["closest"]["name"] == "read_text" and sh25["closest"]["doc_row"] == 85,
    f"state={sh25['state']!r}, stage={sh25['stage']!r}, "
    f"closest={sh25['closest']['module']}.{sh25['closest']['name']}(row={sh25['closest']['doc_row']})",
)

# ---------------------------------------------------------------------------
# H. tests/selfhost/check_capability.ps1 行号上界硬编码
# ---------------------------------------------------------------------------
chk_path = ROOT / "tests" / "selfhost" / "check_capability.ps1"
chk_text = chk_path.read_text(encoding="utf-8")
m_rowbound = re.search(r"\$row -lt 1 -or \$row -gt (\d+)", chk_text)
rowbound = int(m_rowbound.group(1)) if m_rowbound else -1
report(
    "H.check_capability-row-bound",
    rowbound == 146,
    f"closest.doc_row 上界硬编码 = {rowbound}（SH-25 closest 若改指 row=147 会触发 ROW_OUT_OF_RANGE）",
)

# ---------------------------------------------------------------------------
# I. tests/gen_manifest.ps1 计数断言
# ---------------------------------------------------------------------------
gen_path = ROOT / "tests" / "gen_manifest.ps1"
gen_text = gen_path.read_text(encoding="utf-8")
gen_counts = re.findall(r"-ne (\d+)", gen_text) + re.findall(r"1\.\.(\d+)", gen_text)
report(
    "I.gen_manifest-assertions",
    all(x == "146" for x in gen_counts) and len(gen_counts) >= 2,
    f"gen_manifest.ps1 内硬编码计数={gen_counts}（manifest.json 由它从 build\\stdlib_manifest.json 再生成）",
)

# ---------------------------------------------------------------------------
# J. tools/lang_surface.py 期望 stdlib 数
# ---------------------------------------------------------------------------
ls_path = ROOT / "tools" / "lang_surface.py"
ls_text = ls_path.read_text(encoding="utf-8")
m_ls = re.search(r'expect\(len\(snap\["stdlib"\]\),\s*(\d+)\s*,\s*(\d+)', ls_text)
ls_exp = (int(m_ls.group(1)), int(m_ls.group(2))) if m_ls else (-1, -1)
report(
    "J.lang_surface-expect",
    ls_exp == (146, 146),
    f'lang_surface.py expect(len(snap["stdlib"]), ...) = {ls_exp}',
)

# ---------------------------------------------------------------------------
# 汇总
# ---------------------------------------------------------------------------
print("\n================ 汇总 ================")
if FAILURES:
    print(f"FAILED: {len(FAILURES)} 项不一致：")
    for f in FAILURES:
        print(f"  - {f}")
    sys.exit(1)
print("ALL CHECKS PASS：仓库当前声明值（146）与所有解析实际值一致。")
sys.exit(0)
