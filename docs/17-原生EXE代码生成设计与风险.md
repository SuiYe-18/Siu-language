# Siu 原生 EXE：从「内嵌 runtime blob」升级为「真实 x64 代码生成」的设计与风险

> 范围：本文**只做设计与风险评估**，不改任何 `src/`。
> 现状产物（`docs/09` 路线 B）已经在 `build/native_design_tmp/hello.exe` 上完成取证，结论见 §1。
> 作者：并行子代理 `nativeexe-design`；日期 2026-11-09。
> 配套状态文件：`build/nativeexe_design_status.md`；取证产物：`build/native_design/`、`build/native_design_tmp/`。

---

## 0. 一句话结论

**当前 `siu build` 产出的 `app.exe` 是一个「把 MinGW 编译好的 VM 解释器镜像 + 用户字节码载荷塞进 PE」的解释器容器，不是为 Siu 源码生成 x64 机器码。** 要升级为真正的代码生成（路线 A），需要新增一个字节码→x64 后端，工作量量级是「再写半个 VM」，且每一条决策都会直接冲击项目第一优先级「绝不静默、工业级诊断」。本文给出落点、风险矩阵、里程碑与「什么算假实现」清单。

---

## 1. 现状真值审计（取证）

### 1.1 实跑命令与产物

```
cd D:\Siu
.\build\siu.exe build examples\hello.siu -o build\native_design_tmp\hello
```

exit=0，产出：

| 文件 | 字节 | 说明 |
|---|---:|---|
| `build/native_design_tmp/hello.exe` | 350,208 | PE32+ 控制台程序 |
| `build/native_design_tmp/hello.siuc` | 773 | 同次产出的字节码容器 |

运行 `.\build\native_design_tmp\hello.exe` 输出 `hello, Siu`，exit=0。完整日志：`build/native_design/build_hello.log`。

### 1.2 PE 节表取证（`build/pe_sections.py`，原文落盘 `build/native_design/pe_hello.txt`）

`hello.exe` 共 18 个节；与 `runtime/siurt_image.bin`（17 节）逐节对比：

| 节 | RVA | VirtualSize | RawSize | 性质 |
|---|---:|---:|---:|---|
| `.text` | 0x1000 | **0x283b0 = 164,784 B** | 0x28400 | **C 编译出的机器码（VM 主循环 + 标准库 + CRT）** |
| `.data` | 0x2a000 | 0xbd0 | 0xc00 | 可写数据 |
| `.rdata` | 0x2b000 | 0xec78 | 0xee00 | 只读数据 / 异常目录 |
| `.pdata` | 0x3b000 | 0x16ec | 0x1800 | **x64 SEH 展开表（gcc 生成）** |
| `.xdata` | 0x3d000 | 0x16ac | 0x1800 | 函数展开信息 |
| `.idata` | 0x43000 | 0x15d8 | 0x1600 | 导入表（kernel32/msvcrt） |
| `.reloc` | 0x46000 | 0xf28 | 0x1000 | 基址重定位 |
| **`.siud`** | **0x4f000** | **0x377 = 887 B** | 0x400 | **用户载荷：SIUD 头 20B + siuc 773B + 源码包 94B** |

`.siud` 头解析（`pe_sections.py` 原文）：

```
magic=b'SIUD'  version=1  siuc_len=773  crc=0x2144df1c  src_len=94  rawsize_pct=75.5%
```

**关键比例**：用户 Siu 程序的全部字节码 = 773 B，占整个 exe（350,208 B）的 **0.22%**；`.text` 里 164 KB 是 `vm.c`/`stdlib.c`/`mod_*.c`/CRT 的 C 代码。**没有任何一段 x64 指令是从 Siu 源码翻译出来的。**

### 1.3 入口点取证（`build/native_design/pe_probe.py` + `objdump -d`）

`hello.exe` 与 `runtime/siurt_image.bin` 的 `AddressOfEntryPoint` **完全相同**：

```
AddressOfEntryPoint RVA = 0x105f   VA = 0x14000105f
ImageBase = 0x140000000
```

`objdump -d --start-address=0x14000105f` 反汇编（落盘 `build/native_design/entry_disasm.txt`）：

```
14000105f <mainCRTStartup>:
   14000105f:  55                    push   %rbp
   140001060:  48 89 e5              mov    %rsp,%rbp
   140001063:  48 83 ec 30           sub    $0x30,%rsp
   ...
   14000107b:  e8 0e 00 00 00        call   14000108e <__tmainCRTStartup>
```

入口是 **MinGW CRT 的 `mainCRTStartup`**，它调 `__tmainCRTStartup`，后者初始化 CRT 后调 `main()` —— 即 `src/rt_main.c` 里的 `main`。`rt_main.c` 做的事（已通读源码）：

