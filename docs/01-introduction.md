# 01 — Introduction

> **Siu is experimental.** It is a test build, and it is being published as one. The surface of the language — keywords, standard library names, error codes — is still moving. Treat 0.2.1 as a preview of a direction, not as a contract.

## What Siu is

A small compiled language for Windows x64. One `.siu` source file goes in, one standalone `.exe` comes out, with no runtime to install on the machine that runs it.

The language is deliberately small: 19 reserved words, 24 statement and expression forms, 189 standard library functions across 21 modules. The grammar fits in one sitting and stays in your head afterwards. That is the whole design goal — you want to produce a real executable, and you do not want to think about a toolchain, a package manager, or a runtime version.

Types are dynamic. There are no type declarations, no generics, no threads, no async. Variables hold whatever you put in them, and the compiler checks names and shapes rather than types.

## A first program

```siu
println("hello, Siu")
```

Build it:

```bat
siu hello.siu -o hello --pc=nat
```

Run it:

```bat
dists\hello\dist\hello.exe
```

A bare output name is placed in `dists\<source stem>\dist\` and that directory is created for you.

```
hello, Siu
```

`hello.exe` is about 25 KB. It imports 20 functions from `msvcrt.dll` and 14 from `kernel32.dll`, and nothing else. Both DLLs are part of Windows itself, so there is no runtime to install and no sidecar file to ship.

## A second program

```siu
let a = 2
let b = 3
let ratio = a / b
println("ratio = " .. str(ratio))
println("1 == 1.0 -> " .. str(1 == 1.0))
```

Three things to notice, because they set the tone for the rest of the language:

- `..` concatenates strings. It is not a substitute for `+`, and it refuses non-strings rather than converting them silently.
- `/` always produces a float. `2 / 3` is a float even though both operands are ints.
- `1 == 1.0` is `true`. Numbers compare across int and float; arithmetic does not mix them without an explicit conversion.

## The shape of the language

```siu
import map

fn add(a, b) {
    return a + b
}

let xs = [3, 1, 2]
let m = {name: "siu", ver: 0.1}

for x in xs {
    if x > 1 {
        println("big: " .. str(x))
    }
}

println("add -> " .. str(add(2, 3)))
println("keys -> " .. str(map.keys(m)))
```

Functions are values. Closures capture by reference, so a counter behaves the way you expect:

```siu
fn counter() {
    let n = 0
    return fn () {
        n = n + 1
        return n
    }
}

let c = counter()
println(str(c()))   // 1
println(str(c()))   // 2
```

## Two ways to run a program

Siu has two backends, and which one you use matters.

**Native PE.** `--pc=nat` writes a Windows PE32+ executable directly. No linker, no SDK. The compiler emits x86-64 machine code for each operation and assembles the headers, sections, and import table itself. Output lands between about 30 and 52 KB, and roughly 30 KB of that is the runtime the compiler emits into every binary. This is the path the project is built around, and the path the acceptance suite measures.

**Bytecode.** `--pc=sgi` writes a compact bytecode image that `siu file.sgi` executes on the VM. `siu something.siu` compiles to bytecode and executes immediately, which is the fast way to try an idea.

The native backend does not yet cover the whole standard library. When it meets something it cannot emit, the build fails with `SIU-E0405` instead of producing a broken binary — so you find out at build time, not at 2 a.m. in production. For anything on that list, use plain `siu` or `--pc=sgi`. The current boundary is listed in [04-usage.md](04-usage.md#what-the-native-backend-supports).

There is a third option, `--pc=exe`, which wraps the program together with an embedded runtime into a ~350 KB image. It exists so that the parts the native backend has not learned yet still have somewhere to run. It is not the interesting path.

## What to expect from a test build

Real behavior, limited surface.

The compiler compiles, the executables run, and the acceptance gate compares output byte for byte against captured references. What is not settled is the shape of the thing: a standard library function can be renamed between releases, an error code can be renumbered, a syntax detail can be tightened. If you write something with Siu, write something you could rewrite in an afternoon.

Known rough edges in 0.2.1:

- The native backend covers most modules but not all. Six modules are bytecode-only right now.
- Windows x64 only. There is a POSIX platform layer in the source tree, but it is not a supported target.
- `import` reaches into built-in modules and local files. There is no package registry, no dependency resolution, no version pinning.
- Converting a float to text can produce scientific notation (`290.0` renders as `2.9e+02`). Use `fmt.fixed` when you need a fixed number of decimals.

## Next

- [02-syntax.md](02-syntax.md) — every construct, with examples
- [03-grammar-rules.md](03-grammar-rules.md) — the rules the compiler enforces
- [04-usage.md](04-usage.md) — commands, backends, error handling, packaging
