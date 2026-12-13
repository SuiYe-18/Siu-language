# 04 — Using Siu

> **Siu is experimental.** This is a test build. The commands below work in 0.2.0; the flags and defaults are not frozen.

This page is about operating the thing: which command to run, which backend to pick, how to read a failure, and how to get a program onto a machine that has nothing installed.

## Commands

| Command | What it does |
| --- | --- |
| `siu <file.siu>` | Compile and execute through the VM |
| `siu <file.sgi>` | Execute an existing bytecode image |
| `siu <file.siu> -check` | Parse and check, report diagnostics, produce nothing |
| `siu <file.siu> -tokens [--json]` | Dump the token stream |
| `siu <file.siu> -o <base> [--pc=exe\|nat\|sgi]` | Produce a bytecode image (default), an embedded-runtime exe, or a native exe |
| `siu -stdlib [--json] [--verify]` | List every library function with a signature |
| `siu -explain <code>` | Explain one diagnostic code; `-explain --list` prints all of them |
| `siu --help` | Print usage |
| `siu --version` | Print the version |

A plain `siu <file>` runs the file; there is no `run` keyword in the current grammar. The old
subcommand spellings (`siu run`, `siu build --emit=...`) still work as hidden aliases so existing
scripts and the acceptance gates keep running, but they are no longer documented as the interface.

`-o` flags:

- `-o <base>` — output basename. Defaults to the source name.
- `--pc=sgi` — bytecode image, `<base>.sgi`. This is the default: no flag means sgi.
- `--pc=exe` — self-contained image with an embedded runtime, about 350 KB.
- `--pc=nat` — standalone PE32+ executable, no linker, no SDK. Links against `msvcrt.dll` and `kernel32.dll`, both part of Windows.

`--pc=both` is still accepted as a legacy value and writes `<base>.exe` and `<base>.sgi` together.

Output layout: a bare name (or no `-o` at all) writes into `dists\<source stem>\dist\`, which the CLI creates automatically — a successful build never leaves files loose next to the source. An `-o` value that contains a path separator (`build\cli\tool`) is honoured verbatim, which is what the gate scripts rely on.

Flags accepted anywhere: `--json` (diagnostics as JSON lines on stderr), `--no-warn`, `--max-errors=N`, `--max-steps=N`, `--trace`, `--color=auto|always|never`, `--source-root=DIR`.

## The three ways out

Choosing a backend is the first real decision, so make it deliberately.

**`--pc=nat`** is the point of the project. The compiler emits x86-64 instructions per operation and then writes the DOS header, PE headers, `.text`/`.data`/`.idata` sections, and the import table by hand. Output is about 25 KB, most of which is the runtime support the compiler includes in every binary. Imports: 20 functions from `msvcrt.dll`, 14 from `kernel32.dll` — both part of Windows, neither shipped with your program. gcc is not involved in producing the binary; it only builds the compiler itself.

**`--pc=sgi`** writes a self-contained bytecode image — entry point plus every imported module bundled in — which the VM executes. It is compact and portable in principle, and plain `siu` runs the source through this path internally every time. The container is binary throughout: both sections are LZ-packed and byte-whitened (flags bits 0 and 1 in the header say which), so paths, module names and constants are not readable text, and a 773-byte text-heavy image shrinks to about 540 bytes.

**`--pc=exe`** wraps the program together with an embedded runtime. It exists as an escape hatch for code the native backend has not learned yet. Do not treat a 350 KB artifact as the normal output: if you get one because you asked for it, fine; if you get one when you asked for native, something is wrong.

Practical rule: build native, and fall back to plain `siu` for the parts native cannot do yet.

## What the native backend supports

The native backend wires the globals and most of the standard library. As of the 0.2.0 test build:

| State | Coverage |
| --- | --- |
| Supported | the 12 globals; `io`, `time`, `rand`, `env`, `hash`, `re`, `path`, `json`, `fmt.fixed`, `os.run`, `os.exit`, `os.arch`, `os.pid`, `os.platform`, plus every `str`/`list`/`map`/`math`/`fs` entry not listed below |
| Not supported | whole modules: `test`, `diag` |
| Not supported | `fs`: `exists`, `is_file`, `is_dir`, `mkdir`, `remove`, `rename`, `append_text`, `write_bytes`, `size`, `disk_free`, `disk_total` |
| Not supported | `list`: `all`, `any`, `clear`, `concat`, `contains`, `each`, `flatten`, `index_of`, `insert`, `pop`, `remove_at`, `reverse`, `slice`, `sort_by` |
| Not supported | `map`: `clear`, `entries`, `remove`, `values` |
| Not supported | `str`: `chars`, `chr`, `contains`, `ord`, `pad_end`, `pad_start`, `parse_int`, `repeat`, `replace`, `rfind`, `starts_with`, `substring`; `fmt`: `bin`, `format`, `hex`, `oct` |
| Not supported | console: `audio.play`, `audio.stop`, `input.mouse` |
| Not supported | empty map literals: `let m = {}` |

Calling any of those with `--pc=nat` fails at **build time** with `SIU-E0405`. It does not silently produce a binary that crashes later. That failure mode is deliberate: a build error you can read beats a runtime surprise you have to debug.

The workaround is plain `siu` or `--pc=sgi`, and it is not always a whole-file choice — split the part that needs `time` or `path` into its own module and let the rest build native.

The boundary shrinks with each release. `examples\README.md` carries the current per-file list, and the acceptance gate in `build/nativecore/v7/gate.ps1` is the thing that settles arguments about it.

## Reading a failure

Failures come as a code, a location, and a help line.

```
error[SIU-E0501]: type mismatch in operator
  --> examples\bad_type.siu:2:17
   |
 2 | let total = count + " items"
   |             ^^^^^   ^^^^^^^
   = help: str(count) .. " items"
