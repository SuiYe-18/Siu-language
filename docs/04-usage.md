# 04 — Using Siu

> **Siu is experimental.** This is a test build. The commands below work in 0.2.1; the flags and defaults are not frozen.

This page is about operating the thing: which command to run, which backend to pick, how to read a failure, and how to get a program onto a machine that has nothing installed.

## Commands

| Command | What it does |
| --- | --- |
| `siu <file.siu>` | Compile and execute through the VM |
| `siu <file.sgi>` | Execute an existing bytecode image |
| `siu <file.siu> -check` | Parse and check, report diagnostics, produce nothing |
| `siu <file.siu> -tokens [--json]` | Dump the token stream |
| `siu <file.siu> -o <base> [--pc=exe\|nat\|elf\|sgi]` | Produce a bytecode image (default), an embedded-runtime exe, or a native PE32+ / ELF64 executable |
| `siu -stdlib [--json] [--verify]` | List every library function with a signature |
| `siu -repl` | Interactive session; `:help` lists the commands |
| `siu -dump <file.sgi>` | Decode the container and print header, disassembly and payload JSON |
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
- `--pc=nat` — standalone native executable: PE32+ on Windows, ELF64 on Linux. No linker, no SDK.
- `--pc=elf` — Linux: native ELF64 generated straight from the AST, about 36–40 KB. It is an alias for `--pc=nat` on Linux and imports only `libc.so.6` / `libm.so.6`.
- `--pc=elfvm` — Linux: the old self-contained ELF with the VM and bytecode appended, about 370 KB.

`--pc=both` is still accepted as a legacy value and writes `<base>.exe` and `<base>.sgi` together.

