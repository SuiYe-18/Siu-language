# Siu documentation

> **Siu is experimental.** This is a test build of a programming language, published as a test build. The keyword set, standard library names, error codes, and calling conventions can still change without notice. Write small things with it.

This directory documents the language as it exists in 0.1.0. Four documents, meant to be read in order:

| Document | Answers |
| --- | --- |
| [01-introduction.md](01-introduction.md) | What Siu is, what a program looks like, how to run one |
| [02-syntax.md](02-syntax.md) | How you write each construct: variables, strings, lists, maps, loops, functions, closures, modules |
| [03-grammar-rules.md](03-grammar-rules.md) | The rules that decide what is legal: grammar, operator precedence, type rules, scoping, evaluation order |
| [04-usage.md](04-usage.md) | How you actually use it: commands, the two backends, what each backend supports, error handling, packaging |

Start with `01` if you want to write something. Start with `03` if you want to know exactly what the compiler will accept and what it will reject.

The project overview and installation are in the repository [README](../README.md).

## Also in this directory

`internal/` holds the engineering records the language was built against: specification contracts, acceptance reports, audits, and design documents. They are written in Chinese, they are dated, and several describe states of the project that have since moved on. They are kept because they are the evidence trail, not because they are current reading. Nothing in `internal/` overrides the four documents above.

## Version

Siu `0.1.0`, author `SuiYe_TR`, bytecode version `1`. Windows x64 is the only supported target.