```

Three things to do with it:

1. `siu -explain SIU-E0501` — the full entry, including what triggers it and what does not.
2. The help line — in this codebase a help line is required to be *executable advice*, not a restatement of the problem.
3. The exit code — `65` compile, `70` runtime. Scripts can branch on that.

Runtime reports carry the stack, so a failure inside a closure tells you which call chain produced it.

## Working with the standard library

`fs.size`, `fs.disk_free` and `fs.disk_total` report file bytes and volume space; they raise on a directory and need the interpreter (the native backend has no implementation for them).

Do not guess function names. Ask the binary:

```bat
siu -stdlib
siu -stdlib --json
siu -stdlib --verify
```

163 functions across 20 modules, plus 12 globals. `--json` is for tooling; `--verify` cross-checks the listed signatures against the implementations.

A few call patterns that come up constantly:

```siu
import os
import str

let r = os.run("cmd /c dir /b")
if r.ok {
    for line in str.split(str.trim(r.stdout), "\r\n") {
        if str.len(line) > 0 {
            println(line)
        }
    }
} else {
    eprintln("failed: " .. str(r.code) .. " " .. r.stderr)
}
```

`os.run` returns `ok`/`code`/`stdout`/`stderr` and never throws on a non-zero exit. That is the general shape of anything fallible in this library: you get an object to inspect, not an exception to catch.

```siu
import json
import fs
import fmt

let cfg = json.parse(fs.read_text("config.json"))
println(json.pretty(cfg))              // keys sorted, 2-space indent, deterministic

