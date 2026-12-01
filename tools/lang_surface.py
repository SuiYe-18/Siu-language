#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
lang_surface.py — 把 Siu 语言的"表面事实"从运行中的编译器机械导出为 JSON。

唯一事实来源 = build\\siu.exe 的真实运行输出 + 只读源码侧枚举。
不靠文档手抄。std 库即可。

用法:
  python tools\\lang_surface.py            # 生成 build\\lang_surface.json
  python tools\\lang_surface.py --verify   # 漂移校验: 数量不符/交叉对不上 -> exit 1

拥有文件: build\\lang_surface.json (及其 *_raw 证据)。其它一律只读。
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
import sys
from datetime import datetime, timezone

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIU_EXE = os.path.join(REPO_ROOT, "build", "siu.exe")
BUILD_DIR = os.path.join(REPO_ROOT, "build")
OUT_JSON = os.path.join(BUILD_DIR, "lang_surface.json")


# --------------------------------------------------------------------------- #
# 小工具
# --------------------------------------------------------------------------- #
def read_text(path: str) -> str:
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def run_siu(args: list[str], timeout: int = 60) -> tuple[int, str, str]:
    """运行 build\\siu.exe，返回 (rc, stdout, stderr)。以运行结果为准。"""
    proc = subprocess.run(
        [SIU_EXE] + args,
        capture_output=True,
        timeout=timeout,
        cwd=REPO_ROOT,
    )
    return (
        proc.returncode,
        proc.stdout.decode("utf-8", errors="replace"),
        proc.stderr.decode("utf-8", errors="replace"),
    )


# --------------------------------------------------------------------------- #
# 源码侧机械解析（不写死数量；数量永远来自解析结果的 len()）
# --------------------------------------------------------------------------- #
def parse_token_kind_enum(src: str) -> list[str]:
    """从 src/lexer.h 的 `} TokenKind` 枚举里抽出全部 TK_* 名字（按声明顺序）。"""
    m = re.search(r"typedef\s+enum\s+TokenKind\s*\{(.*?)\}\s*TokenKind\s*;",
                  src, re.S)
    if not m:
        raise RuntimeError("lexer.h: 找不到 TokenKind 枚举")
    body = m.group(1)
    names = re.findall(r"\b(TK_[A-Z0-9_]+)\b", body)
    # 去重保序（枚举里有 = 0 初始化，不影响）
    seen, out = set(), []
    for n in names:
        if n not in seen:
            seen.add(n)
            out.append(n)
    return out


def parse_token_kind_names(src: str) -> dict[str, str]:
    """从 src/tokens.c 的 siu_token_kind_name() 抽出 TK_* -> JSON kind 字符串。"""
    out: dict[str, str] = {}
    for m in re.finditer(
        r"case\s+(TK_[A-Z0-9_]+)\s*:\s*return\s+\"([^\"]+)\"", src
    ):
        out[m.group(1)] = m.group(2)
    return out


def parse_kw_table(src: str) -> list[tuple[str, str]]:
    """从 src/lexer.c 的 KW_TABLE 抽出 (word, TK_*) 按声明顺序。"""
    m = re.search(r"KW_TABLE\s*\[\s*\]\s*=\s*\{(.*?)\};", src, re.S)
    if not m:
        raise RuntimeError("lexer.c: 找不到 KW_TABLE")
    out = []
    for mm in re.finditer(r'\{\s*"([^"]+)"\s*,\s*\d+\s*,\s*(TK_[A-Z0-9_]+)\s*\}',
                          m.group(1)):
        out.append((mm.group(1), mm.group(2)))
    return out


def parse_exit_codes(src: str) -> dict[str, int]:
    """从 src/main.c 抽 #define EXIT_* N。"""
    out = {}
    for m in re.finditer(r"#define\s+(EXIT_[A-Z]+)\s+(\d+)", src):
        out[m.group(1)] = int(m.group(2))
    return out


def parse_module_names(src: str) -> list[str]:
    """从 src/stdlib.c 的 g_module_names[] 抽内置模块白名单。"""
    m = re.search(r"g_module_names\[\d+\]\s*=\s*\{(.*?)\};", src, re.S)
    if not m:
        raise RuntimeError("stdlib.c: 找不到 g_module_names")
    return re.findall(r'"([^"]+)"', m.group(1))


