# 02 — Syntax

> **Siu is experimental.** This is a test build. Everything on this page compiles and runs in 0.2.1, but nothing on this page is a promise about 0.3.0.

This page is about *how you write things*. The rules that decide what is legal — precedence, type requirements, scoping — are in [03-grammar-rules.md](03-grammar-rules.md).

## Comments

```siu
// line comment
# line comment, Lua style
/* block comment, does not nest */
```

An unterminated block comment is `SIU-E0105`.

## Names

`[A-Za-z_][A-Za-z0-9_]*`, case sensitive, up to 255 characters. ASCII only — `let 数量 = 1` is `SIU-E0101`, not a Unicode identifier.

## Variables

`let` declares. Values are dynamic, so there is no type to write down.

```siu
let n = 42
let r = 2.5
let s = "text"
let ok = true
let nothing = nil
```

Assignment updates an already-declared name. No `let`, no redeclaration:

```siu
let n = 1
n = n + 1        // legal
let n = 2        // SIU-E0302, already declared in this scope
```

Shadowing in a nested block is allowed but warns (`W0303`):

```siu
let x = 1
{
    let x = 2    // shadows the outer x, warning W0303
    println(str(x))
}
```

Redeclaring a built-in function name (`println`, `len`, …) is `SIU-E0302`.

## Numbers

```siu
let a = 42
let b = 1_000_000     // underscores are ignored
let c = 0xFF          // hex
let d = 0b1010        // binary
let e = 3.14
let f = 1e9
let g = 2.5E-3
```

- Integers are signed 64-bit. Overflow at compile time is `SIU-E0108`; overflow at runtime is `SIU-E0511` and does not wrap.
- Floats are IEEE-754 doubles.
- Leading zeros are allowed: `007` is decimal 7.
- `1.` and `.5` are rejected (`SIU-E0104`) with a suggestion of `1.0` / `0.5`.
- `123abc` is rejected (`SIU-E0104`): a number cannot be glued to a name.

## Strings

Double and single quotes mean the same thing and both support escapes.

```siu
let a = "double"
let b = 'single'
let c = "tab\there, quote\"there"
let d = "two\nlines"
let e = "\u{4F60}"       // U+4F60
```

Escapes: `\\ \" \' \n \r \t \0 \u{XXXX}`. Anything else is `SIU-E0103`, and the message lists the legal set.

Strings may span lines directly — a real newline inside the quotes is allowed, and line numbers keep counting. There is no interpolation: `"$name"` is the five literal characters `$`, `n`, `a`, `m`, `e`. Build strings with `..` or `str()`.

Concatenation is `..`, never `+`:

```siu
let n = 3
println("count = " .. str(n))
```

`"count = " .. n` is `SIU-E0501` with the help text `str(n) .. " ..."`. Strings index by Unicode code point, and `len(s)` counts code points, not bytes.

```siu
let s = "abc"
println(s[1])            // b
println(str(len(s)))     // 3
```

Strings are immutable. `s[0] = "x"` is `SIU-E0512`.

## Lists

```siu
let xs = [3, 1, 2]
let mixed = [1, "two", 3.0, nil]    // heterogeneous is allowed
let empty = []
let args = [1, 2,]                  // trailing comma is fine
```

Zero-based, mutable, indexed by int. Out of range is `SIU-E0503` and the message states the valid range.

```siu
import list

let xs = [3, 1, 2, 1]
xs[0] = 9
println(str(list.sort(xs)))       // [1, 1, 2, 9]
println(str(list.unique(xs)))     // [9, 1, 2]  -- first occurrence kept
println(str(list.map(xs, fn (v) { return v * 2 })))
```

## Maps

Keys are strings only. Bare keys in a literal are string keys.

```siu
let m = {name: "siu", ver: 1, "quoted key": true}
let empty = {}
```

```siu
import map

let m = {name: "siu", ver: 1}
println(str(map.keys(m)))          // ["ver", "name"]
println(str(m.name))               // siu      -- m.name is m["name"]
m.name = "Siu"                     // assignment through a field is allowed
println(str(map.has(m, "ver")))    // true
```

Two things about maps that will bite you if you assume otherwise:

- **Iteration order is insertion order.** Literals are built right to left, so `{name: "siu", ver: 1}` stores `ver` first and `map.keys` prints `ver` before `name`.
- **A missing key is an error, not `nil`.** `m["nope"]` is `SIU-E0504`, and the message suggests the closest existing key. Test with `map.has` first.

## Conditions

```siu
let score = 82

if score >= 90 {
    println("A")
} else if score >= 80 {
    println("B")
} else {
    println("C")
}
```

