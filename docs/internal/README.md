# Engineering records

> **Siu is experimental.** These documents describe a test build in progress. Several are dated, and some describe states the project has since moved past.

The documents in this folder are the evidence trail from building Siu, written in Chinese. They are kept because they record what was decided, what was measured, and what was rejected — not because they are current reading material.

For how the language behaves today, read the four documents in [`docs/`](../README.md) one level up. Nothing here overrides them.

## What is here

**Contracts and specs**

| File | Subject |
| --- | --- |
| `01-总览与架构.md` | Design overview and architecture |
| `02-语言规范.md` | Language spec — the hard contract the implementation was held to |
| `03-诊断规范.md` | Every error and warning behavior |
| `04-标准库规范.md` | Standard library, 146 functions |
| `05-字节码与虚拟机.md` | Bytecode image and VM |
| `06-验收标准.md` | Acceptance criteria |
| `07-C实现约定.md` | C11 implementation conventions |
| `08-自举与Token规范.md` | `siu tokens`, platform layer, stage0→stage1 self-hosting |
| `09-原生EXE产物设计.md` | Native PE32+ output design |

**Design and risk**

| File | Subject | Status recorded |
| --- | --- | --- |
| `17-原生EXE代码生成设计与风险.md` | Moving from an embedded runtime blob to real x64 code generation | Design; since implemented |
| `12-SH25-read_bytes设计与评估.md` | `fs.read_bytes` evaluation | Evaluated, not implemented |
| `13-SH25-147号新增影响面清单.md` | Impact list for a 147th library function | Inventory only |
| `14-siuc体积分析与无损编码方案.md` | `.siuc` size analysis and lossless encoding | Partially implemented, default format unchanged |

**Platform and audit**

| File | Subject |
| --- | --- |
| `11-Linux平台层实现记录.md` | POSIX platform layer |
| `21-POSIX接口语义矩阵.md` | POSIX semantics matrix |
| `15-自举产物字节差异白名单.md` | Byte-difference whitelist for self-hosted builds |
| `16-静默失败审计.md` | Silent-failure audit |
| `18-语言表面事实快照.md` | Language surface facts |

**Round reports**

| File | Date |
| --- | --- |
| `10-第二阶段验收报告.md` | Phase 2 acceptance, native EXE |
| `19-第三轮收尾报告.md` | 2026-11-09 |
| `20-第四轮收尾报告.md` | 2026-11-10 |
| `22-本轮源码改动台账.md` | 2026-11-09 → 2026-11-10 |

## Known drift

These documents are not maintained as a set, and a few statements no longer match the tree:

- `16-静默失败审计.md` cites 40 `.c` files and 19,832 lines; the tree now has 41.
- `18-语言表面事实快照.md` and `21-POSIX接口语义矩阵.md` reference machine-readable evidence under `build/`, which is not published.
- `17-原生EXE代码生成设计与风险.md` was written before the work it describes. The behavior it planned is now in `src/nativegen.c`, and the acceptance results live in `build/native5_status.md`.
- The native backend's standard library coverage has grown since the boundary described in the round reports.

Where a record disagrees with a fresh run of `build/nativecore/v7/gate.ps1`, the gate wins.
