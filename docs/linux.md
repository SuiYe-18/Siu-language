# Linux build

Siu 0.2.1 has a POSIX/Linux baseline. The compiler and VM are a native ELF
binary; programs run through the VM, `--pc=sgi` produces portable bytecode, and
`--pc=elf` packages one program plus the VM into a standalone ELF.

## Build

```
./build-linux.sh
```

Requires `gcc` (tested with gcc 11), a POSIX shell, and `tar` only if you want
the release archive. The script writes:

- `build_linux/siu` — ELF 64-bit compiler/VM
- `build_linux/siu-rt` — smaller ELF runtime used by `--pc=elf`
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

`--pc=elf` writes `<base>.elf`: the `siu-rt` runtime ELF with the compiled
bytecode and source package appended. The result runs without `siu` on the
machine, only the normal libc loader. `file` identifies it as a PIE ELF.

`-check --json` emits the same JSONL diagnostic contract as on Windows, with
`primary.line` / `primary.column` 1-based. The VS Code extension consumes this
stream unchanged.

## Package and install

```
./packaging/linux/make-tar.sh
PREFIX="$HOME/.local" ./dists/Siu-0.2.1-linux-x64/install.sh
```

The tar contains both `siu` and `siu-rt`; `install.sh` puts both in
`$PREFIX/bin`, so `--pc=elf` finds the runtime beside `siu`. The archive is
about 500 KB because it carries two ELF binaries.

## Platform implementation

The Windows-only helpers were kept in their original files. Linux compiles
separate translation units:

| Windows file | Linux file | What changes |
| --- | --- | --- |
| `src/mod_time.c` | `src/mod_time_posix.c` | `clock_gettime`, `nanosleep`, `gmtime_r` replace FILETIME/`Sleep`/QPC |
| `src/mod_rand.c` | `src/mod_rand_posix.c` | seed from `clock_gettime` + `getpid` + address, same splitmix64 |
| `src/mod_env.c` | `src/mod_env_posix.c` | UTF-8 `getenv`/`getcwd` replace UTF-16 Win32 APIs |
| `src/mod_game.c` | `src/mod_game_stub.c` | no entries yet |
| `src/mod_net.c` + `src/mod_ws.c` | `src/mod_net_stub.c` | no entries yet |

`--pc=elf` is implemented by `src/rt_main_posix.c` (embedded runtime) and
`src/elf_pack.c` (append payload + footer). It embeds the VM and bytecode; it is
not a native-code backend. The artifact is self-contained but includes the VM
runtime, so it is around 370 KB rather than 25 KB.

Two small portability fixes were needed outside the modules:

- `src/main.c`: `copy_bytes` is Windows-only and is now guarded by `#ifdef _WIN32`.
- `src/platform_posix.c`: `strerror_r` return value is consumed instead of ignored,
  so `-Werror` builds on glibc.

## Test

```
./scripts/linux-smoke.sh
```

This builds, runs all examples, runs all 23 acceptance inputs (including the
expected `65` / `70` failures), exercises `time`/`rand`/`env`, checks the JSON
diagnostic contract, and builds/runs `--pc=elf` artifacts.

## Current limits

- `--pc=elf` embeds the VM; it is not a hand-written ELF native-code backend.
  `--pc=nat`/`--pc=exe` remain Windows-only.
- `net`, `audio`, `input`, and `game` are not ported. Their modules are absent
  from `-stdlib --json` on Linux, rather than pretending to work. The Linux
  listing is 149 functions / 4 constants; Windows is 189 functions.
- `mod_os.run` has a POSIX path through `plat_run_capture`, but it has not been
  exercised as thoroughly as the Windows path.

The next Linux milestone is a real native ELF backend (direct x86-64 code, no
embedded VM) and POSIX ports of `net` and the console/game module.
