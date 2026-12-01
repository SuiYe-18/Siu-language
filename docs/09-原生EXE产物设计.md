# Siu 原生 Windows 产物设计（PE32+，v0.1.0 第二阶段）

> 目标：`siu build app.siu` 在 Windows 上**默认同时**产出 `app.exe` 与 `app.siuc`。
> `app.exe` 是自包含原生 PE32+：删掉 `.siu`/`.siuc`、移走 `siu.exe`、清空 PATH 后仍能独立运行；
> 不是"壳"、不调用 `siu.exe`、不调用 `gcc/link/ld`；保留全部诊断能力与退出码契约。
> 作者：SuiYe_TR。本文先于代码定稿（先 MD 后代码）。

---

## 1. 两条路线的比较

### 路线 A：字节码 → x64 直接代码生成

把每条 Siu 字节码翻译成 x64 机器码，自己写寄存器分配、调用约定、异常/诊断表。

| 维度 | 评估 |
|---|---|
| 依赖 | 仍需一套运行时（字符串/列表/map/GC/打印/文件）以机器码或静态数据形式存在 |
| 工作量 | 需要完整 x64 编码器 + 栈帧 + 内建调用 ABI + 每指令 Span 映射；估算数千行且极易出错 |
| 诊断保真 | 每条指令都要带 Span 表并在运行期回溯，等于重造现有 VM 的诊断路径 |
| 风险 | 高：任何编码错误都是"原生崩溃"，与"绝不静默、工业级诊断"直接冲突 |

### 路线 B：内嵌预编译 runtime blob（选定）

把**已经通过全部验收的** VM + 值模型 + 诊断渲染 + 标准库编译成一个"运行时镜像"（一次性由本项目自己的构建流程产出），
`siu build` 阶段用**纯 C 手写 PE 写出器**把该镜像的节与用户程序载荷重新组装成一个新的 PE32+。

| 维度 | 评估 |
|---|---|
| 依赖 | 产物内部自带 VM，不依赖 `siu.exe`、不依赖 PATH、不依赖任何外部 DLL（仅 kernel32 系统 DLL） |
| 工作量 | PE 头/节表/.idata + 镜像节复制 + 载荷节追加 + 入口补丁；约 1500–2500 行，可控 |
| 诊断保真 | 与 `siu run` **完全同一条代码路径**：同一套 `diag.c` 渲染，错误码/文件:行:列/插入符/help/调用栈一字不差 |
| 退出码 | 复用同一 `main` 逻辑的退出码映射（0/64/65/66/70/74/0–255） |
| 风险 | 中：PE 结构合法性与节对齐是硬要求，用真实装载器（Windows）验证即可闭环 |

**结论：选路线 B。** 理由：诊断保真与"绝不静默"是项目第一优先级，路线 B 直接复用已验收的 VM 与诊断渲染；
路线 A 需要重建同等保真的运行期诊断，风险与工作量都高一个数量级。

**"不是壳"的界定**：`app.exe` 内部包含完整的 VM 实现与标准库，**不执行任何外部 Siu 程序**，
不 `CreateProcess` 调用 `siu.exe`，不依赖项目目录。它读取的是自己镜像内 `.siud` 节里的字节码载荷。

**"不调用 gcc/link/ld"的界定**：`siu build` 的产物由 `src/pe.c` 纯 C 逐字节写出；
运行时镜像本身是本项目在**开发期**用自家构建脚本产出的一份二进制资产（`runtime/siurt_image.bin`），
作为数据被编译器读入并按节复制——`siu build` 运行期不启动任何编译器/链接器。

---

## 2. 产物形态与 CLI

```
siu build app.siu                  # 默认 both：产出 app.exe + app.siuc
siu build app.siu --emit=exe      # 只产 app.exe
siu build app.siu --emit=siuc     # 只产 app.siuc（旧的单产物行为）
siu build app.siu --emit=both     # 显式同时产出
siu build app.siu -o dist/app     # 指定基名；产出 dist/app.exe 与 dist/app.siuc
```

规则：

- 输出基名由 `-o` 决定，省略时取输入文件去 `.siu` 后缀后的路径（与源同目录）。
- `--emit` 缺省值为 `both`（Windows 上；非 Windows 平台默认 `siuc`，并在 `siu build` 输出提示）。
- 编译期有任何 error → **两个产物都不写**（与现有"绝不写坏产物"一致）。
- 已有同名产物：先写临时文件再原子替换，失败报 E0603，不留半截文件。
- `siu build` 结束打印实际产出路径与大小，供脚本核对。

---

## 3. `app.exe` 结构（PE32+）

