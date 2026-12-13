# 03 — Grammar Rules

> **Siu is experimental.** This is a test build. The rules below are the ones the 0.2.0 compiler actually enforces — they are checked against the acceptance suite, not aspirational — but they are allowed to change in the next release.

This page is the contract. Where [02-syntax.md](02-syntax.md) shows you what code looks like, this page states what the compiler accepts, what it rejects, and what a running program will do.

Two general principles hold everywhere:

- **No undefined behavior.** Every input either produces a defined result or a defined diagnostic. There is no "implementation-defined" category and no case where the answer is "whatever the machine does."
- **No silent coercion.** If two operands do not belong together, that is an error with a suggested fix, not a conversion performed behind your back.

## 1. Grammar

```ebnf
program     = { statement } EOF ;
block       = "{" { statement } "}" ;

statement   = letStmt | fnDecl | ifStmt | whileStmt | forStmt
            | returnStmt | breakStmt | continueStmt
            | importStmt | exportStmt | assignStmt | exprStmt | blockStmt ;

letStmt     = "let" IDENT "=" expr ;
fnDecl      = [ "export" ] "fn" IDENT "(" [ params ] ")" block ;
params      = IDENT { "," IDENT } ;
ifStmt      = "if" expr block [ "else" ( ifStmt | block ) ] ;
whileStmt   = "while" expr block ;
forStmt     = "for" IDENT "in" expr block ;
returnStmt  = "return" [ expr ] ;
breakStmt   = "break" ;
continueStmt= "continue" ;
importStmt  = "import" ( STRING [ "as" IDENT ] | IDENT [ "as" IDENT ] ) ;
exportStmt  = "export" ( fnDecl | letStmt ) ;
assignStmt  = assignTarget "=" expr ;
assignTarget= IDENT | postfix "[" expr "]" | postfix "." IDENT ;
exprStmt    = expr ;
blockStmt   = block ;

expr        = orExpr ;
orExpr      = andExpr { "or" andExpr } ;
andExpr     = bitorExpr { "and" bitorExpr } ;
bitorExpr   = bitxorExpr { "|" bitxorExpr } ;
bitxorExpr  = bitandExpr { "^" bitandExpr } ;
bitandExpr  = notExpr { "&" notExpr } ;
notExpr     = ( "not" | "!" ) notExpr | equality ;
equality    = comparison { ( "==" | "!=" ) comparison } ;
comparison  = shiftExpr { ( "<" | "<=" | ">" | ">=" ) shiftExpr } ;
shiftExpr   = additive { ( "<<" | ">>" ) additive } ;
additive    = multiplicative { ( "+" | "-" | ".." ) multiplicative } ;
multiplicative = unary { ( "*" | "/" | "%" ) unary } ;
unary       = ( "-" | "~" ) unary | postfix ;
postfix     = primary { callSuffix | indexSuffix | fieldSuffix } ;
callSuffix  = "(" [ args ] ")" ;
args        = expr { "," expr } ;
indexSuffix = "[" expr "]" ;
fieldSuffix = "." IDENT ;
primary     = NUMBER | STRING | "true" | "false" | "nil" | IDENT
            | "(" expr ")" | listLit | mapLit | fnExpr ;
listLit     = "[" [ expr { "," expr } [ "," ] ] "]" ;
mapLit      = "{" [ mapEntry { "," mapEntry } [ "," ] ] "}" ;
mapEntry    = ( STRING | IDENT ) ":" expr ;
fnExpr      = "fn" "(" [ params ] ")" block ;
```

Deliberately absent: comma expressions, ternary `?:`, `++`/`--`, `lambda`, unary `+`, integer division `//`, string interpolation.

`fn NAME(...)` is a statement, not an expression. A function value is written `fn (...) { ... }`. A bare block is not a value either — writing `let f = { ... }` is `SIU-E0211`, because the fix is one keystroke away and guessing intent is worse than refusing.

Keyword budget: 13 keywords (`let fn if else while for in return break continue import export as`) plus 6 reserved words that are literals and operators rather than keywords (`true false nil and or not`) — 19 reserved tokens in the lexer. The budget for new keywords is 30, and the design holds at 13. Anything new arrives as an operator or a library function. Bitwise operators, `fs.write_bytes`, and `str.ord` all landed without adding a keyword.

Using a reserved word as an identifier is `SIU-E0207`.

