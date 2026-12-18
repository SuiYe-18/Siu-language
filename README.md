# Siu

A small compiled language for Windows and Linux. One `.siu` file in, one standalone executable out: PE32+ on Windows, ELF64 on Linux, both generated directly from the AST with no linker, SDK, VM, or embedded bytecode.

Version 0.2.1 — SuiYe\_TR



***

## Read this first

**Siu is experimental.** It is a test build, and it is being published as one.

Everything here is real: the compiler compiles, the executables run, the test suite compares output byte for byte. But the surface of the language — keyword set, standard library names, error codes, calling conventions — is still moving. Treat 0.2.1 as a preview of a direction, not as a contract.

Practical advice: write small tools with it. Things you can rewrite in an afternoon if the next release changes something. Don't build anything on Siu that you can't afford to redo.



***

## What it is

Siu is deliberately small. The whole language is 19 keywords and 24 statement/expression forms. The standard library is 189 functions across 21 modules. You can read the grammar in one sitting and keep it in your head afterwards.

That's the point. Plenty of languages are large; this one isn't. It's aimed at the kind of work where you want a real executable at the end of it and you don't want to think about a toolchain, a package manager, or a runtime version.

Dynamic types, no declarations to fight with:



```
let a = 2
let b = 3
let ratio = a / b
println("ratio = " .. str(ratio))
println("1 == 1.0 -> " .. str(1 == 1.0))
```

`..` concatenates. Numbers compare across int and float. Nothing surprising.



***

## Output backends

This is the part worth understanding before anything else, because it's what Siu actually is.

**Bytecode.** `siu main.siu -o main` produces a `.sgi` file, which is a compact bytecode image plus a constant pool. `siu main.sgi` executes it on the VM. This is the default output, and plain `siu main.siu` runs the source through this path. The container is binary all the way down: its sections are LZ-packed and whitened, so entry paths, module names and constants do not show up as readable text and the image is smaller than the JSON it is built from.

**Native PE.** `siu main.siu -o main --pc=nat` produces a Windows PE32+ executable directly. No linker is involved and no SDK is needed. `src/nativegen.c` emits x86-64 opcodes for each operation, then assembles the DOS header, PE headers, `.text`/`.data`/`.idata` sections, and the import table by hand. The import table names only the `msvcrt.dll` and `kernel32.dll` entry points the program actually uses. Both ship with every Windows installation, so nothing has to be installed, copied, or redistributed alongside the binary.

Generated binaries land between about 30 and 52 KB. Most of that is fixed cost: the compiler emits roughly 30 KB of runtime support into every executable before your own code is counted.

gcc is used for exactly one thing: compiling the compiler itself.

There is also `--pc=exe`, which wraps the program in a self-contained image that includes a runtime. Those files are around 350 KB. It exists so that anything the native backend hasn't learned yet still has somewhere to run. It is not the interesting path, and it is not what the test suite measures.

Both native writers take `--oe=0..7`, the backend's own size switch: `--oe=1` drops the runtime
helpers the program never calls (a hello world falls from 36 KB to 12 KB), and 2..7 shrink the
ELF framing until an 8 KB artifact is possible. Default is `--oe=0`, which is byte-for-byte the
old output. Every level is checked to behave exactly like level 0; see `docs/04-usage.md`.

On Linux, `--pc=elf` (or `--pc=nat`) emits x86-64 machine code straight from the AST, then writes the ELF64 header, program headers, dynamic linking tables, GOT and relocations by hand. The result is a real native executable of about 36 KB; it imports only `libc.so.6` and `libm.so.6`. `--pc=elfvm` is that package's Linux counterpart: the runtime ELF with the VM and bytecode appended, about 370 KB, self-contained, and the only Linux output that can run `net`.



***

## Quick start

Windows x64. Run `Siu-0.2.1-win64-setup.exe` and it installs both binaries into `%LOCALAPPDATA%\Siu`,
offering to add that folder to the user PATH (no admin rights); uninstall from Settings → Apps.
The zip `Siu-0.2.1-win64.zip` is the no-installer route (`install.cmd`). Or put `siu.exe` anywhere
on `PATH`, as long as `run-time\exepc_runtime.bin` sits beside it. See `docs/04-usage.md`.

Linux x64 baseline:

```
./build-linux.sh
./bin/siu examples/tour.siu
./bin/siu examples/fizzbuzz.siu -o /tmp/fizz --pc=elf
/tmp/fizz.elf
```