Output layout: a bare name (or no `-o` at all) writes into `dists\<source stem>\dist\`, which the CLI creates automatically — a successful build never leaves files loose next to the source. An `-o` value that contains a path separator (`build\cli\tool`) is honoured verbatim, which is what the gate scripts rely on.

Flags accepted anywhere: `--json` (diagnostics as JSON lines on stderr), `--no-warn`, `--max-errors=N`, `--max-steps=N`, `--trace`, `--color=auto|always|never`, `--source-root=DIR`.

### Size optimisation: `--oe=0..7`

`--oe=N` is the native backend's own size switch. It only applies to `--pc=nat` / `--pc=elf`,
because those two are the hand-written image writers; `--pc=sgi` and `--pc=elfvm` are unaffected.
The default is `0`, which leaves the emitter exactly as it was, so old builds stay byte-identical.

```
siu tool.siu -o tool --pc=nat --oe=1
```

| level | what it does | `tests/accept/hello.siu` | `examples/fizzbuzz.siu` |
| --- | --- | --- | --- |
| 0 | plain emitter: every runtime helper, every long encoding | 36,864 B | 36,864 B |
| 1 | unreachable runtime helpers are cut out of `.text` | 12,288 B | 16,384 B |
| 2 | `.text` and `.data` share one RWX `PT_LOAD`, so `.data` stops needing a page of its own | 10,896 B | 15,024 B |
| 3 | that shared segment is 16-byte padded instead of page padded | 9,456 B | 13,248 B |
| 4 | the ELF tables join the same segment: one `PT_LOAD` that starts at file offset 0 | 8,544 B | 12,336 B |
| 5 | the segment is 8-byte aligned instead of 16 | 8,536 B | 12,312 B |
| 6 | `PT_PHDR` is dropped and a zero run at the end of `.data` is not written (memory size still covers it) | 8,480 B | 12,256 B |
| 7 | import thunks that no surviving call can reach are not emitted | 7,800 B | 11,608 B |

Each level is cumulative: `--oe=3` does everything level 1 and 2 do as well. The levels are
allowed to tie on a tiny program — they are ordered wins, not a promise of a byte each — but a
higher level never produces a larger file.

Correctness comes first, and it is checked rather than assumed: every example and every
acceptance test under `tests/accept` is built at all eight levels and must produce the same
stdout, stderr and exit status as the level-0 build. Behaviour never changes with `--oe`; only
the bytes on disk do. A level that cannot prove that stays out of the list.

Nothing about the level changes what the program can do: no helper is dropped unless no
surviving call or jump can name it, references are rewritten before the fixups are resolved, and
every relative branch inside a helper moves with its own block. If a build ever looks wrong at
`--oe>0`, build the same file at `--oe=0` and diff the output — that isolates the emitter from
the optimiser.

Internals, for whoever reads `src/nativegen.c` next: levels 1–6 live in `ng_size_opt()` and in
`write_elf()`; level 7 lives in the thunk loop at the top of `write_elf()`. `SIU_OE_DEBUG=1`
prints how many `.text` bytes a level dropped (and accepts `SIU_OE_KEEP=<id[,id]>` to pin a
helper while debugging).

## Installing

`Siu-0.2.1-win64-setup.exe` is the normal way in: run it, and it installs `siu.exe`,
`run-time\exepc_runtime.bin`, the licences and a short README into `%LOCALAPPDATA%\Siu`.
It is per-user — the wizard asks for no administrator rights and writes no services. One task,
on by default, appends that folder to the **user** PATH; leave it unticked if you prefer to call
`siu.exe` by full path or manage PATH yourself. Uninstall through Settings → Apps, or
`%LOCALAPPDATA%\Siu\unins000.exe`; it removes the PATH entry too.

Silent install, useful for scripts and CI:

```
Siu-0.2.1-win64-setup.exe /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR=D:\Siu /TASKS=""
```

`/TASKS="modifypath"` includes the PATH change, `/TASKS=""` skips it. The installer is built from
`installer\siu.iss` with Inno Setup 6 (`ISCC.exe installer\siu.iss`).

The zip `Siu-0.2.1-win64.zip` is still built for people who want no installer: same two binaries
plus `install.ps1`/`install.cmd` and `uninstall.ps1`/`uninstall.cmd`. `install.ps1` accepts `-Prefix`,
`-NoPath` and `-Force`, and `uninstall.ps1` accepts `-KeepPath`.

Rebuild both with `powershell -File bat\package.ps1`; it takes `bin\siu.exe` and
`bin\run-time\exepc_runtime.bin`, so relink first if the compiler changed, and runs ISCC when it
finds it.

## The REPL

`siu -repl` opens a session. A line is compiled once its brackets close, so `fn`, `if` and
literals can span lines; the prompt becomes `... ` while it waits. Only a TTY prints the banner and
prompts, so piped input stays scriptable and quiet.

The session is source, not a live VM. Each new line is compiled as the imports seen so far, then
the declarations and assignments that ran, then the new line, and executed in a fresh VM. What
survives is therefore:

| Kept | Dropped |
| --- | --- |
| `import x` / `import x as y` | `println(...)` and other statement lines |
| `let` | `if`/`while`/`for` blocks |
| `fn ... }` (multi-line allowed) | expressions that were echoed |
| `x = ...`, `x[i] = ...`, `x.f = ...` | |

A line ending in an operator (`=`, `+`, `,`, ...) joins the next line with a space, so
`let y =` followed by `4` becomes one `let`. Brackets still control the other continuations.
A bare expression is echoed: `1 + 2` prints `3`; `println("hi")` prints once and is not wrapped
again; a call that returns `nil` prints nothing (the echo is guarded by `!= nil`), while the literal
`nil` still prints `nil`.

Two limits are deliberate in this version:

- A kept `let` initializer runs again on every later line. `let b = net.get(url)` will refetch on
  each input; bind the side effect once, use it, then `:reset`, or accept the repeat.
- Nothing inside a block persists. A `let` created inside an `if` disappears with the block.

Commands: `:help`, `:load FILE` (compile and run a file without touching the session),
`:show` (print what is being replayed), `:reset` (forget everything), and
`:q` / `:quit` / `:exit`. End of input also leaves the session. An `os.exit(n)` inside the REPL
ends the whole process with that code.

## The three ways out

Choosing a backend is the first real decision, so make it deliberately.

**`--pc=nat`** is the point of the project. The compiler emits x86-64 instructions per operation. On Windows it then writes the DOS header, PE headers, `.text`/`.data`/`.idata`/`.reloc` sections and the import table by hand; on Linux it writes the ELF64 header, program headers, `.dynstr`/`.dynsym`/`.rela.dyn`/`.dynamic`, the GOT and the `R_X86_64_GLOB_DAT` relocations by hand. The Linux product is a non-PIE `ET_EXEC` at `0x400000`, about 36–40 KB, with only libc/libm as dependencies. Images carry `NX_COMPAT`, `DYNAMIC_BASE` and `HIGH_ENTROPY_VA`; the relocation section has no real fixups because every code reference is RIP-relative, so the loader can rebase the image anywhere. Output is about 25 KB, most of which is the runtime support the compiler includes in every binary. Imports: 20 functions from `msvcrt.dll`, 14 from `kernel32.dll` — both part of Windows, neither shipped with your program. gcc is not involved in producing the binary; it only builds the compiler itself.

**`--pc=sgi`** writes a self-contained bytecode image — entry point plus every imported module bundled in — which the VM executes. It is compact and portable in principle, and plain `siu` runs the source through this path internally every time. The container is binary throughout: both sections are LZ-packed and byte-whitened (flags bits 0 and 1 in the header say which), so paths, module names and constants are not readable text, and a 773-byte text-heavy image shrinks to about 540 bytes. `siu -dump image.sgi` reverses exactly that (CRC check, LZ unpack, de-whiten) and prints the header plus a prototype/constant/instruction listing and the payload JSON; it decodes the container, it does not reconstruct source.

**`--pc=exe`** wraps the program together with an embedded runtime. It exists as an escape hatch for code the native backend has not learned yet. Do not treat a 350 KB artifact as the normal output: if you get one because you asked for it, fine; if you get one when you asked for native, something is wrong.

**`--pc=elf`** on Linux now means the native machine-code backend, the same generator as `--pc=nat`: direct x86-64 code, hand-written ELF64 structures, no VM and no bytecode. **`--pc=elfvm`** is the Linux equal of `--pc=exe`: it starts from the `siu-rt` runtime ELF, appends a `SIUD` payload plus `SIUE` footer, and runs the embedded VM from `/proc/self/exe` (about 370 KB). Same rules as `--pc=exe`: it exists so code the native backend cannot emit still ships as one file — `net` is the current example — not as the default output.

Practical rule: build native, and fall back to plain `siu` (or `--pc=elfvm` on Linux) for the parts native cannot do yet. A native Linux ELF runs without the compiler beside it.

## What the native backend supports

The native backend wires the globals and most of the standard library. As of the 0.2.1 test build:

| State | Coverage |
| --- | --- |
| Supported (Windows) | the 12 globals and every function of `io`, `time`, `rand`, `env`, `hash`, `re`, `path`, `json`, `str`, `fmt`, `math`, `list`, `map`, `test`, `diag`, `os`, and `fs` — the full 149-function registry |
| Supported (Linux) | the same 149 functions plus `net.url_encode`, with `os.platform()` = `linux`, `os.arch()` = `x86_64`, and POSIX `time`/`rand`/`env`/`fs` behind them — 150 of the 175 the Linux build registers |
| Not supported | `net` except `net.url_encode` (25 functions): HTTP, sockets, and WebSocket need the runtime module, not emitted code |
| Not available on Linux | `audio`, `input`, `game`: Win32 multimedia, Raw Input, and a console game loop. `import audio` fails at compile time with `SIU-E0306` and a help line naming the alternatives |
| Not supported | empty map literals: `let m = {}` |

The table is re-checked against the dispatch in `src/nativegen.c` for 0.2.1; several entries that older
docs listed (`list.pop`, `list.insert`, `map.entries`, `time.now_ms`, `path.join`, …) are wired now.
When this page and the switch disagree, the switch is right. `docs/native-coverage.md` is the
generated per-module proof, and `./scripts/native-stdlib-audit.py --strict` is how it is rechecked.

Calling any of those with `--pc=nat` fails at **build time** with `SIU-E0405`. It does not silently produce a binary that crashes later. That failure mode is deliberate: a build error you can read beats a runtime surprise you have to debug.

The workaround is plain `siu` or `--pc=sgi`, and it is not always a whole-file choice — split the part that needs `time` or `path` into its own module and let the rest build native.

The boundary shrinks with each release. `examples\README.md` carries the runnable example list, `tests\accept\README.md` carries the fixed gate inputs, and the acceptance gate in `build/nativecore/v7/gate.ps1` is the thing that settles arguments about it.

## Reading a failure

Failures come as a code, a location, and a help line.

```
error[SIU-E0501]: type mismatch in operator
  --> tests\accept\bad_type.siu:2:17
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

