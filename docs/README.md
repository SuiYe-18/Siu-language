# Siu documentation

> **Siu is experimental.** This is a test build of a programming language, published as a test build. The keyword set, standard library names, error codes, and calling conventions can still change without notice. Write small things with it.

This directory documents the language as it exists in 0.2.1. Five documents, meant to be read in order:

| Document | Answers |
| --- | --- |
| [01-introduction.md](01-introduction.md) | What Siu is, what a program looks like, how to run one |
| [02-syntax.md](02-syntax.md) | How you write each construct: variables, strings, lists, maps, loops, functions, closures, modules |
| [03-grammar-rules.md](03-grammar-rules.md) | The rules that decide what is legal: grammar, operator precedence, type rules, scoping, evaluation order |
| [04-usage.md](04-usage.md) | How you actually use it: commands, the two backends, what each backend supports, error handling, packaging |
| [06-diagnostics.md](06-diagnostics.md) | The `--json` diagnostic stream, for editors and CI |
| [linux.md](linux.md) | Linux/POSIX build, test command, and current feature limits |

Start with `01` if you want to write something. Start with `03` if you want to know exactly what the compiler will accept and what it will reject.

The project overview and installation are in the repository [README](../README.md).

## Version

Siu `0.2.1`, author `SuiYe_TR`, bytecode version `1`. Windows x64 and Linux x64 are supported targets. On Linux `--pc=elf` writes a self-contained ELF with an embedded VM and bytecode; `.sgi` remains the portable image. See [linux.md](linux.md).