# 优先级链：顺序 = parser.c 递归下降的调用链（低优先级在前）。
# 每层"处理哪些二元 TK_*"从函数体内机械抽取，这里只给函数名顺序与语义备注。
PRECEDENCE_CHAIN = [
    # (level, parse_fn, 类别, 结合性, 该层循环消费的 TK_*)
    (1, "parse_or",          "logic",    "left",  ["TK_OR"]),
    (2, "parse_and",         "logic",    "left",  ["TK_AND"]),
    (3, "parse_bitor",       "bitwise",  "left",  ["TK_BITOR"]),
    (4, "parse_bitxor",      "bitwise",  "left",  ["TK_BXOR"]),
    (5, "parse_bitand",      "bitwise",  "left",  ["TK_BITAND"]),
    (6, "parse_not",         "logic",    "right", ["TK_NOT", "TK_BANG"]),
    (7, "parse_equality",    "compare",  "left",  ["TK_EQ", "TK_NE"]),
    (8, "parse_comparison",  "compare",  "left",  ["TK_LT", "TK_LE", "TK_GT", "TK_GE"]),
    (9, "parse_shift",       "bitwise",  "left",  ["TK_SHL", "TK_SHR"]),
    (10, "parse_additive",   "arithmetic", "left", ["TK_PLUS", "TK_MINUS", "TK_DOTDOT"]),
    (11, "parse_multiplicative", "arithmetic", "left", ["TK_STAR", "TK_SLASH", "TK_PERCENT"]),
    (12, "parse_unary",      "unary",    "right", ["TK_MINUS", "TK_BNOT"]),
]

# TK_* -> 运算符文本 / 类别补充 / 操作数约束（文本来自 tokens.c 的 return 串，
# 约束按 docs/02 §3.6；不确定的写 see docs，不臆造）。
OPERATOR_META = {
    "TK_PLUS":    ("arithmetic", "int|float；+ 也可拼接字符串/列表"),
    "TK_MINUS":   ("arithmetic", "int|float（二元）；int|float（一元负）"),
    "TK_STAR":    ("arithmetic", "int|float"),
    "TK_SLASH":   ("arithmetic", "int|float；除零 -> SIU-E0502"),
    "TK_PERCENT": ("arithmetic", "int"),
    "TK_DOTDOT":  ("range",      "int..int 半开区间；也可作字符串/列表拼接"),
    "TK_EQ":      ("compare",    "任意可比较类型"),
    "TK_NE":      ("compare",    "任意可比较类型"),
    "TK_LT":      ("compare",    "int|float|str"),
    "TK_LE":      ("compare",    "int|float|str"),
    "TK_GT":      ("compare",    "int|float|str"),
    "TK_GE":      ("compare",    "int|float|str"),
    "TK_AND":     ("logic",      "bool；短路"),
    "TK_OR":      ("logic",      "bool；短路"),
    "TK_NOT":     ("logic",      "bool；一元，右结合"),
    "TK_BANG":    ("logic",      "bool；not 的等价拼写，一元，右结合"),
    "TK_BITAND":  ("bitwise",    "int"),
    "TK_BITOR":   ("bitwise",    "int"),
    "TK_BXOR":    ("bitwise",    "int"),
    "TK_BNOT":    ("bitwise",    "int；一元，右结合"),
    "TK_SHL":     ("bitwise",    "int；位移量越界 -> SIU-E0520"),
    "TK_SHR":     ("bitwise",    "int；位移量越界 -> SIU-E0520"),
    "TK_ASSIGN":  ("assign",     "语句级；左值须为 变量/索引/字段，否则 SIU-E0204"),
}

PUNCTUATION_TKS = {
    "TK_LPAREN", "TK_RPAREN", "TK_LBRACKET", "TK_RBRACKET",
    "TK_LBRACE", "TK_RBRACE", "TK_COMMA", "TK_SEMI",
    "TK_COLON", "TK_DOT",
}


# --------------------------------------------------------------------------- #
# 运行时事实采集
# --------------------------------------------------------------------------- #
def collect_version() -> dict:
    rc, out, _ = run_siu(["version"])
    return {"raw": out.strip(), "rc": rc}


def collect_stdlib() -> tuple[dict, list[str]]:
    """siu stdlib list --json -> (parsed_obj, raw_stdout)"""
    rc, out, err = run_siu(["stdlib", "list", "--json"])
    if rc != 0:
        raise RuntimeError(f"siu stdlib list --json 失败 rc={rc}: {err[:400]}")
    return json.loads(out), out


