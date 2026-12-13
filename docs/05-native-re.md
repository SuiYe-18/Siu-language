# Native Backend Regular Expressions (re) Specification

> **Status: not implemented. This page is a design spec, not current behavior.**
>
> As of 2026-12-05, the current state of the four `re` functions in `--emit=native`:
> `match` / `find_all` / `replace` report `E0405`; `test` supports only literals, `.`, `^`, `$`, and concatenation;
> all other constructs report `E0515` and `exit 70`.
> An earlier `src/nativegen_re.c` (374,185 B) attempted to implement the spec on this page, but it never entered the build list and
> could not compile on its own; it was deleted on 2026-12-05.
>
> Scope: the `re` module of `--emit=native` (hand-written x86-64 PE backend). The interpreter (VM/bytecode) behavior follows the standard library `mod_re.c`; this page records the **target** behavior, error codes, and known differences.
> Author: `SuiYe_TR`.

## 1. The Four Functions

| Function | Signature | Semantics |
|---|---|---|
| `re.test(pattern, text)` | `(str, str) -> bool` | `true` if the text contains a match, otherwise `false`. |
| `re.match(pattern, text)` | `(str, str) -> map|nil` | First match; `nil` on miss. On match, the map holds the `text` raw substring, `start`/`end` as a **half-open code-point range**, and `groups` as each group's substring (`nil` for groups that did not participate). |
| `re.find_all(pattern, text)` | `(str, str) -> list[map]` | All matches (including zero-width); each item has the same structure as `re.match`. |
| `re.replace(pattern, text, repl)` | `(str, str, str) -> str` | Replace all matches; `repl` expands only `\1..\9`, `$1` is a literal, `\0` has no special meaning, a non-digit after a backslash is kept as-is; a non-participating group expands to an empty string. |

Positions are always **code-point indices**, not byte offsets; `.` matches any code point other than `\n` (including single-code-point emoji).

## 2. Full Supported Grammar (Target Behavior)

| Category | Syntax |
|---|---|
| Literal | UTF-8 code point; escaped literals such as `\. \* \[ \n \t \r` |
| Atom | `.`, `^`, `$`, `[abc]`, `[^abc]`, `[a-z]`, `\d \D \w \W \s \S` |
| Quantifier | `*`, `+`, `?`, `{m}`, `{m,n}`, `{m,}` |
| Composition | `|`, `()` capture groups (up to 9), concatenation |
| Other | Backreferences `\1..\9` |

### 2.1 Instruction Contract (pattern -> prog)

Instructions are fixed 16 bytes, little-endian: `{op:u32, a:u32, b:u32, pad:u32}`.

| op | Name | `a` | `b` | Description |
|---:|---|---|---|---|
| 0 | `CHAR` | code point | 0 | match one code point |
| 1 | `ANY` | 0 | 0 | match any code point other than `\n` |
| 2 | `CLASS` | class index | 0 | match a character class |
| 3 | `BOL` | 0 | 0 | line-start assertion `sp==0` |
| 4 | `EOL` | 0 | 0 | line-end assertion `sp==ncp` |
| 5 | `SAVE` | slot | 0 | record current `sp` into slot |
| 6 | `BACKREF` | group number | 0 | match captured group text |
| 7 | `SPLIT` | left target | right target | push right target first, then take left |
| 8 | `JMP` | target | 0 | unconditional jump |
| 9 | `MATCH` | 0 | 0 | match succeeded |

- The last instruction of prog must be `MATCH`.
- For group `g` (1..9), start slot `2g`, end slot `2g+1`; the slot array holds 20 i32 values, initialized to `-1`; slots 0/1 record the overall match range.
- Quantifier forms: `*`/`+` = `SPLIT + body + loop-back JMP`; bounded `?`/`{m,n}` only insert a skipping `SPLIT`, **with no loop-back JMP**.
- `SPLIT` direction: push right target `b` first, then take left target `a`; backtracking POP returns to the right target.

## 3. Error Codes and Exit Codes

> **Correction (2026-12-01, supersedes the old convention in the table below this section)**: byte-for-byte aligned with the interpreter VM; an invalid / unsupported pattern errors at **runtime** with exit code **70**, and the error code and message are exactly the same as in the VM. **`SIU-E0521` is no longer used, exit code 71 is no longer used, and no compile-time rejection is performed.** The old "intentional deviation" column in the table below is obsolete and kept for historical reference only.

| Stage | Error code | Exit code | Trigger condition |
|---|---|---:|---|
| Runtime (invalid / unsupported pattern) | `SIU-E0515` (original message) | **70** | The construct itself is invalid: `\p \P \b \B`, trailing backslash, quantifier with no object, `{m,n}` missing lower bound / lower bound > 1000 / lower bound > upper bound, backreference to a nonexistent group, missing `)` in a group, missing `]` in a character class, and so on. |

### 3.1 ~~Exit-code differences from the interpreter (VM) (intentional deviation)~~ - Obsolete

The old table specified that the native backend reported runtime re failures as a separate `E0521/71`. That deviation has been cancelled by the correction above: both native and VM use `SIU-E0515` and exit **70**.

## 4. Known Semantic Quirks (Recorded as-is; Do Not "Fix")

1. `.` does not match the newline `\n`; every other code point matches, including single-code-point emoji.
2. **Inside a character class, `\D \W \S` are not negated**: `[\D]` equals `[\d]`, `[\W]` equals `[\w]`, `[\S]` equals `[\s]`; the negation flag is runtime data and is not encoded into instruction `a/b`. At the atom level, `\D \W \S` remain negated classes.
3. Empty pattern: `test` is always `true`; `match` returns `{text:"", start:0, end:0, groups:[]}`.
4. Zero-width advancement lives at the outer level: a VM segment returns only `[start, sp)`; after a zero-width match (`start==sp`), the `sp+1` step and the `replace` behavior ("insert the replacement string, then copy one code point as-is, `sp+1`") are done by the outer functions, not the instruction layer. `find_all("a*","bbb")` yields four zero-width matches at positions 0/1/2/3.
5. `BACKREF`: an uncaptured group (slot `-1`) fails immediately; a capture of length 0 matches the empty string.
6. Backtrack stack: an explicit stack whose elements are `{pc, sp, caps[20]}`, capped at 1024 entries; exceeding it reports an error.

## 5. Rejection List Before the Engine Lands (Current `E0405` / Compile-time Rejection)

Before the backtracking VM and the full compiler land, the following constructs are rejected at compile time on the native side and produce no PE:

- All composite constructs involving groups, alternation, quantifiers, character classes, and backreferences;
- Escape classes `\d \D \w \W \s \S` and escaped literals;
- The code-point compilation path for multi-code-point characters (CJK/emoji) lands together with CHAR code-point decoding.

> Progress comparison: `build/diffharness/STATE.md`; instruction-level truth comparison: `build/re_engine/cases/prog_*.txt` and `trace_*.txt`.
