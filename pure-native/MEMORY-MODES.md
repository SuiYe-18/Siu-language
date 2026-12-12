# Memory modes

> Siu is experimental. This file is a plan, not a shipped feature. Nothing here changes what `siu build --emit=native` produces today.

The native backend already uses reference counting: `value_retain` / `value_release` in pairs, containers own one reference to each element, extraction hands back a retained value. That works, and it is not free — every assignment, every insert, every scope exit emits a chain of `inc` / `dec` / zero-test / recursive free.

Two decisions are recorded here: how memory is reclaimed, and how the reference type itself gets cheaper.

## Two modes, one language

| Mode | Flag | Heap | Reclaim |
| --- | --- | --- | --- |
| Tool (default) | `--mem=arena` | one monotonic arena | process exit, by the OS |
| App | `--mem=rc` | normal allocation | reference counting, precise |

Tool mode emits **no release chains at all**. That is where most of the runtime's code volume and most of its failure surface comes from.

## What may not change

These hold in both modes, and a mode that violates them is a bug in the mode:

- **Value semantics.** Scalars pass by value; list, map and closure are references; closures capture by reference. Neither mode changes what a variable means.
- **Output.** The same program produces byte-identical `stdout` and the same exit code in both modes. If a mode changes a single output byte, it has split the language.
- **Errors.** Same error codes, same messages, same exit codes.

Deleting the reference type was considered and rejected. Value semantics on containers means deep copies on every call, and the deep-copy boundary for a map holding closures is not something one person can both define and maintain across two backends at the same time.

## Tool mode: the guardrail

A monotonic arena cannot shrink. A tool that processes a million lines and builds a container per line will grow until it is killed. Silent growth is the worst kind of failure for a tool, because the user's report is "it stopped" with no number attached.

- The runtime tracks the arena high-water mark.
- Above a threshold (default 256 MiB, configurable) it writes one line to `stderr` naming the peak and the current program position. It does not abort.
- The documented limitation is stated in `docs/`: long-running work belongs in app mode.

## App mode: the correctness bar

Reference counting fails silently, and `stdout` cannot see it. Two requirements:

- Every error path releases what it took. A leak on a `nat_raise` path is a bug, not a tradeoff.
- Leak is verified by measurement, not by reading: run a loop that allocates and drops 10,000 containers, sample RSS, require growth under 2 MiB. This goes into the gate for `rc` mode only.

## Reference-type optimization

Ordered by value per unit of work. Each item is independently verifiable.

**P0 — no analysis needed**

1. **Pair elimination.** `retain` immediately followed by `release` on the same slot in the same basic block: drop both. This is the single biggest win because temporaries are everywhere.
2. **Bulk release.** Destroying a container walks its elements once in a loop instead of emitting a recursive call per element. Smaller code, fewer instructions, same semantics.

**P1 — needs a lifetime check within one function**

3. **Non-escaping containers.** A list or map created and destroyed inside one function, never stored into another container and never returned: allocate it on the frame, skip reference counting entirely.
4. **Immutable string sharing.** String literals and `str` values that are never mutated share one buffer; the counter lives on the buffer, not on every copy.

**P2 — deliberately not now**

5. Escape analysis across call boundaries. It is real work and it can be done later without invalidating anything above.

## Acceptance

A change to either mode is done when all of these are measured:

- `gate.ps1` reads `PASS=23 FAIL=0` in both modes.
- All 23 acceptance cases plus every probe vector produce byte-identical `stdout` across modes.
- Tool mode: arena peak reported at exit when above threshold; the warning fires once, on `stderr`.
- App mode: RSS growth under 2 MiB across 10,000 allocate-and-drop iterations.
- No artifact exceeds its tier in `SIZE-BUDGET.md`.

## Order of work, and when it starts

1. Memory modes (`arena` first — it is the cheaper half and it cuts size immediately).
2. Reference optimization P0, then P1.

Neither starts now. `re` is still being backfilled into `nativegen.c`; touching that file meanwhile produces two unverifiable claims instead of one. The starting condition is the same as the size budget: `re` closed, gate reading 23/23.