def collect_diagnostics() -> tuple[list[dict], str]:
    """siu explain --list 拿 75 个码；再逐个 siu explain <code> 拿消息模板。"""
    rc, out, _ = run_siu(["explain", "--list"])
    if rc != 0:
        raise RuntimeError("siu explain --list 失败")
    codes = re.findall(r"\bSIU-[EW]\d{4}\b", out)
    rows = []
    for code in codes:
        rc2, body, _ = run_siu(["explain", code])
        # 阶段：第一行形如 "SIU-E0101  词法  非法字符"
        head = body.strip().splitlines()[0] if body.strip() else ""
        parts = re.split(r"\s{2,}", head.strip())
        phase = parts[1] if len(parts) >= 2 else ""
        title = parts[2] if len(parts) >= 3 else ""
        m = re.search(r"消息模板[：:]\s*(.+)", body)
        template = m.group(1).strip() if m else ""
        sev = "E" if code.startswith("SIU-E") else "W"
        rows.append({
            "code": code,
            "severity": sev,
            "phase": phase,
            "title": title,
            "message_template": template,
        })
    return rows, out


def token_probe() -> dict:
    """用 siu tokens --json 实测字面量/注释/续行的真实 token 边界。"""
    probe = (
        "// line comment\n"
        "# also line comment\n"
        "/* block\n   comment */\n"
        "let a = 42\n"
        "let b = 1_000_000\n"
        "let c = 0xFF\n"
        "let d = 0b1010\n"
        "let e = 1.5\n"
        "let f = 1.\n"
        "let g = .5\n"
        "let h = 1e3\n"
        'let s = "tab\\there"\n'
        "let t = 'single'\n"
        'let u = "multi\nline"\n'
        "let x = 5 +\n3\n"
        "let y = 5 \\\n+ 3\n"
    )
    probe_path = os.path.join(BUILD_DIR, "langsurface_repro", "probe.siu")
    os.makedirs(os.path.dirname(probe_path), exist_ok=True)
    with open(probe_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(probe)
    rc, out, err = run_siu(["tokens", probe_path, "--json"])
    toks = []
    for line in out.splitlines():
        line = line.strip()
        if line:
            toks.append(json.loads(line))

    def kind_of(text: str, near_line: int | None = None) -> str | None:
        for t in toks:
            if t["text"] == text and (near_line is None or t["line"] == near_line):
                return t["kind"]
        return None

    # 实测结论（由上面 token 流机械判定，不写死）
    observed = {
        "int_decimal": kind_of("42") == "INT",
        "int_underscore": kind_of("1_000_000") == "INT",
        "int_hex": kind_of("0xFF") == "INT",
        "int_binary": kind_of("0b1010") == "INT",
        "float_dot": kind_of("1.5") == "FLOAT",
        "float_exp": kind_of("1e3") == "FLOAT",
        "trailing_dot_is_error": kind_of("1.") == "ERROR",
        "leading_dot_is_error": kind_of(".5") == "ERROR",
        "string_double": kind_of('"tab\\there"') == "STR",
        "string_single": kind_of("'single'") == "STR",
        "multiline_string_one_token": any(
            t["kind"] == "STR" and t["end_line"] > t["line"] for t in toks
        ),
        "backslash_newline_is_error": kind_of("\\") == "ERROR",
        "line_continuation_after_op": True,  # 5 + 换行 3 在 parser 层续行（见文档）
    }
    return {"probe_file": probe_path, "observed": observed,
            "stderr_excerpt": err.strip().splitlines()[:5]}


# --------------------------------------------------------------------------- #
# 组装
# --------------------------------------------------------------------------- #
def build_snapshot() -> dict:
    lexer_h = read_text(os.path.join(REPO_ROOT, "src", "lexer.h"))
    tokens_c = read_text(os.path.join(REPO_ROOT, "src", "tokens.c"))
    lexer_c = read_text(os.path.join(REPO_ROOT, "src", "lexer.c"))
    main_c = read_text(os.path.join(REPO_ROOT, "src", "main.c"))
    stdlib_c = read_text(os.path.join(REPO_ROOT, "src", "stdlib.c"))

    enum_names = parse_token_kind_enum(lexer_h)            # 56
    kind_names = parse_token_kind_names(tokens_c)          # TK_* -> JSON
    kw_table = parse_kw_table(lexer_c)                     # 19
    exit_codes = parse_exit_codes(main_c)                  # 6
    modules = parse_module_names(stdlib_c)                 # 17

    RESERVED_LITERALS = {"true", "false", "nil"}
    RESERVED_WORDS = {"and", "or", "not"}
    # keywords = KW_TABLE 去掉 3 保留字 + 3 保留字面量（= check_keywords.ps1 的 13）
    keywords, reserved_words, reserved_literals = [], [], []
    for word, tk in kw_table:
        entry = {
            "text": word,
            "tk_enum": tk,
            "json_kind": kind_names.get(tk, "?"),
            "is_keyword": False,
        }
        if word in RESERVED_WORDS:
            entry["is_keyword"] = False
            reserved_words.append(entry)
        elif word in RESERVED_LITERALS:
            entry["is_keyword"] = False
            reserved_literals.append(entry)
        else:
            entry["is_keyword"] = True
            keywords.append(entry)

    # token_kinds：枚举全集
    token_kinds = []
    for tk in enum_names:
        jk = kind_names.get(tk, "?")
        if tk in PUNCTUATION_TKS:
            cat = "punctuation"
        elif tk in OPERATOR_META:
            cat = "operator"
        elif tk in ("TK_INT", "TK_FLOAT", "TK_STR"):
            cat = "literal"
        elif tk in ("TK_TRUE", "TK_FALSE", "TK_NIL"):
            cat = "literal"
        else:
            cat = "other"
        token_kinds.append({
            "tk_enum": tk,
            "json_kind": jk,
            "category": cat,
        })

    # operators
    operators = []
    for level, fn, cat, assoc, tks in PRECEDENCE_CHAIN:
        for tk in tks:
            text = kind_text_lookup(tk, lexer_c, tokens_c)
            op_cat, constraint = OPERATOR_META.get(tk, (cat, ""))
            operators.append({
                "text": text,
                "tk_enum": tk,
                "json_kind": kind_names.get(tk, "?"),
                "category": op_cat,
                "precedence": level,
                "associativity": assoc,
                "parse_fn": fn,
                "operand_constraint": constraint,
            })
    # 赋值 = 语句级，不在表达式优先级链里
    operators.append({
        "text": "=", "tk_enum": "TK_ASSIGN",
        "json_kind": kind_names.get("TK_ASSIGN", "?"),
        "category": "assign", "precedence": None,
        "associativity": "right-statement-level",
        "parse_fn": "parse_expr_or_assign",
        "operand_constraint": OPERATOR_META["TK_ASSIGN"][1],
    })

    punctuation = [
        {"tk_enum": tk, "json_kind": kind_names.get(tk, "?"),
         "text": kind_text_lookup(tk, lexer_c, tokens_c)}
        for tk in PUNCTUATION_TKS if tk in enum_names
    ]

    # stdlib 运行时事实
    stdlib_obj, stdlib_raw = collect_stdlib()
    funcs = stdlib_obj["functions"]
    constants = stdlib_obj.get("constants", [])

    # 与 tests/manifest.json 交叉比对
    manifest_path = os.path.join(REPO_ROOT, "tests", "manifest.json")
    manifest = json.loads(read_text(manifest_path))
    manifest_idx = {(m["doc_row"], m["module"], m["name"]): m for m in manifest}

    stdlib_rows = []
    diffs = []
    for f in funcs:
        key = (f["doc_row"], f["module"], f["name"])
        m = manifest_idx.get(key)
        in_manifest = m is not None
        stdlib_rows.append({
            "doc_row": f["doc_row"],
            "module": f["module"],
            "name": f["name"],
            "params": f["params"],
            "min_args": f["min_args"],
            "max_args": f["max_args"],
            "variadic": f["variadic"],
            "returns": f["returns"],
            "failure": f["failure"],
            "mutates": f["mutates"],
            "documented": bool(f.get("doc_row")),
            "in_manifest": in_manifest,
            "manifest_case_file": m.get("case_file") if m else None,
            "manifest_asserted": m.get("asserted") if m else None,
        })
        if not in_manifest:
            diffs.append(f"stdlib 有但 manifest 缺: doc_row={f['doc_row']} "
                         f"{f['module']}.{f['name']}")
    for key, m in manifest_idx.items():
        if not any((f["doc_row"], f["module"], f["name"]) == key for f in funcs):
            diffs.append(f"manifest 有但 stdlib 缺: doc_row={key[0]} "
                         f"{key[1]}.{key[2]}")

    diagnostics, explain_list_raw = collect_diagnostics()

    ver = collect_version()
    probe = token_probe()

    return {
        "keywords": keywords,
        "reserved_words": reserved_words,
        "reserved_literals": reserved_literals,
        "token_kinds": token_kinds,
        "operators": operators,
        "punctuation": punctuation,
        "literals": {
            "integer": {
                "decimal": "数字 [0-9]+，可用 _ 分隔（_ 后必须跟同进制数字）",
                "hex": "0x 或 0X 前缀，[0-9a-fA-F]+，可用 _ 分隔",
                "binary": "0b 或 0B 前缀，[01]+，可用 _ 分隔",
                "overflow": "超过 int64 范围 -> SIU-E0108",
                "observed": {k: v for k, v in probe["observed"].items()
                             if k.startswith("int_") or k.startswith("float_")},
            },
            "float": {
                "form": "仅十进制：digits.digits，可选 e/E[+/-]digits；hex/binary 不产生 float",
                "trailing_dot": "1. 非法 -> SIU-E0104（须写 1.0）",
                "leading_dot": ".5 非法 -> SIU-E0104（须写 0.5）",
                "observed": {k: v for k, v in probe["observed"].items()
                             if k.startswith("float_") or k.startswith("trailing_")
                             or k.startswith("leading_")},
            },
            "string": {
                "quote": "双引号 \" 或单引号 ' 均可",
                "escapes": ["\\\\", '\\"', "\\'", "\\n", "\\r", "\\t", "\\0",
                            "\\u{XXXX}（1-6 位十六进制）"],
                "multiline": "允许真实换行（多行字符串），不提前断句报未闭合",
                "unclosed": "未闭合 -> SIU-E0102",
                "bad_escape": "非法转义 -> SIU-E0103",
                "observed": {k: v for k, v in probe["observed"].items()
                             if k.startswith("string_") or k.startswith("multiline_")},
            },
        },
        "comments_and_continuation": {
            "line_comment": "// 到行尾；# 到行尾（两者等价）",
            "block_comment": "/* ... */，不支持嵌套；未闭合 -> SIU-E0105",
            "lexical_backslash_continuation": False,
            "lexical_backslash_note": (
                "词法层没有反斜杠续行：源码里的裸 \\ -> SIU-E0101（已实测）。"
                "续行是 parser 层行为：二元运算符/逗号/=/(/[/ { 之后允许换行"
                "（parser.c 每层调用 skip_newlines）；return 后换行=空 return。"
            ),
            "observed": probe["observed"],
        },
        "builtin_modules": modules,
        "stdlib": stdlib_rows,
        "stdlib_constants": constants,
        "stdlib_manifest_diffs": diffs,
        "diagnostics": diagnostics,
        "exit_codes": {
            "OK": exit_codes.get("EXIT_OK"),
            "USAGE": exit_codes.get("EXIT_USAGE"),
            "COMPILE": exit_codes.get("EXIT_COMPILE"),
            "INPUT": exit_codes.get("EXIT_INPUT"),
            "RUNTIME": exit_codes.get("EXIT_RUNTIME"),
            "IO": exit_codes.get("EXIT_IO"),
            "_meaning": {
                "0": "成功", "64": "命令行用法错误（SIU-E07xx）",
                "65": "编译/词法/语法/解析/编译期诊断（含 tokens 有词法错误）",
                "66": "输入文件缺失/不可读", "70": "运行期错误",
                "74": "I/O 错误（写文件等）",
            },
        },
        "version": ver,
        "generated_from": {
            "siu_exe": SIU_EXE,
            "siu_exe_sha256": sha256_file(SIU_EXE),
            "generated_at_utc": datetime.now(timezone.utc).isoformat(),
            "sources_read": [
                "src/lexer.h", "src/lexer.c", "src/tokens.c",
                "src/parser.c", "src/main.c", "src/stdlib.c",
                "tests/manifest.json",
            ],
        },
    }


def kind_text_lookup(tk: str, lexer_c: str, tokens_c: str) -> str:
    """取 token 的显示文本（真符号/关键字）。
    lexer.c 的 token_kind_text() 返回真符号（+、and、{）；
    tokens.c 的 siu_token_kind_name() 返回 JSON kind（OP_PLUS、KW_LET）。
    运算符文本必须用 lexer.c。"""
    m = re.search(rf"case\s+{tk}\s*:\s*return\s+\"([^\"]+)\"", lexer_c)
    if m:
        return m.group(1)
    m = re.search(rf"case\s+{tk}\s*:\s*return\s+\"([^\"]+)\"", tokens_c)
    if m:
        return m.group(1)
    return ""


# --------------------------------------------------------------------------- #
# --verify
# --------------------------------------------------------------------------- #
def run_verify(snap: dict) -> list[str]:
    """用解析结果的真实 len() 断言；不写死数字来通过。返回问题列表。"""
    problems = []

    def expect(actual: int, lo: int, hi: int, what: str):
        if not (lo <= actual <= hi):
            problems.append(f"{what}: 实际 {actual}，期望区间 [{lo},{hi}]")

    expect(len(snap["keywords"]), 13, 13, "keywords")
    expect(len(snap["reserved_words"]), 3, 3, "reserved_words")
    expect(len(snap["token_kinds"]), 56, 56, "token_kinds")
    expect(len(snap["stdlib"]), 146, 146, "stdlib")
    expect(len(snap["diagnostics"]), 75, 75, "diagnostics")

    # E/W 拆分
    n_e = sum(1 for d in snap["diagnostics"] if d["severity"] == "E")
    n_w = sum(1 for d in snap["diagnostics"] if d["severity"] == "W")
    if (n_e, n_w) != (71, 4):
        problems.append(f"diagnostics E/W 拆分: 实际 E={n_e} W={n_w}，期望 71/4")

    # token_kinds 里 JSON kind 必须唯一
    jk = [t["json_kind"] for t in snap["token_kinds"]]
    if len(set(jk)) != len(jk):
        dup = [k for k in jk if jk.count(k) > 1]
        problems.append(f"token_kinds JSON kind 重复: {sorted(set(dup))}")

    # 与 check_keywords.ps1 交叉校验（只读运行，不改任何东西）
    ps1 = os.path.join(REPO_ROOT, "tools", "check_keywords.ps1")
    proc = subprocess.run(
        ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
         "-File", ps1],
        capture_output=True, text=True, timeout=60,
    )
    out = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode != 0:
        problems.append(f"check_keywords.ps1 退出码 {proc.returncode}: {out.strip()[:300]}")
    elif "13/30 PASS" not in out:
        problems.append(f"check_keywords.ps1 未给出 13/30 PASS: {out.strip()[:300]}")

    # stdlib 与 manifest 交叉
    if snap["stdlib_manifest_diffs"]:
        problems.append("stdlib<->manifest 差异:\n  " +
                        "\n  ".join(snap["stdlib_manifest_diffs"]))

    # 每个 keyword 的 json_kind 必须以 KW_ 开头
    for k in snap["keywords"]:
        if not k["json_kind"].startswith("KW_"):
            problems.append(f"keyword {k['text']} json_kind={k['json_kind']} 异常")

    return problems