`build-linux.sh` produces `build_linux/siu`, `build_linux/siu-rt`, and copies both to `bin/`. On Linux `--pc=elf`, `--pc=nat` and `--pc=native` all write the same native ELF64; `--pc=elfvm` writes the self-contained VM image — the Linux equal of `--pc=exe`. See `docs/linux.md`.

Prebuilt: `Siu-0.2.1-linux-x64.tar.gz` on the [v0.2.1 release](https://github.com/SuiYe-18/Siu-language/releases/tag/v0.2.1) — unpack, then `./install.sh` (installs to `~/.local/bin`, `PREFIX` overrides). 551,931 B, sha256 `b6355c8d…9835`.



```
siu examples\tour.siu -o tour --pc=nat
dists\tour\dist\tour.exe
```

A build with a bare output name lands in `dists\<source stem>\dist\`, created automatically; pass
`-o build\cli\tour` if you want an explicit path instead.



```
Siu 0.2.1 — native tour
...
```

That's it. `tour.exe` is about 32 KB. It links against `msvcrt.dll` and `kernel32.dll`, both already present on any Windows machine, and imports nothing else. The acceptance gate rejects any native output over 64 KB, as a guard against accidentally falling back to something bigger.

Run something straight from source, without building:



```
siu examples\wordfreq.siu
```

Check a file without producing output:



```
siu examples\calc.siu -check
```

Or open a session and try things line by line:

```
siu -repl
siu> 1 + 2
3
siu> let name = "Siu"
siu> name
Siu
```

`import`, one-line `let`, `fn` and assignments stay in the session; a bare expression is echoed.
A kept `let` initializer runs again on every later line, so side effects such as `net.get` repeat —
see `docs/04-usage.md`. `:help` lists the commands, `:q` leaves.

***

## Commands



| Command                                | What it does                                             |
| -------------------------------------- | -------------------------------------------------------- |
| `siu <file.siu>`                       | Compile and execute through the VM                       |
| `siu <file.sgi>`                       | Execute an existing bytecode image                       |
| `siu <file.siu> -check`                | Parse and type-check, report diagnostics, build nothing  |
| `siu <file.siu> -tokens [--json]`      | Dump the token stream                                    |
| `siu <file.siu> -o <base> [--pc=...]`   | Produce a bytecode image (default), an exe, or a native PE |
| `siu -stdlib [--json] [--verify]`      | List every stdlib function with its signature            |
| `siu -repl`                            | Interactive session; `:help` lists the commands          |
| `siu -dump <file.sgi>`                 | Decode the container; header, disassembly, payload JSON   |
| `siu -explain <code>`                  | Explain an error code; `-explain --list` prints all      |
| `siu --help`                           | Print usage                                              |
| `siu --version`                        | Print the version                                        |

Build flags: `-o <base>` sets the output basename, `--pc=sgi|exe|nat` picks the target (`both` still works as a legacy value). The default is `sgi`, which writes `<base>.sgi` alone.

Flags that apply everywhere: `--json` (diagnostics as JSONL on stderr), `--no-warn`, `--max-errors=N`, `--max-steps=N`, `--trace`, `--color=auto|always|never`, `--source-root=DIR`.

The old subcommand spellings (`siu run`, `siu build --emit=native`, `siu check`, `siu tokens`, `siu stdlib list`, `siu explain`, `siu version`, `siu help`) still work as hidden aliases for scripts and gates, but the forms above are the interface.



***

## Language

Nineteen keywords:



```
let fn if else while for in return break continue
import export as true false nil and or not
```

### Functions



```
fn add(a, b) {
    return a + b
}

println(str(add(2, 3)))
```

### Closures

Functions capture by reference, so a counter works the way you'd expect:



```
fn counter() {
    let n = 0
    return fn () {
        n = n + 1
        return n
    }
}

let c = counter()
println(str(c()))
println(str(c()))
```

### Control flow



```
let score = 82
if score >= 90 {
    println("A")
} else if score >= 80 {
    println("B")
} else {
    println("C")
}
```

`for ... in` walks lists, strings, and maps:



```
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

### Lists and maps



```
import list

let xs = [3, 1, 2, 1]
println(str(list.sort(xs)))     // [1, 1, 2, 3]
println(str(list.unique(xs)))   // [3, 1, 2]  -- order preserved
println(str(list.map(xs, fn (v) { return v * 2 })))
```

Map literals are written with bare keys and evaluate right to left, which is why `map.keys` on `{name: "siu", ver: 1}` prints `ver` before `name`.



```
let m = {name: "siu", ver: 1}
println(str(map.keys(m)))
println(str(map.merge(m, {ver: 2, ok: true})))
```

### Modules



```
import os
import str as s

let r = os.run("cmd /c echo hi")
println("ok=" .. str(r.ok))
println("stdout=" .. s.trim(r.stdout))
```

`os.run` returns a status object with `ok`, `code`, `stdout`, and `stderr`. It does not throw on a non-zero exit.

### JSON



```
import json
import fs

let data = {name: "siu", nums: [1, 2, 3], nested: {ok: true}}
let text = json.stringify(data)
println(text)
println(json.pretty(data))
```

`json.pretty` sorts keys, indents by two spaces, and breaks brackets onto their own lines. The output is deterministic on purpose.



***

## Standard library

189 functions, 21 modules, 12 globals.



| Module | Functions | What's in it                                                                                                                                                           |
| ------ | --------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `str`  | 20        | upper, lower, trim, split, join, replace, find, rfind, starts\_with, ends\_with, contains, substring, chars, lines, repeat, pad\_start, pad\_end, parse\_int, ord, chr |
| `list` | 20        | push, pop, insert, remove\_at, clear, index\_of, contains, slice, concat, reverse, sort, sort\_by, map, filter, reduce, each, any, all, unique, flatten                |
| `math` | 20        | abs, min, max, floor, ceil, round, trunc, sqrt, pow, exp, ln, log10, log2, sin, cos, tan, atan2, hypot, clamp, sign                                                    |
| `fs`   | 11        | read\_text, write\_text, append\_text, write\_bytes, exists, is\_file, is\_dir, list\_dir, mkdir, remove, rename                                                       |
| `map`  | 10        | keys, values, entries, has, get, set, remove, merge, clear, from\_entries                                                                                              |
| `path` | 7         | join, basename, dirname, ext, stem, absolute, normalize                                                                                                                |
| `hash` | 6         | md5, sha1, sha256, base64\_encode, base64\_decode, hex                                                                                                                 |
| `rand` | 5         | int(lo, hi), float, choice, shuffle, seed                                                                                                                              |
| `os`   | 5         | exit, pid, platform, arch, run                                                                                                                                         |
| `time` | 5         | now\_ms, now\_us, sleep\_ms, iso, monotonic                                                                                                                            |
| `fmt`  | 5         | format, hex, bin, oct, fixed                                                                                                                                           |
| `io`   | 4         | write, writeln, read\_line, read\_all                                                                                                                                  |
| `re`   | 4         | match, find\_all, replace, test                                                                                                                                        |
| `env`  | 4         | get, has, args, cwd                                                                                                                                                    |
| `json` | 3         | parse, stringify, pretty                                                                                                                                               |
| `test` | 3         | assert\_eq, assert\_true, fail                                                                                                                                         |
| `diag` | 2         | warn, info                                                                                                                                                             |

Run `siu -stdlib` for the full list with signatures, or `siu -stdlib --json` for machine-readable output.



***

## Diagnostics

Errors are codes, not prose without structure. Every diagnostic carries a code, a file, a line, a column, and a hint.



```
error[SIU-E0405]: unsupported module function
   = help: ...
```

Codes are grouped by area: `E01xx` lexer, `E02xx` parser, `E03xx` name resolution, `E04xx` modules and calls, `E05xx` types, `E06xx` codegen, `E07xx` CLI and I/O. `siu -explain SIU-E0405` prints the full entry for any of them, and `siu -explain --list` prints the whole table.

Exit codes are stable: `65` for compile errors, `70` for runtime errors, `0` on success.



***

## The acceptance suite

`build/nativecore/v7/gate.ps1` runs 23 acceptance inputs from `tests\accept\`. For each one it builds with `--emit=native`, rejects any binary over 64 KB, runs the result, and compares stdout byte for byte against a captured reference in `build/nativecore/v7/ctr\`. It prints a single `PASS=x FAIL=y` line at the end.

All 23 pass.

This is the check that matters. A number that comes from anywhere other than a fresh run of that script is worth nothing — earlier status documents in this repo drifted out of sync with reality more than once, and the gate is the only thing that settles it.



***

## Project layout



```
src\            41 .c files — lexer, parser, checker, bytecode compiler, VM, nativegen, mod_*
include\siu\    public headers, version constants, hard limits
examples\       12 runnable examples
docs\           language documentation: introduction, syntax, grammar rules, usage
build\          compiler binary, gate script, captured reference output
runtime\nsl     freestanding C helpers linked into native PE output
pure-native\    plan for a native backend with no CRT dependency (not implemented)
vscode-siu\     editor extension source
tests\accept\  23 fixed acceptance inputs for the native gate
tests\net\     two net inputs (loopback + url_encode) for the VM and elfvm
tools\          assorted scripts
py\             standalone Python audits, including pe_audit.py
bin\            runtime image and launcher shims
assets\, logo\  icons and branding
```

Documentation in `docs\`:



| Document           | Covers                                                                                               |
| ------------------ | ---------------------------------------------------------------------------------------------------- |
| `01-introduction`  | What the language is, first program, what to expect from a test build                                |
| `02-syntax`        | Every construct with examples — variables, strings, lists, maps, loops, functions, closures, modules |
| `03-grammar-rules` | The rules the compiler enforces — grammar, precedence, types, scoping, evaluation order              |
| `04-usage`         | Commands, the three output formats, native coverage, failure handling, packaging                     |



***

## Building from source

Windows requires mingw64 gcc on `PATH`.

```
set PATH=D:\mingw64\bin;%PATH%
build.bat
```

Roughly one to two minutes, single-threaded. Produces `build\siu.exe`.

Linux requires gcc and make-free POSIX tools:

```
./build-linux.sh
./scripts/linux-smoke.sh
```

Produces `build_linux/siu` and `bin/siu`, plus `siu-rt` for `--pc=elf`. The Linux build uses the POSIX
implementations in `src/mod_time_posix.c`, `src/mod_rand_posix.c`, and
`src/mod_env_posix.c`; the Windows files stay untouched.



***

## Editor support

`vscode-siu\` is a VS Code extension, published as `suiye-tr.siu-language` 0.2.1. Syntax highlighting, bracket matching, and file icons for light and dark themes. Install `vscode-siu\siu-language-0.2.1.vsix`, or from the marketplace once it's up.



***

## Limits

Windows x64 and Linux x64 are supported targets. On both, `--pc=elf`/`--pc=nat` is the direct native-code backend; `--pc=elfvm` is the Linux image that carries the VM and bytecode (about 370 KB). `net` is a real module on Linux — HTTP and sockets go through `curl(1)` and BSD sockets — but only `net.url_encode` is emitted natively; the other 25 calls need the VM, so `--pc=elfvm` is the Linux output that runs them. `audio`, `input` and `game` do not exist on Linux, so `-stdlib --json` reports 175 functions there against 189 on Windows. See `docs/linux.md`.

No generics, no threads, no async, no package manager. There is no module registry and no dependency resolution — `import` reaches into the compiler's own modules and stops there.

Hard limits are fixed and documented, not tuned per run: 1000 call depth, 65535 locals per frame, 64 MB source, 200 levels of JSON nesting.

The REPL is source replay, not a live VM: each line is compiled and run fresh, so a kept `let` initializer executes again on every later line (a `net.get` will refetch). Blocks do not persist their locals; only `import`, `let`, `fn` and assignments do. A line ending in an operator joins the next line; `:load FILE` runs a file without touching the session.

Numbers are dynamic. `1 == 1.0` is true, `a / b` produces a float when it doesn't divide evenly. If you want strict numeric behavior, this isn't that language.

The native backend wires the 12 globals and every function of `io`, `time`, `rand`, `env`, `hash`, `re`, `path`, `json`, `str`, `fmt`, `math`, `list`, `map`, `test`, `diag`, `os` and `fs` — 149 functions — plus `net.url_encode`, and the Win32 `audio`, `input` and `game` calls on Windows. Still native gaps: the 25 `net` functions other than `net.url_encode`, which need the runtime module. Calling one of those with `--pc=nat` fails at build time with `E0405` rather than producing a broken binary — use plain `siu`, `--pc=sgi`, or `--pc=elfvm` on Linux. `docs/04-usage.md` is the authoritative table; it is re-checked against `src/nativegen.c`, and `docs/native-coverage.md` is the generated per-module proof.



***

## License

GNU Lesser General Public License, version 3 only. `LGPL-3.0-only`.



* `LICENSE` — full LGPL-3.0 text

* `COPYING` — GNU GPL version 3

* `COPYING.LESSER` — LGPL-3.0 additional permissions

* `COPYING.RUNTIME` — runtime library exception for compiler output

Read `COPYING.RUNTIME` if you're planning to ship binaries built with Siu. The short version: programs you compile with Siu are yours, under whatever license you like. The runtime library itself stays LGPL.

Source files carry `SPDX-License-Identifier: LGPL-3.0-only` in their headers.



***

SuiYe\_TR