let pi = 3.14159
println(fmt.fixed(pi, 2))              // 3.14
```

Use `fmt.fixed` when a float needs to look like a number. Converting a float with `str()` can produce scientific notation — `290.0` renders as `2.9e+02` — which is correct but rarely what you want in output meant for people.

## Console and games

Three modules talk to the Windows console directly:

| Call | Result |
| --- | --- |
| `audio.beep(freq[, ms])` | tone through the PC speaker, 37..32767 Hz |
| `audio.play(path[, loop])` | play a .wav asynchronously (`audio.stop()` ends it) |
| `input.kbhit()` | true when a key or a mouse event is pending |
| `input.key()` | next key as a name: `up`, `down`, `left`, `right`, `enter`, `esc`, `space`, `a`, `f1` |
| `input.mouse()` | `{x,y,button,event}` or nil; `event` is `move`, `down`, `up`, `wheel_up`, `wheel_down` |
| `input.flush()` | drop pending input |
| `game.clear()` | blank the screen and home the cursor |
| `game.goto(x, y)` | zero-based cursor position |
| `game.color(fg[, bg])` | 0..15 colours, returns the previous attributes |
| `game.size()` | `{cols, rows}` of the console buffer |
| `game.title(s)` | window title |
| `game.cursor(show)` | show or hide the cursor |
| `game.wait(ms)` | sleep, returns the milliseconds waited |

`input.key` and `input.mouse` need a real console: under a redirected stdin they return `""` and `nil`, so a batch run never blocks. `_kbhit`/`_getch` are used for keys, `ReadConsoleInputW` for mouse events; the console input mode is saved and restored around the mouse peek so `io.read_line` keeps working.

The native backend implements `audio.beep`, `input.kbhit`, `input.key`, `game.clear`, `game.goto`, `game.color`, `game.size`, `game.title`, `game.cursor` and `game.wait`. When stdout is not a console, `game.size` reports 80×25 and `game.color` returns 7 without changing anything, matching the interpreter.

One limit shapes every game written in Siu today: input arrives a whole line at a time through `io.read_line`. Key polling gives you `input.key()`, so a real-time game must redraw in a loop and poll, rather than block on a line.

```siu
import game
import input
import time

game.clear()
game.cursor(false)
let x = 10
let y = 5
let running = true
while running {
    let k = input.key()
    if k == "up" { y = y - 1 }
    if k == "down" { y = y + 1 }
    if k == "left" { x = x - 1 }
    if k == "right" { x = x + 1 }
    if k == "esc" { running = false }
    game.goto(x, y)
    print("@")
    time.sleep_ms(50)
}
game.cursor(true)
```
## Writing tests

There is a `test` module and no test runner. The pattern is the ordinary one: a script that calls `test.assert_eq`, prints on mismatch, and exits non-zero.

```siu
import test

fn add(a, b) { return a + b }

test.assert_eq(add(2, 3), 5, "add")
test.assert_true(add(1, 1) == 2, "double")
println("ok")
```

`test.assert_eq` raises on mismatch, so the process exits `70` and your shell sees the failure. If you need a softer check, compare and print yourself.

## Packaging

A native build is one file. That is the whole packaging story.

```bat
siu tool.siu -o tool --pc=nat
```

Copy `tool.exe` anywhere. It needs Windows x64 plus `msvcrt.dll` and `kernel32.dll`, both of which are part of Windows itself — no VC++ redistributable, no .NET, no runtime installer, no sidecar files. This is the reason someone might choose Siu over a language with better tooling.

For a program with data files, ship the directory:

```
tool.exe
config.json
assets\
```

## Building the compiler

Requires mingw64 gcc on `PATH`.

```bat
set PATH=D:\mingw64\bin;%PATH%
build.bat
```

One to two minutes, single-threaded, produces `build\siu.exe`. The build is a plain batch script over 41 `.c` files; there is no makefile, no CMake, no generated code step to forget.

## Acceptance

`build/nativecore/v7\gate.ps1` is the check that settles what works. For each of 23 examples it builds with `--emit=native`, rejects any output over 32 KB, runs the binary, and compares stdout byte for byte against a captured reference in `ctr\`. It prints `PASS=x FAIL=y`.

The 32 KB ceiling is not decoration: it exists to catch a build that quietly fell back to something fatter.

If you are working on this repo, the rule is that a number from anywhere other than a fresh run of that script is worth nothing. Earlier status documents drifted out of sync more than once; the gate is what ends the argument.

## Editor

`vscode-siu\` is a VS Code extension (`suiye-tr.siu-language` 0.2.0): syntax highlighting, bracket matching, file icons. Install from the `.vsix` in that folder.

## Limits to plan around

| Limit | Value |
| --- | --- |
| Call depth | 1000 |
| Locals per frame | 65535 |
| Source size | 64 MB |
| JSON nesting | 200 |

Platform: Windows x64 only. A POSIX platform layer exists in the source tree, but it is not a supported target in 0.2.0 and should not be relied on.

Not present, and not coming soon: generics, threads, async, a package manager, a module registry, dependency resolution. `import` reaches built-in modules and local files, and stops there.

Back to [01-introduction.md](01-introduction.md) or [README](README.md).