`fs.size` reports file bytes and is wired on both backends; it raises on a directory. `fs.disk_free` and `fs.disk_total` still need the interpreter.

Do not guess function names. Ask the binary:

```bat
siu -stdlib
siu -stdlib --json
siu -stdlib --verify
```

189 functions across 21 modules, plus 12 globals. `--json` is for tooling; `--verify` cross-checks the listed signatures against the implementations.

A few call patterns that come up constantly:

```siu
import os
import str as s

let r = os.run("cmd /c dir /b")
if r.ok {
    for line in s.split(s.trim(r.stdout), "\r\n") {
        if s.len(line) > 0 {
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

## Network

`net` needs the socket layer at runtime, so it runs under plain `siu` and `--pc=exe`; the native
backends reject it at build time with `SIU-E0405` and name the function. On Windows HTTP goes through
WinINet, so https works without a bundled TLS stack and the system proxy settings apply. On Linux the
same calls are backed by BSD sockets for TCP/UDP/WebSocket, and by `curl(1)` for HTTP and HTTPS —
which means https works there too, but a machine without curl reports `SIU-E1001` with a message
that says why. `wss://` is Windows-only: there is no TLS stack inside the Linux binary, and
`net.ws_connect("wss://…")` raises `SIU-E1002` rather than pretending.