## 2. Precedence and associativity

Low to high:

| Level | Operators | Associativity |
| --- | --- | --- |
| 1 | `or` | left |
| 2 | `and` | left |
| 3 | `\|` | left |
| 4 | `^` | left |
| 5 | `&` | left |
| 6 | `not` `!` | right (prefix) |
| 7 | `==` `!=` | left |
| 8 | `<` `<=` `>` `>=` | left |
| 9 | `<<` `>>` | left |
| 10 | `+` `-` `..` | left |
| 11 | `*` `/` `%` | left |
| 12 | unary `-` `~` | right (prefix) |
| 13 | postfix: call `()`, index `[]`, field `.` | left |

This is C's family of habits with one difference worth flagging: `&`, `^`, `|` sit **above** `==`, not below it. So `a & b == c` parses as `(a & b) == c`, which is usually what you meant.

## 3. Type rules per operator

### Arithmetic

| Expression | Requires | Result |
| --- | --- | --- |
| `a + b`, `a - b`, `a * b`, `a % b` | both int, or both float | same as operands |
| `a / b` | both int, or both float | **always float** |
| `-a` | int or float | same as operand |
| `a .. b` | both str | str |

- Mixing int and float is `SIU-E0501`, with `float(x)` in the help.
- Division by zero is `SIU-E0502`, including `x % 0`. It does not produce `inf` or `NaN`.
- Integer overflow is `SIU-E0511`. It does not wrap.
- `..` does not convert. For strings, use `str(x)`.

### Comparison and equality

`==` and `!=` accept anything:

- `1 == 1.0` is `true`.
- `nil == nil` is `true`.
- Lists and maps compare deeply: element-by-element for lists (order matters), key set plus values for maps.
- Different, non-numeric types compare as `false` rather than erroring. So `1 == "1"` is `false`, quietly.

`<`, `<=`, `>`, `>=` are narrower: int against int, float against float, str against str (Unicode code point order). Anything else is `SIU-E0501`.

### Logic

`and`, `or`, `not`, `!` require `bool` on every operand and produce `bool`. They short-circuit.

They do not return operands — no `x or default` idiom. This is on purpose: a value that is sometimes a bool and sometimes the left operand's type makes every downstream check harder.

### Bitwise

`&`, `|`, `^`, `~`, `<<`, `>>` require **int** operands. Anything else is `SIU-E0501`, with an `int(x)` hint.

All are interpreted as 64-bit two's complement, and every input has a defined result:

- `~a` equals `-a - 1`.
- `a << n` shifts the value as unsigned 64-bit and truncates back to int64. Bits shifted past the top are **discarded silently** — defined, not an error.
- `a >> n` is an **arithmetic** shift: for negative values it is equivalent to `floor(a / 2^n)`.
- `n` must be an int with `0 <= n <= 63`. Outside that range is `SIU-E0520`, at runtime, exit code 70.

Bit operations are **never constant-folded**, even with literal operands. `let x = 1 << 64` still emits code and still fails at runtime with `SIU-E0520`. The alternative would give two semantics for the same expression depending on where it appears.

## 4. Values and indexing

| Type | Constructed by | Behavior |
| --- | --- | --- |
| `nil` | `nil` | the only empty value |
| `bool` | `true`, `false` | the only thing allowed in a condition |
| `int` | `42`, `0xFF` | signed 64-bit |
| `float` | `3.14` | IEEE-754 double |
| `str` | `"a"` | immutable, indexed by code point |
| `list` | `[1, 2]` | mutable, 0-based |
| `map` | `{a: 1}` | keys are str only, insertion order preserved |
| `fn` | `fn (x) { }` | first-class closure, captures by reference |
| `module` | `import` | read-only namespace |

Indexing rules:

- `list[i]`: `i` must be int. Out of range is `SIU-E0503`, and the message includes the valid range.
- `map[k]`: `k` must be str. A missing key is `SIU-E0504`, with a suggestion of the nearest existing key. It is not `nil`.
- `m.field` is exactly `m["field"]` for maps.
- `module.name` that was not exported is a **compile-time** `SIU-E0310`, and the help lists the names that do exist.
- Field access on `nil` is `SIU-E0514`.
- Assigning into a string index (`s[0] = "x"`) is `SIU-E0512`.

## 5. Scope