1. `GetModuleHandleW(NULL)` 拿到自身镜像基址；
2. 扫 PE 节表找 `.siud`，校验魔数/版本/长度/CRC32（E0801–E0804）；
3. `program_read_siuc_mem()` 把 773 字节字节码读成 `Program`；
4. `vm_new()` + `vm_run()` —— **进入 `src/vm.c` 的字节码解释循环**；
5. 错误走 `diag_render_one`，退出码 0/70/用户码。

### 1.4 字符串取证（`build/native_design/pe_probe.py` 同款 python 计数）

| 串 | 出现次数 | 含义 |
|---|---:|---|
| `vm_run` | 2 | VM 主循环符号在 `.text`/`.rdata` |
| `vm_new` | 1 | VM 实例构造 |
| `program_read_siuc` | 2 | 字节码容器读取 |
| `rt_main` | 1 | 运行时入口符号 |
| `SIUD` / `.siud` | 3 / 3 | 载荷魔数与节名 |
| `mainCRTStartup` / `__tmainCRTStartup` | 2 / 1 | MinGW CRT 入口 |
| `siu.exe` | **0** | 不依赖外部 siu.exe（自包含成立） |
| `gcc` | 26 | DWARF/COFF 调试串里的编译器名 |
| `CreateProcess` | 4 | `mod_os.c` 的 `os.run` 等 |

### 1.5 DllCharacteristics 取证

| 文件 | 值 | HIGH_ENTROPY_VA | DYNAMIC_BASE(ASLR) | NX/DEP |
|---|---:|:-:|:-:|:-:|
| `runtime/siurt_image.bin` | 0x0160 | ✓ | ✓ | ✓ |
| `hello.exe`（pe.c 补丁后） | **0x0100** | ✗ | **✗** | ✓ |

这与 `src/pe.c:196-199` 的代码完全一致：关闭 HIGH_ENTROPY_VA 与 DYNAMIC_BASE，固定 ImageBase 0x140000000，**省掉重定位**（注释里写明「镜像内部所有绝对地址/相对引用无需重定位」）。

### 1.6 判定：解释器容器，不是代码生成

**正证（它是什么）：**
- 入口 RVA 与 runtime 镜像逐字节相同；objdump 直接给符号名 `mainCRTStartup`。
- `.text` 节大小（164 KB）在 `hello.exe` 与 `siurt_image.bin` 间完全一致，且包含 `vm_run`/`vm_new`/`program_read_siuc` 这些 **VM 解释器符号**。
- 用户程序以**字节码数据**形式躺在 `.siud`（887 B），运行时被 `program_read_siuc_mem` 反序列化成 `Program` 结构，再喂给 `vm_run` 的 `switch(op)` 循环。

**反证（它不是什么）：**
- 不存在「每个 Siu 函数对应一段 x64 函数体」——`.text` 大小与用户程序复杂度无关（`perf1000.exe` 也是 569 KB 量级，与 `hello.exe` 同尺寸）。
- 入口点不是 Siu 函数体生成的指令序列；反汇编里看不到 `call <用户生成的 x64>`。
- `pe.c` 全文（308 行）只做：读镜像 → 复制 → 改 `NumberOfSections`/`SizeOfImage`/`DllCharacteristics` → 追加 `.siud` 节。**没有任何机器码编码器。**

**结论**：`docs/09` 路线 B 自己也明说了这是路线 B（内嵌预编译 runtime blob），并在 §1 把路线 A（真代码生成）列为「工作量数千行、风险高、需重建诊断路径」而放弃。本文档回答的是「若要真做路线 A，长什么样、风险在哪」。

---

## 2. 真正代码生成需要什么（Siu 具体落点）

### 2.1 Win64 ABI（x64 Windows calling convention）

| 项 | 规则 | Siu 落点 |
|---|---|---|
| 整数/指针寄存器参数 | 第 1→RCX, 2→RDX, 3→R8, 4→R9；**第 5 个起压栈** | Siu 函数多为可变参数（闭包调用），倾向「把参数数组指针放 RCX，argc 放 RDX」，而非逐个映射 |
| 浮点参数 | XMM0–XMM3 | Siu 数值是 tagged union，机器码侧不直接用 XMM 传值，统一走 `Value*` |
| Shadow space | 调用方**必须**在栈上为前 4 个参数预留 32 字节（即使被调方不写） | 每个 `call` 前 `sub rsp, 0x28`（32 shadow + 8 对齐） |
| 栈对齐 | `call` 时 RSP 必须 **16 字节对齐**（调用方保证）；函数入口 `push rbp` 后 RSP 是 16n+8 | prologue 固定 `push rbp; mov rbp,rsp; sub rsp, N`，N 必须是 16 的倍数减 8 |
| 非易失寄存器 | RBX, RBP, RDI, RSI, R12–R15 必须保存/恢复；RAX/RCX/RDX/R8–R11/XMM0–XMM5 易失 | 生成器要选「哪些寄存器常驻 VM 状态」，例如 R12=CurrentProto, R13=StackTop, R14=VM*, R15=FrameBase |
| 返回值 | 整数/指针在 RAX；浮点在 XMM0 | Siu 返回值统一用 `Value`（16 字节：type 4B + padding + union 8B），建议通过 RCX 传入的输出槽写回，或 RAX=Value* |
| 栈帧 | 手动 prologue/epilogue；**不用** frame pointer omission 优化，否则调试与 SEH 都抓瞎 | 每条生成函数都写标准 prologue，且在 `.pdata` 注册 RUNTIME_FUNCTION |

