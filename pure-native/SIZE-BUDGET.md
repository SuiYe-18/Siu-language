# Size budget

> Siu is experimental. This file is the size policy for the native backend. It replaces the single 32 KB limit that `build/nativecore/v7/gate.ps1` enforces today.

## Why the limit changes

The 32 KB limit was set when the measured range was 8.7–19.5 KB. Backfilling the standard library (hash, re, fs, json) makes the runtime thicker by construction. A threshold every build has to argue with stops being a signal. A gate that goes red every day is the same as no gate.

The decision here is deliberate: Siu is not C. A language with maps, closures, strings and an error table carries a runtime, and pretending otherwise produces a number that is pretty and false.

## What is measured

Artifact size is reported, not sharply enforced. Two numbers are primary:

1. **Build time.** `siu build --emit=native` on a small program stays under 3 seconds on the reference machine. This is the number the person writing the tool feels, every time they save a file.
2. **Emitted bytes.** How much machine code the backend generates for a given program. Growth here is the real cost, because it is paid on every build.

## Tiers

| Tier | Examples | Ceiling |
| --- | --- | --- |
| Minimal | `hello`, `t_add`, `ifelse`, `whileloop` | 96 KB |
| Typical | `listmap`, `jsonrw`, `mathstr`, `os_run` | 256 KB |
| Heavy | `fizzbuzz`, `calc`, `jsonconfig`, real user tools | 800 KB |

Above 800 KB requires a written reason in the commit message. Not a permission — a reason.

## The pruning check

The real question is not "how big", it is "does size follow the program".

Compare `hello.exe` against `jsonconfig.exe`. If the difference is under 20%, pruning is not working: the size is a fixed cost, not a property of the program. In that case the number is wrong whatever its value, and no ceiling will make it right.

## Debug information

Release builds carry no source paths, no file names, no line tables. A shipped binary that leaks the user's absolute path is a privacy problem and 200–400 KB of dead weight. Debug builds may carry them behind an explicit flag.

## When this takes effect

Not yet. The `re` backfill is still running against the current gate, and moving the threshold mid-flight would measure two different things with one ruler. The switch happens once, after `re` closes and the gate reads 23/23 again:

- `gate.ps1` gets per-case ceilings instead of one global 32 KB
- build time and emitted bytes are added to the gate output
- this file becomes the authority; the README stops quoting a single size number

Until then the current 32 KB rule stands and the backfill must keep fitting under it.