- Lexical, block-scoped. `{ }` opens a scope.
- `let` twice in one scope is `SIU-E0302`. Shadowing an outer scope is legal, with warning `W0303`.
- The assignment target must already be declared at compile time; otherwise `SIU-E0301` names the closest match.
- The 12 built-in function names are reserved and cannot be rebound.
- Statements after a `return` in the same block warn `W0302` (unreachable code). The code still compiles; the warning exists because the dead branch is usually a mistake.
- Top-level `fn` declarations are collected in a first pass, then bodies are checked. Order does not matter, mutual recursion works, and calling a function declared further down the file is fine. Block-level `let` gets no such hoisting and must be declared before use.

### Closures

Closures capture the variable, not the value — Lua upvalue semantics. An inner function that assigns to an outer `let` changes it for everyone holding that variable.

Loop variables are re-bound each iteration. If a closure captures the loop variable, each iteration gets its own cell, so:

```siu
let fs = []
for i in range(3) {
    fs = list.concat(fs, [fn () { return i }])
}
// fs[0]() -> 0, fs[1]() -> 1, fs[2]() -> 2
```

A loop variable that no closure captures is not boxed, so the common case costs nothing.

## 6. Modules

- `import "path/file.siu"` resolves relative to the importing file and requires the `.siu` suffix (`SIU-E0306` otherwise, with a corrected path in the help).
- `import math` resolves only against the built-in whitelist: `math str list map io fs path json time rand env hash re os fmt test diag`.
- Binding name without `as` is the file stem. An illegal or colliding stem is an error that demands an explicit `as`.
- Only `export fn` / `export let` leave the module. `export` at non-top-level is `SIU-E0311`.
- Module bodies execute once; the namespace object is one instance, comparable with `==`.
- Import cycles are `SIU-E0307` and the report prints the full loop (`a.siu → b.siu → a.siu`).

## 7. Evaluation order

Fixed, and not something the optimizer is allowed to change under you:

1. Binary operators evaluate left operand, then right.
2. Call arguments evaluate left to right.
3. List and map literals evaluate element by element. Map literals evaluate right to left, which is why the stored order surprises people.
4. `and`/`or` short-circuit: when the left side decides the result, the right side is not evaluated. Side effects verify this.
5. Map iteration is insertion order; removing and re-adding a key moves it to the end.

## 8. Failure model

There is exactly one way to fail: raise a diagnostic that propagates up the call stack. Uncaught, it prints a full report including the stack and exits with code 70.

**There is no `try`/`catch`.** The keyword budget does not contain one, and adding exception syntax to a 13-keyword language is a large change for a small need. Instead, operations that can fail reasonably return a status object:

```siu
let r = os.run("cmd /c exit 3")
if r.ok {
    println(r.stdout)
} else {
    println("code=" .. str(r.code))
}
```

Status objects have fixed fields: `ok` (bool), `code` (int), `error` (str), plus whatever the function documents. Returning `nil` to mean failure is not allowed anywhere in the standard library.

Explicit failure:

- `error(msg)` raises `SIU-E0509` at the call site. A non-str message is `SIU-E0515`.
- `assert(cond, msg?)` raises `SIU-E0508` when the condition is false; a non-bool condition is `SIU-E0510`. The report includes the optional message and the source text of the expression.
- `os.exit(n)` ends the process with `n` (int, 0–255), printing nothing extra.

## 9. Exit codes and diagnostic codes

| Exit | Meaning |
| --- | --- |
| `0` | success |
| `65` | compile error |
| `70` | runtime error |

Codes are grouped by area: `E01xx` lexer, `E02xx` parser, `E03xx` name resolution, `E04xx` modules and calls, `E05xx` types, `E06xx` codegen, `E07xx` CLI and I/O. `siu -explain SIU-E0501` prints the entry for a code; `siu -explain --list` prints them all.

Every diagnostic carries a code, a file, a line, a column, an optional primary and secondary span, and a help line. A note about which the project is strict: **a help line is not allowed to suggest a fix that would fail the same way.** The suggestion for `count + " items"` is `str(count) .. " items"`, not `str(count) + " items"`.

## 10. Limits

Fixed and documented, not adjusted per run:

| Limit | Value |
| --- | --- |
| Call depth | 1000 |
| Locals per frame | 65535 |
| Source file size | 64 MB |
| JSON nesting depth | 200 |
| Identifier length | 255 |

Next: [04-usage.md](04-usage.md).