### 2.2 `Value` 表示（`src/value.h:52-64`）

现状：

```c
struct Value {
    VType type;          // 4 字节 enum
    union { bool b; int64_t i; double f; Str* s; List* l; Map* m; Closure* fn; Module* mod; } as;
};
```

`sizeof(Value)` = 16 字节（4 type + 4 pad + 8 union）。**这个布局可以直接被机器码使用**——机器码按 `+0` 读 type、`+8` 读 payload，与 C 侧完全一致，零重写。

取舍：

| 方案 | 优点 | 缺点 | 对 Siu |
|---|---|---|---|
| **直接用现有 16B Value**（推荐 M0–M3） | 与 C 侧 stdlib/mod_* 零摩擦；`value_retain/release` 可直接 `call` 到现有 C 函数 | 每条指令要读 type tag 做分派；栈上占 16B | **首选**：M0–M3 全程复用，内建函数桥接成本最低 |
| NaN-boxing（8B 装下所有值） | 栈上省一半；标签判断走位运算 | 要重写 `value.c` 全部 146 个内建函数的取数路径；Str/List/Map 指针要重新对齐 | M4 优化阶段再考虑，**不要**在 M0 碰 |
| 指针 tagging（低位 2 bit 装 tag） | 整数用小整数优化 | Siu 有 int64/float64 两种数值，tagged pointer 装不下完整 int64，要拆箱到内存 | 不推荐 |

**结论**：M0–M3 直接搬 16B `Value` 到生成代码的栈上；type 在 `+0`，payload 在 `+8`。

### 2.3 闭包与上值（`src/vm.c:512-530, 601`）

现状模型：
- `Closure { int rc; Proto* proto; Cell** upvals; int nupvals; NativeEntry* native; }`（`value.h:71-77`）
- `Cell { int rc; Value v; }` —— 堆上 box，捕获的局部变量一旦被内层函数引用，就由 `OP_NEWCELL` 装箱成 `Cell*`。
- `OP_LOAD_UPVAL i`：从 `closure->upvals[i]` 读 `Cell->v`，push 到栈。
- `OP_STORE_UPVAL i`：pop 写回 `Cell->v`，并负责 release 旧值。

机器码落点：
- `OP_MAKE_CLOSURE`：`call closure_new(proto, nupvals)`（直接复用 C 函数，地址从常量池取）；把当前帧里被捕获的局部槽**就地装箱**（`OP_NEWCELL` 已在字节码层做过），把 `Cell*` 数组填进 closure。
- `OP_LOAD_UPVAL`：`mov rax, [r14 + off_upv]; mov rax, [rax]; mov [rsp+...], rax`（Cell→v 的解引用是一次额外内存间接，**这是闭包性能瓶颈，不是正确性风险**）。
- 关键正确性点：**`Cell` 的 rc 语义**。`value_release(upval[i]->v)` 必须在 closure 被 release 时统一走 `closure_release`（`value.c:270-280` 已经实现），生成代码不要自己再 `decref Cell->v`，否则双重释放。

### 2.4 引用计数 / 生命周期

Siu 是手动 refcount，没有 GC。生成器必须在**每条可能产生临时值的指令后**插入 incref/decref 调用：

| 时机 | 动作 |
|---|---|
| `OP_CONST` 把常量 push 到栈 | 常量池里的 Value 已经是 owned，**push 时必须 `value_retain`**（因为栈槽会被后续 pop 释放） |
| `OP_POP` | `value_release(stack_top)` |
| 二元运算 `OP_ADD` 产生新值 | 新值 rc=1；弹出的两个操作数 `value_release` |
| `OP_CALL` 返回 | 返回值 push 前 retain；被调方栈帧在 epilogue 统一 release 局部 |
| 异常路径（除零 E0502、类型错 E0501） | **这是最容易漏的**：VM 现状是在 `case OP_DIV` 里检测到除零后 `goto` 统一错误清理路径，把栈上残留 Value 全部 release。生成器必须为每个可能抛错的基本块**在边缘插入 cleanup landing pad**，否则一旦走 E05xx 分支，栈上 16B Value 全泄漏 |

