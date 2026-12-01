#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
silentaudit_scan.py — 静默失败专项机械扫描器（只读，标准库）。

用法:
    python tools/silentaudit_scan.py

输入:
    D:\\Siu\\src\\*.c
输出:
    build\\silentaudit_scan.csv       逐条命中
    build\\silentaudit_scan.json      结构化
    build\\silentaudit_scan_summary.txt  控制台汇总副本

设计原则:
    - 只做机械正则命中，不做语义判定；严重度由人工在 docs/16 里分级。
    - 每条命中给出 文件:行号 + 所在函数（启发式）+ 原文行。
    - I/O 调用额外标记 return_checked_guess（是否看起来检查了返回值）。
"""
from __future__ import annotations

import csv
import json
import os
import re
import sys
from dataclasses import dataclass, asdict
from typing import Optional

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_DIR = os.path.join(ROOT, "src")
BUILD_DIR = os.path.join(ROOT, "build")

# ---- 14 条模式 ----------------------------------------------------------
PATTERNS = [
    ("P01_fwrite",       re.compile(r"\bfwrite\s*\("),                                     "I/O:fwrite"),
    ("P02_fprintf",      re.compile(r"\bfprintf\s*\("),                                    "I/O:fprintf"),
    ("P03_fclose",       re.compile(r"\bfclose\s*\("),                                     "I/O:fclose"),
    ("P04_fread",        re.compile(r"\bfread\s*\("),                                      "I/O:fread"),
    ("P05_fflush",       re.compile(r"\bfflush\s*\("),                                     "I/O:fflush"),
    ("P06_plat_write",   re.compile(r"\bplat_write_all\s*\("),                             "I/O:plat_write_all"),
    ("P07_plat_read",    re.compile(r"\bplat_read_exact\s*\("),                            "I/O:plat_read_exact"),
    ("P08_void_cast",    re.compile(r"\(\s*void\s*\)\s*[A-Za-z_]"),                        "discard:(void)"),
    ("P09_ignore_macro", re.compile(r"SIU_UNUSED|/\*\s*ignore|/\*\s*忽略|//\s*TODO|//\s*FIXME|//\s*skip", re.IGNORECASE),
                                                                                          "swallow-comment"),
    ("P10_alloc",        re.compile(r"\b(?:siu_malloc|siu_calloc|siu_realloc|malloc|calloc|realloc)\s*\("),
                                                                                          "alloc"),
    ("P11_errno",        re.compile(r"\berrno\b|GetLastError\s*\("),                       "errno/GetLastError"),
    ("P12_empty_brace",  re.compile(r"\{\s*(?:/\*.*?\*/)?\s*\}"),                          "empty-block"),
    ("P13_return0",      re.compile(r"\breturn\s+0\s*;"),                                  "return-success"),
    ("P14_ret_ok",       re.compile(r"\breturn\s+SIU_OK\b|\breturn\s+SIU_SUCCESS\b"),      "return-SIU_OK"),
]

IO_PAT_IDS = {"P01_fwrite","P02_fprintf","P03_fclose","P04_fread","P05_fflush",
              "P06_plat_write","P07_plat_read"}

# 函数定义启发式：列顶格、含 '('、以 ')' 或 ')' + 注释结尾，下一个非空行以 '{' 顶格开头
RE_FUNC_DEF = re.compile(r"^[A-Za-z_][A-Za-z0-9_ \t\*]*\([^;]*\)\s*(?:/\*.*?\*/)?\s*$")
RE_FUNC_BRACE = re.compile(r"^\{\s*(?:/\*.*?\*/)?\s*$")
# 从函数签名里提取函数名
RE_FUNC_NAME = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*\(")


@dataclass
class Hit:
    file: str
    line: int
    column: int
    pattern_id: str
    category: str
    function: str
    text: str
    checked_guess: str  # yes/no/unknown  (仅 I/O 类有意义)


def find_function_spans(lines: list[str]) -> list[tuple[int, int, str]]:
    """返回 [(start_line_idx, end_line_idx, func_name)]，行号 0-based。"""
    spans = []
    n = len(lines)
    i = 0
    while i < n:
        line = lines[i]
        if line and not line.startswith((" ", "\t")) and RE_FUNC_DEF.match(line):
            # 找下一个非空行
            j = i + 1
            while j < n and not lines[j].strip():
                j += 1
            if j < n and RE_FUNC_BRACE.match(lines[j]):
                # 函数起点 = i，扫到列顶格 '}'
                name_m = RE_FUNC_NAME.search(line)
                name = name_m.group(1) if name_m else "?"
                depth = 0
                k = j
                end = j
                started = False
                while k < n:
                    depth += lines[k].count("{") - lines[k].count("}")
                    if "{" in lines[k]:
                        started = True
                    if started and depth <= 0:
                        end = k
                        break
                    k += 1
                spans.append((i, end, name))
                i = end + 1
                continue
        i += 1
    return spans


def function_at(spans: list[tuple[int, int, str]], idx: int) -> str:
    for s, e, name in spans:
        if s <= idx <= e:
            return name
    return "<top-level>"


def guess_checked(lines: list[str], idx: int, pat_id: str) -> str:
    """启发式：判断该行的 I/O 调用返回值是否被检查。"""
    if pat_id not in IO_PAT_IDS:
        return "n/a"
    # 收集当前语句：从 idx 往前找语句起点，往后找 ';'
    stmt = lines[idx]
    # 同一行就有赋值或 if/while 包裹
    stripped = stmt.lstrip()
    if stripped.startswith(("if", "while", "for", "switch", "return")):
        return "yes"
    # 同一行有 '=' 在调用之前（赋值接收返回值）
    # 找 '=' 在 '(' 之前
    call_pos = stmt.find("(")
    eq_pos = stmt.rfind("=", 0, call_pos)
    if eq_pos >= 0 and stmt[eq_pos] == "=":
        return "yes"
    # (void) 强转 = 显式丢弃
    if re.match(r"\(\s*void\s*\)", stripped):
        return "no-explicit-cast"
    # 向后看 3 行是否紧接 if (... == -1 / != 0 / <0)
    for k in range(idx + 1, min(idx + 4, len(lines))):
        s = lines[k].strip()
        if not s:
            continue
        if s.startswith("if") and re.search(r"(-?1|<\s*0|!=\s*0|==\s*0)", s):
            return "yes-next-line"
        break
    return "no-guess"


def scan_file(path: str) -> tuple[list[Hit], int]:
    with open(path, "r", encoding="utf-8") as f:
        text = f.read()
    lines = text.splitlines()
    spans = find_function_spans(lines)
    hits: list[Hit] = []
    for idx, line in enumerate(lines):
        for pat_id, regex, cat in PATTERNS:
            for m in regex.finditer(line):
                # 跳过注释里的命中（粗略：行首 // 或 /* ... */ 整行）
                stripped = line.strip()
                col = m.start() + 1
                func = function_at(spans, idx)
                checked = guess_checked(lines, idx, pat_id)
                hits.append(Hit(
                    file=os.path.relpath(path, ROOT).replace("\\", "/"),
                    line=idx + 1,
                    column=col,
                    pattern_id=pat_id,
                    category=cat,
                    function=func,
                    text=line.rstrip(),
                    checked_guess=checked,
                ))
    return hits, len(lines)


def main() -> int:
    os.makedirs(BUILD_DIR, exist_ok=True)
    c_files = sorted(
        os.path.join(SRC_DIR, f) for f in os.listdir(SRC_DIR) if f.endswith(".c")
    )
    all_hits: list[Hit] = []
    total_lines = 0
    per_file_lines: dict[str, int] = {}
    for p in c_files:
        hits, nlines = scan_file(p)
        all_hits.extend(hits)
        total_lines += nlines
        per_file_lines[os.path.relpath(p, ROOT).replace("\\", "/")] = nlines

    # 统计
    per_pat: dict[str, int] = {}
    for h in all_hits:
        per_pat[h.pattern_id] = per_pat.get(h.pattern_id, 0) + 1

    # 写 CSV
    csv_path = os.path.join(BUILD_DIR, "silentaudit_scan.csv")
    with open(csv_path, "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["file", "line", "column", "pattern_id", "category",
                    "function", "checked_guess", "text"])
        for h in all_hits:
            w.writerow([h.file, h.line, h.column, h.pattern_id, h.category,
                        h.function, h.checked_guess, h.text])

    # 写 JSON
    json_path = os.path.join(BUILD_DIR, "silentaudit_scan.json")
    with open(json_path, "w", encoding="utf-8") as f:
        json.dump({
            "src_dir": "src/",
            "file_count": len(c_files),
            "total_lines": total_lines,
            "per_file_lines": per_file_lines,
            "patterns": [
                {"id": pid, "category": cat, "hits": per_pat.get(pid, 0)}
                for pid, _, cat in PATTERNS
            ],
            "hits": [asdict(h) for h in all_hits],
        }, f, ensure_ascii=False, indent=2)

    # 控制台汇总
    summary_lines = []
    summary_lines.append(f"silentaudit_scan 汇总")
    summary_lines.append(f"  扫描目录: src/")
    summary_lines.append(f"  扫描文件: {len(c_files)} 个 .c")
    summary_lines.append(f"  扫描行数: {total_lines}")
    summary_lines.append(f"  命中总数: {len(all_hits)}")
    summary_lines.append(f"  各模式命中:")
    for pid, _, cat in PATTERNS:
        summary_lines.append(f"    {pid:18s} [{cat:22s}] = {per_pat.get(pid,0)}")
    summary = "\n".join(summary_lines)
    print(summary)
    with open(os.path.join(BUILD_DIR, "silentaudit_scan_summary.txt"), "w",
              encoding="utf-8") as f:
        f.write(summary + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
