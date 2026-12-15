# Linux build

Siu 0.2.1 has a POSIX/Linux baseline. The compiler and VM are a native ELF
binary; programs run through the VM, and `--pc=sgi` produces portable bytecode.

## Build

```
./build-linux.sh
```

Requires `gcc` (tested with gcc 11), a POSIX shell, and `tar` only if you want
the release archive. The script writes:

- `build_linux/siu` — ELF 64-bit compile output
- `bin/siu` — copy of the same binary, convenient for examples and scripts

The Windows `build.bat` is untouched.

## Run

```
./bin/siu examples/tour.siu
./bin/siu examples/fizzbuzz.siu -o /tmp/fizz --pc=sgi
./bin/siu /tmp/fizz.sgi
./bin/siu examples/calc.siu -check --json
./bin/siu -stdlib --json
```

`-check --json` emits the same JSONL diagnostic contract as on Windows, with
`primary.line` / `primary.column` 1-based. The VS Code extension consumes this
stream unchanged.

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

Two small portability fixes were needed outside the modules:

- `src/main.c`: `copy_bytes` is Windows-only and is now guarded by `#ifdef _WIN32`.
- `src/platform_posix.c`: `strerror_r` return value is consumed instead of ignored,
  so `-Werror` builds on glibc.

## Test

```
./scripts/linux-smoke.sh
```

This builds, runs all examples, runs all 23 acceptance inputs (including the
expected `65` / `70` failures), exercises `time`/`rand`/`env`, and checks the
JSON diagnostic contract.

## Current limits

- No Linux native executable output: `--pc=nat` and `--pc=exe` are Windows-only.
  Use `--pc=sgi`, or plain `siu file.siu`.
- `net`, `audio`, `input`, and `game` are not ported. Their modules are absent
  from `-stdlib --json` on Linux, rather than pretending to work.
- `mod_os.run` has a POSIX path through `plat_run_capture`, but it has not been
  exercised as thoroughly as the Windows path.

The next Linux milestone is a native ELF backend (or an `--pc=elf` wrapper) and
POSIX ports of `net` and the console/game module.