**强约束**：生成器的 cleanup 路径不能用 C 侧 `longjmp`（那会绕过生成代码的栈帧管理）。建议用「错误码返回 + 显式分发」：每条内建调用返回 `Status`，生成代码检查 `rax != 0` 就跳到当前函数的 cleanup 块，cleanup 块按栈槽位图逐个 `value_release`，最后 `jmp vm_error_exit`。

### 2.5 146 个内建函数的调用约定

现状（`stdlib.h:18-41`）：

```c
typedef Status (*NativeFn)(NativeCall *c);
struct NativeCall { VM* vm; int argc; const Value* argv; Value* ret; const Span* span; ... };
```

每个内建函数签名统一是 `Status fn(NativeCall*)`。**这是好消息**：生成器不用为 146 个函数各写一套 calling convention shim，只需要：

1. 在常量池里放一张 `NativeEntry* builtins[12]`（全局内建，`OP_LOAD_BUILTIN` 用）和 `NativeEntry* modules[17][...]`；
2. `OP_CALL` 遇到 `Closure->native != NULL` 时：
   - 在栈上构造一个 `NativeCall` 局部结构体（vm=R14, argc, argv=栈参数区指针, ret=输出槽, span=当前 span 表项指针）；
   - `call native->fn`（从 closure 结构体里取指针，是间接调用）；
   - 检查返回 Status：非 0 → 走 cleanup + `vm_set_error`；0 → 把 `ret` 值 retain 后 push。

**动态 vs 静态链接**：M0–M3 直接复用 `runtime/siurt_image.bin` 里已经编译好的 146 个 C 函数（与路线 B 同一个镜像），只是 `.text` 里多了一段「生成的 x64 胶水代码」在调它们。**不需要**动态链接，也不需要重做导入表。M4 才考虑是否把热点内建（`str_concat`、`list_push`、`map_set`）用生成代码内联掉。

### 2.6 控制流

字节码跳转是 `int32_t operand`（目标指令下标）。机器码侧：

- **回填**：生成 `JMP rel32`/`Jcc rel32` 时先写占位 0，把 `(jump_offset_label, patch_site)` 压栈；当前 proto 全部生成完后统一回填。
- **放宽**：x64 的 `Jcc` 只有 rel8/rel32 两种（不像 x86 有 rel16）。如果两个基本块距离超过 rel32（2 GB），几乎不可能——单个 proto 的机器码体积不会超过 MB 级。**不需要**两阶段放宽。
- `break`/`continue`：字节码层已经编译成绝对跳转目标（compiler.c 负责），生成器只是翻译，不需要重新做 liveness。
- 短路 `&&`/`||`：compiler 已经生成 `JUMP_IF_FALSE`/`JUMP_IF_TRUE`，生成器直接翻译成对应 x64 条件跳转。
- 循环：`OP_ITER_NEW`/`OP_ITER_NEXT`（`vm.c` 里有对应 case）需要保留迭代器对象（list/map/string range），机器码侧把迭代器指针放栈槽，每次 `OP_ITER_NEXT` 调 C 侧 `iter_next`。

### 2.7 错误与栈回溯

项目第一优先级是「工业级诊断」。生成器必须保留：

1. **Span 表**：每个 proto 的 `Insn.span` 下标在生成时记录到一张并行数组 `insn_to_pc[]`（字节码 pc → 生成代码的 RVA）。运行时出错，根据当前 RVA 二分查这张表，反查 span 下标，再走现有 `diag_render_one`。
2. **调用栈**：生成代码每次 `call SiuFunction` 都压一个帧描述符（`Proto*` + 返回 RVA + 文件名/行号通过 span 表查）。`vm_error_exit` 时遍历这个帧栈渲染 `= stack trace:`。
3. **E 码对齐**：所有 E 码（E0501 类型错、E0502 除零、E0515 参数错、E0520 移位越界……）的触发点**直接调现有 C 函数**（`errors.c` 里已经有完整渲染），不要在生成代码里重写字符串。
4. **x64 SEH `.pdata/.xdata` 是否必须**：**必须**。Windows loader 在 DEP 下要求每个可执行函数都有 RUNTIME_FUNCTION 表项，否则未处理异常直接崩溃而不是走你自己的错误路径。gcc 已经在 runtime 镜像里生成了 `.pdata`/`.xdata`；生成器追加的 `.text` 也要在 `.pdata` 里登记每个 proto 对应的 RUNTIME_FUNCTION（即使它不用 SEH 展开，也要登记一条 `UNWIND_INFO`）。**这是 M0 就会撞上的硬门槛**：hello.exe 现在能跑是因为整个 `.text` 都是 gcc 生成的、有 `.pdata`；一旦你追加一段手写机器码而不登记 `.pdata`，Windows 装载器不会拒绝（`.pdata` 缺失只在异常发生时才崩），但任何一次内存访问违规都会变成「无提示退出」——直接违反「绝不静默」。