The condition must be a `bool`, and nothing else is converted. `if score { }` with an int is `SIU-E0510`: *condition must be bool, got int*. `nil`, `0`, and `""` are not false.

## Loops

```siu
let i = 0
while i < 5 {
    i = i + 1
    if i == 3 { continue }
    if i == 5 { break }
    println(str(i))
}
```

`for ... in` walks a list, a string (by code point), or a map (by key):

```siu
for x in [10, 20, 30] {
    println("x = " .. str(x))
}

for ch in "abc" {
    println("ch = " .. ch)
}

let m = {a: 1, b: 2}
for k in m {
    println("k = " .. k .. " v = " .. str(m[k]))
}
```

`range(n)` and `range(start, stop)` produce lists of ints, which is how you write a counted loop:

```siu
for i in range(3) {
    println(str(i))       // 0 1 2
}
```

`break` and `continue` affect the nearest enclosing loop. Each iteration gets a fresh binding of the loop variable, so closures created inside the loop capture distinct values:

```siu
import list

let fs = []
for i in range(3) {
    fs = list.concat(fs, [fn () { return i }])
}
println(str(fs[0]()))     // 0, not 2
println(str(fs[2]()))     // 2
```

## Functions

```siu
fn add(a, b) {
    return a + b
}

fn greet(name) {
    println("hello, " .. name)
    // no return value -> nil
}

println(str(add(2, 3)))
greet("siu")
```

- Calls pass arguments by value for scalars; lists, maps, and closures are references.
- A function that falls off the end returns `nil`.
- `return` with no expression returns `nil`.
- Top-level functions are collected before bodies are checked, so order does not matter and mutual recursion works:

```siu
fn even(n) {
    if n == 0 { return true }
    return odd(n - 1)
}

fn odd(n) {
    if n == 0 { return false }
    return even(n - 1)
}

println(str(even(10)))
```

That hoisting applies to top-level `fn` only. A `let` inside a block must still be declared before it is used.

### Anonymous functions and closures

There is no separate `lambda` keyword. `fn (...)` in expression position is an anonymous function.

```siu
import list

let double = fn (v) { return v * 2 }
println(str(list.map([1, 2, 3], double)))
```

Closures capture by reference, and they can modify what they capture:

```siu
fn counter() {
    let n = 0
    return fn () {
        n = n + 1
        return n
    }
}

let c = counter()
println(str(c()))     // 1
println(str(c()))     // 2
```

## Statements and line endings

Semicolons are optional, and the rule is fixed rather than guessed:

1. `;` separates statements explicitly.
2. A newline ends the statement.
3. If the line ends with a binary operator, a comma, `=`, `(`, `[`, `{`, or an unclosed bracket, the statement continues on the next line.
4. Two statements on one line require `;`.
5. A line cannot *start* with a binary operator.

```siu
let total = 1 +
            2            // legal: the line ends with an operator

let bad = 1
    + 2                  // SIU-E0210: statement cannot start with an operator
```

Rule 5 exists because the alternative — deciding whether `+ 2` continues the previous statement — is exactly the kind of ambiguity that produces confusing errors two lines later.

## Modules

Import a built-in module by name, or a file by path:

```siu
import math
import str as s
import "lib/util.siu" as u

println(s.trim("  hi  "))
```

Rules worth knowing before you write a multi-file project:

- A file import needs the `.siu` suffix and resolves relative to the importing file.
- Without `as`, the binding name is the file name minus the suffix. If that is not a valid identifier or collides with something already declared, you get an error and must write `as`.
- Only `export fn` and `export let` are visible outside a file. Un-exported top-level `let` is private to that file.
- A module body runs once no matter how many files import it; the module object is a single instance.
- Import cycles are `SIU-E0307`, and the message prints the whole cycle.

```siu
// lib/util.siu
import str as st

export fn shout(s) {
    return st.upper(s) .. "!"
}

export let version = "1"
```

```siu
import "lib/util.siu" as u
println(u.shout("hi"))
```

Built-in modules available: `math` `str` `list` `map` `io` `fs` `path` `json` `time` `rand` `env` `hash` `re` `os` `fmt` `test` `diag`. `import time` works; `import random` is `SIU-E0306` and the error lists the legal names.

## Printing

Twelve globals are always available, no import:

```
print println eprint eprintln len type str int float range assert error
```

`type(x)` returns a string: `"nil"`, `"bool"`, `"int"`, `"float"`, `"str"`, `"list"`, `"map"`, `"fn"`, `"module"`.

```siu
println(type(1))        // int
println(type(1.0))      // float
println(type([1]))      // list
println(str(len("abc")))// 3
```

Next: [03-grammar-rules.md](03-grammar-rules.md) for the formal rules behind all of the above.