```siu
import net

let page = net.get("https://example.com")
println(len(page))

let reply = net.post_json("https://api.example.com/echo", "{\"ok\":true}")
println(reply)

net.download("https://example.com/index.html", "index.html")
```

TCP and UDP are blocking sockets behind small int handles (32 at a time). Handles are closed exactly once:

```siu
import net

let srv = net.tcp_listen(8080, "127.0.0.1")
let cli = net.tcp_connect("127.0.0.1", 8080)
let ses = net.tcp_accept(srv)
println(net.tcp_send(cli, "ping"))     // 4
println(net.tcp_recv(ses, 64, 2000))   // "ping"
net.tcp_close(cli)
net.tcp_close(ses)
net.tcp_close(srv)
```

`tcp_recv` returns `""` when the peer closes or the timeout expires, so a read loop can stop on empty text. Payloads with NUL bytes need `hash.base64_encode` first. `net.request(method, url[, body[, headers]])` takes raw `Name: value\r\n` headers when you need a content type or a token. Failures raise `SIU-E1001` .. `SIU-E1005` (`siu -explain E1002`).

Because the body is the only thing `get`/`post`/`request` return, the last response is kept aside for inspection:

```siu
import net

net.set_timeout(8000)              // per-call timeout, default 30000 ms
let body = net.get("https://example.com/missing")
println(net.status())              // 404
println(net.headers())             // raw CRLF header block, starts with HTTP/1.1 404
```

`net.set_proxy("host:port")` sends everything through that proxy until you call `net.set_proxy("")`, which goes back to the Windows settings. `net.set_insecure(true)` turns off certificate CN and expiry checks for https — it does not disable TLS itself, and it is meant for local test servers, not for shipping.

WebSocket goes through WinHTTP, so it speaks both `ws://` and `wss://`; `wss://` uses the system TLS stack and the same certificate checks as https, and `net.set_insecure(true)` also relaxes them here. Up to 16 connections stay open at a time, each with its own handle:

```siu
import net

let ws = net.ws_connect("wss://example.com/chat", "X-Token: abc\r\n")
println(net.ws_send(ws, "hello"))          // 5
println(net.ws_recv(ws, 4096, 3000))       // "hello", or "" after the timeout
net.ws_close(ws)
```

`ws_send` sends one UTF-8 text message. `ws_recv` joins fragments until a whole message arrives, returns `""` on timeout or after the peer closes, and rejects messages larger than `max_bytes`; a binary frame is returned as its raw bytes. WinHTTP answers ping/pong and heartbeats itself. `net.set_proxy` applies to HTTP only — WebSocket follows the WinHTTP proxy configuration of the system.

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

`build/nativecore/v7\gate.ps1` is the check that settles what works. For each of the 23 acceptance inputs in `tests\accept\` it builds with `--emit=native`, rejects any output over 64 KB, runs the binary, and compares stdout byte for byte against a captured reference in `ctr\`. It prints `PASS=x FAIL=y`.

The 64 KB ceiling is not decoration: it exists to catch a build that quietly fell back to something fatter.

If you are working on this repo, the rule is that a number from anywhere other than a fresh run of that script is worth nothing. Earlier status documents drifted out of sync more than once; the gate is what ends the argument.

## Editor

`vscode-siu\` is a VS Code extension (`suiye-tr.siu-language` 0.2.1): syntax highlighting, bracket matching, file icons. Install `vscode-siu\siu-language-0.2.1.vsix`.

## Limits to plan around

| Limit | Value |
| --- | --- |
| Call depth | 1000 |
| Locals per frame | 65535 |
| Source size | 64 MB |
| JSON nesting | 200 |

Platforms: Windows x64 and Linux x64. On Linux the 149 portable functions and `net.url_encode` build natively; `audio`, `input` and `game` are Windows-only and are rejected at compile time with `SIU-E0306`.

Not present, and not coming soon: generics, threads, async, a package manager, a module registry, dependency resolution. `import` reaches built-in modules and local files, and stops there.

Back to [01-introduction.md](01-introduction.md) or [README](README.md).