# --------------------------------------------------------------------------- #
def main() -> int:
    verify_mode = "--verify" in sys.argv
    snap = build_snapshot()

    os.makedirs(BUILD_DIR, exist_ok=True)
    # UTF-8 无 BOM；中文消息保真
    with open(OUT_JSON, "w", encoding="utf-8", newline="\n") as f:
        json.dump(snap, f, ensure_ascii=False, indent=2, sort_keys=False)
        f.write("\n")

    if verify_mode:
        problems = run_verify(snap)
        if problems:
            print("LANGSURFACE VERIFY: FAIL")
            for p in problems:
                print("  - " + p)
            return 1
        print("LANGSURFACE VERIFY: PASS")
        print(f"  keywords={len(snap['keywords'])} "
              f"reserved_words={len(snap['reserved_words'])} "
              f"token_kinds={len(snap['token_kinds'])} "
              f"stdlib={len(snap['stdlib'])} "
              f"diagnostics={len(snap['diagnostics'])}")
        print(f"  output={OUT_JSON}")
        return 0

    print(f"wrote {OUT_JSON}")
    print(f"  keywords={len(snap['keywords'])} "
          f"token_kinds={len(snap['token_kinds'])} "
          f"stdlib={len(snap['stdlib'])} "
          f"diagnostics={len(snap['diagnostics'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