### 2.8 PE 写出

真代码生成的 PE 与路线 B 的差异：

| 项 | 路线 B（现状） | 路线 A（真生成） |
|---|---|---|
| `.text` 内容 | 整段 runtime 镜像 `.text`（164 KB C 代码） | runtime 镜像 `.text` **仍在**（因为还要调 146 个内建 + vm_error + diag），**追加**用户 proto 生成的 x64 函数 |
| `.siud` 载荷 | 完整 `.siuc` 字节码 + 源码包 | **可选**：M0–M3 仍保留 `.siuc` 用于诊断；M4 可以把 span 表单独打包，字节码本身可以不内嵌（但调试期建议保留） |
| 入口点 | `mainCRTStartup` → `rt_main` → `vm_run` 解释循环 | `mainCRTStartup` → `rt_main` → **新的 `jit_run`**：构造 Program → 对每个 proto 调 `jit_compile(proto)` 得到函数指针 → `call entry_fn` |
| 导入表 | kernel32（GetStdHandle/WriteFile/...） | 相同，**不需要新增** |
| 重定位 | 关闭 ASLR 省掉 | 同上；生成代码用 RIP-relative 寻址 + 固定 ImageBase，同样不需要 `.reloc` |
| `.text` 权限 | RX（已由 gcc 设置） | 追加节必须也设 `IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ` |
| ASLR/DEP | DEP 开、ASLR 关 | 同左；M4 再考虑开 ASLR + 补 `.reloc` |
| 图标/版本资源 | 无（gcc 默认不嵌） | 同现状；要加是独立工作，不属于本路线 |

**关键取舍**：路线 A **不能扔掉 runtime 镜像**。146 个内建函数、diag 渲染、hashmap/list/str 实现、UTF-8、json 全部在 C 侧。扔掉它们等于重写标准库——那是另一个项目。路线 A 的真实形态是「**在 runtime 镜像旁边追加一段生成的 x64 胶水，胶水负责 Siu 函数体的控制流与值栈，遇到内建就 call 进 C 侧**」。

### 2.9 与现有 `run --bc` / `build --emit=both` 的兼容

建议 CLI 形态（**本文只是建议，不在本包实现**）：

```
siu build app.siu --emit=both            # 默认：同时出 app.siuc + app.exe（路线 B，现状）
siu build app.siu --emit=exe             # 路线 B 产物（不变）
siu build app.siu --emit=jit             # 新：走代码生成后端，产出 app.exe'
siu build app.siu --emit=jit --keep-bc   # JIT 产物里仍内嵌 .siuc 用于诊断（M0–M3 默认）
```

- **双后端共存**：`vm_run`（解释）与 `jit_run`（生成）共享同一个 `Program`/`Proto`/`Value`/`diag` 数据结构，只是执行入口不同。
- **差分测试是验收核心**：同一份 `.siuc`，分别用 `vm_run` 和 `jit_run` 跑，stdout/stderr/退出码/诊断码必须逐字节一致。这是 M0–M4 每个里程碑的硬判据。
- `--emit=exe` 默认走哪条：**M0–M3 期间仍默认走路线 B**（已验收），`--emit=jit`  opt-in；M4 全语料 + 146 套件差分通过后，再讨论是否切换默认。

---

## 3. 风险矩阵