```
Offset 0        DOS 头（"MZ" + e_lfanew -> PE 头） + DOS stub（可选，仅提示文本）
PE 头            "PE\0\0" + COFF(IMAGE_FILE_MACHINE_AMD64, EXECUTABLE_IMAGE, LARGE_ADDRESS_AWARE)
                 + Optional Header PE32+（ImageBase 0x140000000, SectionAlignment 0x1000, FileAlignment 0x200,
                   Subsystem WINDOWS_CUI, DllCharacteristics 高熵 VA + NX + 无 SEH）
节表            .text    运行时镜像的代码（含 VM 主循环）
                .rdata   只读数据（错误码表/消息模板/诊断渲染静态表）
                .data    可写数据（VM 状态、堆、argv 缓存）
                .idata   导入表：kernel32 的 GetStdHandle/WriteFile/ReadFile/GetModuleHandleW/
                         GetCommandLineW/ExitProcess/GetTickCount64/QueryPerformanceCounter/
                         CreateFileW/ReadFile/WriteFile/CloseHandle/FindFirstFileW/GetFileAttributesW …（按需）
                .siud    本次程序载荷：魔数 "SIUD" + 版本 + header JSON + payload JSON（与 .siuc 同构）
                         + 源码文本包（供诊断渲染文件:行:列与插入符）
入口            AddressOfEntryPoint = 运行时镜像的 entry（不改）
```

实现要点：

- **节复制而非重编译**：读取 `runtime/siurt_image.bin`（一份合法的 PE32+），解析其节表，按节名复制 `.text/.rdata/.data`；
  `.idata` 原样复制（导入表内的 RVA 在新镜像中保持不变，因此节 VA 布局必须与镜像一致）。
- **固定 VA 布局**：镜像的节 VA 是固定的（`.text` 0x1000、`.rdata` 0x2000、`.data` 0x3000、`.idata` 0x4000），
  新产物沿用同一布局，`.siud` 追加在最后一个节之后（VA 顺序递增），因此镜像内部所有绝对地址/相对引用无需重定位。
- **基址固定**：`ImageBase = 0x140000000`，关闭 ASLR（`DllCharacteristics` 不设 `DYNAMIC_BASE`），
  避免重定位表；若未来需要 ASLR，再加 `.reloc`。
- **载荷注入**：`.siud` 节 = `SIUD` 魔数 + `u32` 载荷长度 + `.siuc` 的 header/payload JSON + 源码包。
  运行时用 `GetModuleHandleW(NULL)` 找到自身镜像，扫描节表定位 `.siud`，校验魔数与 CRC 后交给现有 VM。
- **诊断保真**：源码包内含每个模块的原文（与 `.siuc` 的 `spans` 对齐），运行期错误走同一 `diag.c`：
  `error[SIU-E0501]: …` + `--> file:line:col` + `|` 行 + 插入符 + `= help:` + `= stack trace:`。
- **退出码**：正常结束 0；运行期错误 70；`os.exit(n)` 原样 0–255；参数/用法错误 64（原生 exe 无子命令，仅程序参数）。

---

## 4. 运行时镜像（runtime/siurt_image.bin）

组成：`rt_main.c` + `common/utf8/strbuf/array/hashmap/value/diag/errors/stdlib/mod_*/bytecode(reader)/vm/json_internal`。
不含 `lexer/parser/resolver/compiler/main.c`（编译期组件不进产物）。

`rt_main.c` 职责：

1. 从自身镜像的 `.siud` 节取出载荷与源码包；
2. 校验魔数/长度/CRC，损坏按 E0801–E0804 报错并退出 70（与 `siu run --bc` 一致）；
3. 构造 `Program` 并调用现有 `vm_run_module`；
4. 把诊断渲染到 stderr，把程序 stdout 原样写出；
5. 退出码映射与 CLI 一致。

`rt_main.c` 与 CLI 的差异：无子命令解析；`--trace`/`--json` 等选项不进入原生产物（产物是最终用户程序），
但**错误信息与退出码**必须与 `siu run` 同构。

---

## 5. 验收（G12–G15）

| 门 | 判据 |
|---|---|
| G12 | `siu build examples/hello.siu` 默认产出 `hello.exe` 与 `hello.siuc`；`file` 头为 `MZ`，PE 头 `PE\0\0`，Machine=0x8664，Optional Magic=0x20B |
| G13 | 自包含：把 `hello.exe` 复制到空目录（无 `.siu`/`.siuc`/`siu.exe`，PATH 清空为仅 `C:\Windows\System32`），运行输出 `hello, Siu`，exit 0 |
| G14 | 诊断保真：一个运行期错误程序（如 `examples/stack_error.siu` 的除零版）产出的 exe，运行后 stderr 含 `error[SIU-E0502]`、`--> file:line:col`、插入符行、`= help:`、调用栈；exit 70 |
| G15 | `--emit=exe|siuc|both` 三种模式产物集合正确；编译失败时两种产物都不存在；篡改 exe 的 `.siud` 1 字节 → E0803，截断 → E0804，改魔数 → E0801 |

---

## 6. 风险与回退

- **PE 结构非法**（装载器拒绝）：用 `Windows` 真实执行验证；每个节按 FileAlignment 0x200 补齐，`SizeOfImage` 按 SectionAlignment 0x1000 计算。
- **导入表 RVA 偏移**：`.idata` 原样复制且 VA 不变，导入目录 RVA 不变；若新增导入必须同时改 IAT/ILT。
- **镜像体积**：运行时镜像约 300–500 KB，产物同量级；可接受。
- **回退**：若路线 B 在 hello 上无法打通，保留 `.siuc` 单产物路径（`--emit=siuc`），并在 `siu build` 明确报"该平台不支持 exe 产物"，绝不产出假 exe。
