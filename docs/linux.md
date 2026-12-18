# Linux build

Siu 0.2.1 runs on Linux as a native ELF64 toolchain. The compiler itself is a
normal ELF binary, and `--pc=elf` / `--pc=nat` compile a `.siu` file straight to
x86-64 machine code: no linker, no SDK, no embedded VM and no bytecode payload.

## Build

```
./build-linux.sh
```

Requires `gcc` (tested with gcc 11), a POSIX shell, and `tar` only if you want
the release archive. The script writes:

- `build_linux/siu` — ELF 64-bit compiler
- `build_linux/siu-rt` — smaller ELF runtime used by the legacy `--pc=elfvm` package
- `bin/siu` and `bin/siu-rt` — copies of the same binaries, convenient for examples and scripts

The Windows `build.bat` is untouched.

## Run

```
./bin/siu examples/tour.siu
./bin/siu examples/fizzbuzz.siu -o /tmp/fizz --pc=sgi
./bin/siu /tmp/fizz.sgi
./bin/siu examples/fizzbuzz.siu -o /tmp/fizz --pc=elf
/tmp/fizz.elf
./bin/siu examples/calc.siu -check --json
./bin/siu -stdlib --json
```

`--pc=elf` and `--pc=nat` write `<base>.elf`. The generator emits the program
and the runtime helpers as x86-64 opcodes, then writes the ELF64 header, six
program headers, `.dynstr`/`.dynsym`/`.rela.dyn`/`.dynamic`, the import GOT and
the relocation entries by hand. The output is a non-PIE `ET_EXEC` at
`0x400000`, with `/lib64/ld-linux-x86-64.so.2` as interpreter and only
`libc.so.6` plus `libm.so.6` as dependencies. A typical program is 36–40 KB.

The self-contained package is `--pc=elfvm`, the Linux counterpart of
`--pc=exe`: it copies the `siu-rt` ELF, appends the bytecode and source package,
and runs the VM from `/proc/self/exe`. It is around 370 KB. Use it when the
program needs what native cannot emit yet — `net` today — or when the VM's
semantics matter more than the file size.

`-check --json` emits the same JSONL diagnostic contract as on Windows, with
`primary.line` / `primary.column` 1-based. The VS Code extension consumes this
stream unchanged.

## Package and install

```
./packaging/linux/make-tar.sh
PREFIX="$HOME/.local" ./dists/Siu-0.2.1-linux-x64/install.sh
```

The tar contains both `siu` and `siu-rt`; `install.sh` puts both in
`$PREFIX/bin`. The archive is about 500 KB because it carries two ELF binaries.

## Platform implementation

The Windows-only helpers were kept in their original files. Linux compiles
separate translation units:

| Windows file | Linux file | What changes |
| --- | --- | --- |
| `src/mod_time.c` | `src/mod_time_posix.c` | `clock_gettime`, `nanosleep`, `gmtime_r` replace FILETIME/`Sleep`/QPC |
| `src/mod_rand.c` | `src/mod_rand_posix.c` | seed from `clock_gettime` + `getpid` + address, same splitmix64 |
| `src/mod_env.c` | `src/mod_env_posix.c` | UTF-8 `getenv`/`getcwd` replace UTF-16 Win32 APIs |
| `src/mod_game.c` | `src/mod_game_stub.c` | none: `game` stays Windows-only |
| `src/mod_net.c` + `src/mod_ws.c` | `src/mod_net_posix.c` | BSD sockets for tcp/udp/ws, `curl` for HTTP(S) |

The native backend lives in `src/nativegen.c`. On POSIX it emits SysV calls
through a dedicated `elf_extra` GOT block (`stat`, `mkdir`, `rename`, `access`,
`opendir`, `readdir`, `closedir`, `realpath`, `clock_gettime`, `nanosleep`,
`gmtime_r`, `strftime`, `getpid`, `system`, `popen`, `pclose`), while the
original msvcrt imports keep a small register-shuffling thunk. File and time
helpers now use the POSIX paths directly.

Two small portability fixes were needed outside the modules:

- `src/main.c`: `copy_bytes` is Windows-only and is now guarded by `#ifdef _WIN32`.
- `src/platform_posix.c`: `strerror_r` return value is consumed instead of ignored,
  so `-Werror` builds on glibc.

## Test

```
./scripts/linux-smoke.sh
```

This builds, runs all examples, runs the 23 acceptance inputs (including the
expected `65` / `70` failures) and the two `tests/net` inputs (loopback only, no
internet), exercises `time`/`fs`/`env`, checks the JSON diagnostic contract,
refuses `import audio`, and builds/runs native ELF artifacts plus a native
`net.url_encode`.

Verified on this tree:

- all 12 `examples/*.siu` build with `--pc=elf`, exit 0, and print exactly the
  same stdout as the VM (except the timing-dependent `fibtimer` numbers);
- `tests/accept` pass as expected, with `bad_type` at 65 and `stack_error` at
  70; every other case, including `os_run.siu`, exits 0 with the same stdout
  as the VM.
- `time.iso`, `time.now_ms`, `time.monotonic`, `time.sleep_ms`;
- `fs.read_text`, `fs.write_text`, `fs.list_dir`, `fs.exists`, `fs.is_file`,
  `fs.is_dir`, `fs.size`, `fs.mkdir`, `fs.remove`, `fs.rename`;
- `os.arch`, `os.platform` (`linux`), `os.pid`;
- `os.run` (through `/bin/sh -c`, with the Windows `cmd /c ` prefix stripped);
- `env.args` (read from `/proc/self/cmdline`);
- `rand.*` (seeded from `clock_gettime`).

## Current limits

- `audio`, `input`, and `game` are Windows-only and will stay that way: they
  are built on Win32 multimedia, Raw Input, and a console game loop. `import
  audio` on Linux fails at compile time with `SIU-E0306` and a help line that
  names the alternatives, instead of resolving to a module with no functions.
  The Linux listing is 175 functions / 4 constants; Windows is 189.
- `net` is complete (26 functions), but `https`/`http` is delegated to `curl(1)`
  because it ships a TLS stack that the compiler does not link. Without curl
  installed, HTTP calls fail with `SIU-E1001` and a message that says so; TCP,
  UDP, and `ws://` use plain sockets and keep working.
- `wss://` is not available on Linux for the same reason there is no TLS in the
  binary: `net.ws_connect("wss://...")` raises `SIU-E1002` with an explicit
  message. `ws://` is fully implemented, including ping/pong and masked frames.
- The native backend (`--pc=elf`) rejects `net` except `net.url_encode`: the
  other 25 calls need the socket layer at runtime, and the ELF path only links
  the libc symbols it emits. `docs/native-coverage.md` lists them.