| # | 风险 | 严重度 | 可能性 | 触发条件 | 缓解 | 可观测信号 |
|---|---|:-:|:-:|---|---|---|
| R1 | **ABI 错位导致静默错值**（比如把第 5 个参数当成第 4 个传） | 高 | 中 | 生成器漏了 shadow space，或参数数组布局与 NativeCall 预期不一致 | 每条 call 前用 `int3` 断点在调试版单步；差分测试兜底 | 差分测试输出差异；用 `printf` 在 C 侧打印 argc/argv |
| R2 | **栈 16 字节对齐错误导致随机崩溃**（尤其 SSE 指令 `movaps`） | 高 | 高 | prologue 的 `sub rsp, N` 算错 N，或 call 后忘记补 shadow space | prologue 模板固定化，单测 `return 42` 时在函数末尾 `rsp` 应当回到入口值 | 在 Siu 里跑 `let x = 1.0 + 2.0`（触发 SSE）；M0 就加这个用例 |
| R3 | **refcount 泄漏**（异常路径漏 release） | 高 | 高 | 某个 E05xx 分支没有走统一 cleanup，栈上 Value 没 release | cleanup landing pad 由生成器在每个 throw 边缘自动插入；`value.c` 加泄漏计数器（debug 版） | 146 套件里 `os.run` 反复调用内存不增长；debug 版 `vm_free` 时打印残留 rc |
| R4 | **双重释放**（closure_release 已 release upval cell，生成代码又 release 一次） | 高 | 中 | 生成器对 upval 语义理解错 | 严格复用 `closure_release`，生成代码不直接碰 `Cell->v` 的 rc | ASAN / 用 `_CrtSetDbgFlag` 检测；M2 闭包用例必跑 |
| R5 | **内建函数 ABI 不匹配**（NativeCall 字段顺序错） | 中 | 高 | 生成器构造 NativeCall 时字段填错 | M2 第一个用例就是 `print(1)`，直接打 STDERR；失败立刻可见 | stdout 为空或乱码；`nat_get_int` 拿到野指针 |
| R6 | **跳转偏移错误**（回填时算错 rel32） | 中 | 中 | 基本块增长后没重算；rel8 装不下时没升级到 rel32 | 先生成到内存缓冲区，两遍扫描（first pass 记录 label 位置，second pass 回填） | 程序跳飞、`0xc0000005`；差分测试立刻爆 |
| R7 | **PE 不可加载**（`.pdata` 没登记生成函数） | 高 | 高 | 生成的 `.text` 函数没在 `.pdata` 里加 RUNTIME_FUNCTION | 生成器追加代码时同步追加 `.pdata` 表项；用 `LoadLibrary` 在测试里验证 | `0xc000007b` / 装载器直接拒绝；Windows 事件日志 |
| R8 | **杀软误报**（手写 x64 + 无签名 + 关 ASLR） | 中 | **高** | 生成的 `.text` 节包含 RIP-relative call 到内存分配函数，行为像 shellcode | M4 阶段补 `.pdata`、开 ASLR、加版本资源、用 signtool 签名；保留路线 B 作为分发兜底 | VirusTotal 多引擎报毒；客户机器 Defender 拦截 |
| R9 | **调试不可用**（没符号、没 DWARF） | 中 | 高 | 生成代码没有 `.pdata`  unwind、没有行号映射 | M0 就把 `insn_to_pc` 表和 span 表打包进 `.rdata`；WinDbg 能看到栈回溯 | 崩溃时只有 `(executable!+0x1234)` 没人懂 |
| R10 | **与 146 套件不兼容**（某个内建依赖 VM 内部状态，生成代码没设） | 高 | 中 | 例如 `mod_test.c` 的 `assert_eq` 依赖 `vm->test_count`；`mod_diag.c` 依赖 `vm->diags` | 生成器在 `jit_run` 入口完整 `vm_new`，把 VM* 放 R14 常驻；所有内建拿到的是同一个 VM | 跑 `tools/verify.ps1` 的 146 套件；差分测试逐函数跑 |
| R11 | **`.pdata`/`.xdata` 与 gcc 生成的冲突** | 中 | 低 | 追加的 RUNTIME_FUNCTION RVA 区间与既有节重叠 | 新节单独放 RVA 区间（在 `.siud` 之后再加一个 `.textj`），不与原 `.text` 重叠 | 装载器报 `0xc0000005` 异常时不崩溃但栈回溯丢帧 |
| R12 | **MZ/PE 头被误改**（pe.c 现有补丁逻辑被新代码破坏） | 中 | 低 | 生成器改 SizeOfImage 时把路线 B 用的 `.siud` 挤掉 | 路线 B 代码路径单测保留；`--emit=both` 仍产出老格式 | G12–G15 门测试回归 |
| R13 | **栈溢出**（生成代码没有 guard page） | 中 | 中 | 递归深度超过默认 1 MB 栈 | 复用 gcc 运行时的栈保护；`examples/stack_error.siu` 已有用例 | 递归 10 万层崩溃；与 VM 后端行为对齐 |
| R14 | **浮点 NaN/负零差异**（x64 FPU 状态与 C 编译器不同） | 低 | 低 | MXCSR 默认值不一致 | 入口显式 `stmxcsr` 设成与 gcc 相同 | `0.0` 与 `-0.0` 比较差异；`Math.sqrt(-1.0)` |

---

## 4. 里程碑与验收

每个里程碑的硬判据：**同一份 `.siuc`，VM 后端与 JIT 后端的 stdout / stderr / 退出码 / 诊断码逐字节一致**。差分脚本框架已存在（`tools/siuc_diff.py`、`build/siucdiff_*.txt` 是现成范式）。

| 里程碑 | 范围 | 通过判据（可观测） |
|---|---|---|
| **M0 常量函数** | `return 42`；`println("hi")`；不做任何算术 | 产出 exe 能跑；objdump 反汇编入口看到 `mov eax, 2A; ret` 形状的生成代码（不是 CRT 直达 rt_main）；差分 hello.siu stdout/stderr/exit 一致；`.pdata` 已登记新函数 |
| **M1 算术/局部/分支** | `+ - * / %`、int/float、`if/else`、`while`、`break/continue`、局部变量 | examples/vars.siu, ifelse.siu, whileloop.siu, forloop.siu 全部差分一致；栈对齐用例 `1.0 + 2.0` 通过；除零走 E0502 且 stderr 与 VM 后端逐字节一致 |
| **M2 函数调用与内建** | 用户函数定义/调用/递归；`print`/`println`/`str`/`int`/`len` 等 12 个全局内建；闭包雏形 | examples/recursion.siu, closure.siu 差分一致；146 套件里 global 部分（12 个）全过；NativeCall 桥接单元测 |
| **M3 闭包/list/map/字符串** | 完整闭包 + upval；`list`/`map` 字面量与索引；字符串拼接/相等；17 个模块的 134 个内建 | examples/listmap.siu, mathstr.siu, jsonrw.siu 差分一致；**146 套件全量**（tools/verify.ps1 的 stdlib 部分）逐字节差分通过；refcount debug 版零泄漏 |
| **M4 全语料 + fuzz** | 所有 examples/ + tests/ + fuzz 套件；`--emit=jit` 作为可选默认 | fuzz 100 万次随机程序两后端 exit code 一致；杀软测试（VirusTotal 30+ 引擎零报毒）；与路线 B 产物尺寸对比（预期 JIT 产物比路线 B 大 10–30%）；M4 结束才讨论是否切换默认 emit |

**不做的事**：M0–M3 不做内联缓存、不做逃逸分析、不做 NaN-boxing、不做尾调用优化。这些是 M5+ 的优化，不是正确性门槛。

---

## 5. 「什么是假实现」清单（壳冒充识别）

以下任何一条命中，即判定为「用壳冒充代码生成」，**不接受**：

| # | 假做法 | 识破检查 |
|---|---|---|
| F1 | 自解压后 `CreateProcess` 调 `siu.exe` | 反汇编 `.text`：不得有 `call CreateProcessW` 指向 siu.exe 路径；`strings hello.exe` 不得出现 `siu.exe`（现状是 0，保持）；把 exe 拷到空目录 + 清空 PATH 后必须仍能跑（G13 已经在做） |
| F2 | 把 `siuc`/`siu.exe` 塞进资源段，运行时释放到临时文件再调用 | `.siud` 节里不得出现完整 PE 头 `MZ`；临时目录 `%TEMP%` 不得有释放出来的 exe；objdump 入口不得是 `mainCRTStartup` → `rt_main` → `vm_run` 直达 |
| F3 | 只把 header 改成 MZ，但入口仍跳进 rt_main 的解释循环 | **当前路线 B 就是这种**（入口 RVA=0x105f 与 runtime 镜像逐字节相同）。真代码生成的硬指标：**入口链最终必须 `call` 一段不属于 gcc 编译产物的新代码**；objdump 里要能看到 `call 0x1400XXXXX` 跳到一个 `.text` 节尾部或新节、且该地址附近的指令模式不是 C 编译器输出（无 prologue 框架、无 `__chkstk`、无 SEH unwind 到 CRT） |
| F4 | 把 Siu 源码喂给 gcc/clang 编译 C 代码后打包，宣称「Siu 代码生成」 | 反汇编入口函数不得包含 libgcc/CRT 的 C 运行时初始化路径以外的东西；`.text` 里不得有 `main(int argc, char**)` 的 C 语义；字符串里不得出现 Siu 源码原文（除非在 `.siud` 诊断包内）；**真 JIT 生成的指令是从 `Insn[]` 流翻译出来的，体积与函数字节码长度成正比**，不是与源码文本长度成正比 |
| F5 | 把字节码解释器改个名，加一段「看起来像机器码」的 NOP 填充 | objdump 反汇编入口函数，指令数必须与该 proto 的 `ncode` 有对应关系（每条字节码约翻译 3–10 条 x64 指令）；不得出现大段 `90 90 90` |
| F6 | 用 `system("gcc ...")` 在运行时编译用户 C 代码 | 运行时不得派生任何编译器进程；`strings` 不得出现 `gcc.exe`/`cc1.exe`/`ld.exe` 路径（现状 `gcc` 出现 26 次是 DWARF 串，不是运行时调用——要在 M0 里验证这一点） |
| F7 | 只生成 `return 42` 这一个用例的机器码，其他用例仍走解释器 | 差分测试必须跑全语例；生成代码节大小必须随用户程序复杂度增长（hello vs perf1000 的 `.textj` 节大小要有显著差异） |

**最硬的识破手段**：
1. `objdump -d` 反汇编 `.text` 节尾部（或新节 `.textj`），找一段**没有符号名、不在 `siurt_image.bin` 里出现**的指令序列；
2. 用 `objdump -D -b binary -m i386:x86-64` 对比 `siurt_image.bin` 与 `hello.exe` 的 `.text`：真正的代码生成会在 `.text` 末尾或新节出现「差集」；
3. 改一行 Siu 源码（比如 `return 42` → `return 43`），重新 build，反汇编产物：**生成的 x64 里 `mov eax, 0x2a` 必须变成 `mov eax, 0x2b`**。这是不可伪造的证据。

---

## 6. 工作量与不可行边界

### 6.1 人日估算（依据）

| 模块 | 估算 | 依据 |
|---|---:|---|
| x64 编码器（长度前缀、ModR/M、SIB、rel32 回填） | 5–8 人日 | 参考：手写 x64 编码器通常 1500–2500 行 C；不依赖外部库（不引入靠 NASM） |
| M0：常量 + println + PE 写出追加节 | 5 人日 | 含 `.pdata`/`.xdata` 注册、栈对齐模板、与 pe.c 对接 |
| M1：算术/分支/循环 | 8–10 人日 | 含 48 条字节码里约 20 条翻译；错误 cleanup landing pad |
| M2：函数调用 + NativeCall 桥接 + 12 全局内建 | 10–15 人日 | 含闭包 NewCell/GetUpval/SetUpval 翻译 |
| M3：17 模块 134 内建 + list/map/string 全量 | 15–20 人日 | 主要工作量在差分测试修复，不是编码本身 |
| M4：全语料 + fuzz + 杀软 + 尺寸 | 10–15 人日 | fuzz 框架已有；杀软是不可控外部变量 |
| **合计** | **约 55–75 人日**（≈ 11–15 周单人） | 对照：路线 B 的 pe.c + rt_main.c + build_runtime.bat 总量约 1000 行、5 人日；路线 A 是其 10 倍量级 |

轮次估算（按并行子代理节奏）：M0–M1 约 15–20 轮，M2 约 15 轮，M3 约 20–30 轮，M4 约 15–20 轮。

### 6.2 本轮做不到什么（诚实边界）

1. **本包不改任何 `src/`**：所有设计停留在本文档；不写 `src/jit.c`、不动 `pe.c`、不动 `vm.c`。需要后续包立项实现。
2. **不实测 x64 编码器**：本文档的 ABI 数字（shadow space 32B、栈 16B 对齐、非易失寄存器清单）来自 Win64 ABI 规范与 gcc 现有产物，没有在本包里写一个最小编码器去验证「生成的 mov eax,42; ret 真的能跑」。这个验证是 M0 第一个任务。
3. **量化体积对比**：本文的 `.text` 164 KB / `.siud` 887 B 数字来自 `hello.siu`；与 perf1000 等大程序的体积对比由另一个并行包「当前 exe 体积/节表量化取证」负责，本文不重复测量。若数字冲突，以实跑为准。
4. **杀软误报实测**：M4 才做，本轮无法预测。
5. **Linux/其他平台**：本文只讨论 Windows PE32+。Siu 已有 `platform_posix.c`，但真代码生成在 ELF 下需要另一套 `.eh_frame`/PT_LOAD 处理，不在本文范围。
6. **不做 NaN-boxing / JIT 内存可执行权限**（`VirtualAlloc(PAGE_EXECUTE_READWRITE)`）：那是运行时 JIT 的形态；本文假设是 `siu build` 期 AOT 生成、产物里直接是 `.text` 节。运行时 JIT 是另一条路线，本文不展开。

---

## 7. 对后续包的请求

- 若要立项 M0，请新建 `src/jit.c` + `include/siu/jit.h`，**不要**改 `vm.c` 的既有 switch 路径；入口点在 `rt_main.c` 里加一个 `--emit=jit` 分支即可。
- 需要在 `tools/` 加一个 `tools/jit_diff.ps1`：同一份 `.siuc` 分别喂 `vm_run` 与 `jit_run`，比对 stdout/stderr/exit code。
- `.pdata` 注册是 M0 第一个会踩的坑，建议 M0 第一个 commit 就只做「登记一个空函数」并确认 exe 能跑，再填函数体。
- 本包所有取证产物在 `build/native_design/` 与 `build/native_design_tmp/`，后续包可直接复用 `pe_probe.py` 做回归对比。
