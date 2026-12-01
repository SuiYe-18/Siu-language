# Siu 自举与 Token 规范（v0.1.0）

> 本文件是 `siu tokens` 子命令、平台抽象层（PAL）与 stage0→stage1 自举路线的硬契约。
> 与 `docs/02`（语言规范）、`docs/07`（C 实现约定）冲突时，以 `docs/02`/`docs/07` 为准；
> 本文件只补"机器可读的 token kind 字符串"与"自举路线"，不改语言语义。

---

## 1. 稳定 Token Kind 表

下表是 `siu tokens --json` 输出中 `kind` 字段的**唯一允许取值**。
这些字符串是机器可读契约：测试套件、编辑器语法高亮、外部工具都按字符串比对。
**不得改名、不得新增别名、不得按上下文产生不同字符串**。
C 侧枚举名 `TK_*`（见 `src/lexer.h`）是内部实现，不对外；下表的字符串才是对外契约。

### 1.1 特殊 token

| kind 字符串 | 原文 / 显示 | 说明 |
|---|---|---|
| `EOF` | `<eof>` | 输入结束；`text` 为空串 |
| `ERROR` | `<error>` | 词法错误已记入 DiagList，token 仍产出供解析器同步恢复 |
| `NEWLINE` | `<newline>` | 源码中的换行（`\n` 或 `\r\n`）；分号规则见 `docs/02 §2.6` |

### 1.2 字面量与标识符

| kind 字符串 | 原文示例 | 可作标识符？ | 说明 |
|---|---|---|---|
| `IDENT` | `foo`、`_x`、`a1` | 是 | `[A-Za-z_][A-Za-z0-9_]*`，长度 ≤ 255；中文/Unicode 报 `SIU-E0101` |
| `INT` | `42`、`0xFF`、`0b1010`、`1_000_000` | 否 | int64；溢出报 `SIU-E0108` |
| `FLOAT` | `3.14`、`1e9`、`2.5E-3` | 否 | IEEE-754 double |
| `STR` | `"hello"`、`'x'` | 否 | 双/单引号语义相同；转义见 `docs/02 §2.4`；`text` 为**原文**（含引号与转义），解码后的值在 `value` 里，不在 JSONL 输出 |
| `LIT_TRUE` | `true` | **否**（保留字，作标识符报 `SIU-E0207`） | 布尔字面量 |
| `LIT_FALSE` | `false` | **否** | 布尔字面量 |
| `LIT_NIL` | `nil` | **否** | 空值字面量 |

### 1.3 13 个关键字（逐个列，与 `docs/02 §1` 原文一致）

| # | kind 字符串 | 原文 | 可作标识符？ |
|---|---|---|---|
| 1 | `KW_LET` | `let` | 否 |
| 2 | `KW_FN` | `fn` | 否 |
| 3 | `KW_IF` | `if` | 否 |
| 4 | `KW_ELSE` | `else` | 否 |
| 5 | `KW_WHILE` | `while` | 否 |
| 6 | `KW_FOR` | `for` | 否 |
| 7 | `KW_IN` | `in` | 否 |
| 8 | `KW_RETURN` | `return` | 否 |
| 9 | `KW_BREAK` | `break` | 否 |
| 10 | `KW_CONTINUE` | `continue` | 否 |
| 11 | `KW_IMPORT` | `import` | 否 |
| 12 | `KW_EXPORT` | `export` | 否 |
| 13 | `KW_AS` | `as` | 否 |

### 1.4 逻辑运算符（保留字，非 13 关键字之一）

| kind 字符串 | 原文 | 可作标识符？ |
|---|---|---|
| `OP_AND` | `and` | 否（`SIU-E0207`） |
| `OP_OR` | `or` | 否 |
| `OP_NOT` | `not` | 否 |

### 1.5 算术与拼接运算符

| kind 字符串 | 原文 | 说明 |
|---|---|---|
| `OP_PLUS` | `+` | 二元加；一元 `+` 不存在（`SIU-E0201`） |
| `OP_MINUS` | `-` | 二元减 / 一元负 |
| `OP_STAR` | `*` | 乘 |
| `OP_SLASH` | `/` | 除（永远返回 float） |
| `OP_PERCENT` | `%` | 取余 / fmod |
| `OP_DOTDOT` | `..` | 字符串拼接 |

### 1.6 比较运算符

| kind 字符串 | 原文 |
|---|---|
| `OP_EQ` | `==` |
| `OP_NE` | `!=` |
| `OP_LT` | `<` |
| `OP_LE` | `<=` |
| `OP_GT` | `>` |
| `OP_GE` | `>=` |

### 1.7 位运算符（新增，6 个稳定 kind）

这六个是**运算符标点，不是关键字**（见 `docs/02 §1` 关键字预算与 §3.6 位运算）；词法层产出独立 token，不占用 13 个关键字。

| kind 字符串 | 原文 | 说明 |
|---|---|---|
| `BITAND` | `&` | 按位与（二元，左结合） |
| `BITOR` | `\|` | 按位或（二元，左结合） |
| `BXOR` | `^` | 按位异或（二元，左结合） |
| `BNOT` | `~` | 按位取反（一元，右结合） |
| `SHL` | `<<` | 左移（二元，左结合；两个字符） |
| `SHR` | `>>` | 算术右移（二元，左结合；两个字符） |

### 1.8 赋值与逻辑非

| kind 字符串 | 原文 | 说明 |
|---|---|---|
| `OP_ASSIGN` | `=` | 赋值（不是比较） |
| `OP_BANG` | `!` | 逻辑非，与 `not` 等价 |

### 1.9 标点

| kind 字符串 | 原文 |
|---|---|
| `PUNC_LPAREN` | `(` |
| `PUNC_RPAREN` | `)` |
| `PUNC_LBRACKET` | `[` |
| `PUNC_RBRACKET` | `]` |
| `PUNC_LBRACE` | `{` |
| `PUNC_RBRACE` | `}` |
| `PUNC_COMMA` | `,` |
| `PUNC_SEMI` | `;` |
| `PUNC_COLON` | `:` |
| `PUNC_DOT` | `.` |

> 注意：`.` 既是字段访问标点，也是浮点字面量的一部分。
> 词法规则：`1.` 与 `.5` 不合法（`SIU-E0104`），所以 `.` 单独出现必为 `PUNC_DOT`；
> `3.14` 整体被 `TK_FLOAT` 吞掉，不会切成 `INT(3)`+`DOT`+`INT(14)`。

### 1.10 注释与空白

注释**不产出 token**，也不出现在 `siu tokens` 输出里。词法器跳过：

- `// ...` 行尾（`docs/02 §2.1`）
- `# ...` 行尾（Lua 风格，`docs/02 §2.1`）
- `/* ... */` 块注释，**不嵌套**；未闭合报 `SIU-E0105`

空白（空格、Tab、换页）除 `\n` 外不产出 token；`\n` 产出一个 `NEWLINE` token（见 1.1）。
连续多个空白只跳过，不重复产出 token。文件开头的 BOM（`EF BB BF`）被吞掉，不产出 token（`docs/07 §5`）。

### 1.11 kind 字符串总表（便于 grep）

```
EOF ERROR NEWLINE
IDENT INT FLOAT STR LIT_TRUE LIT_FALSE LIT_NIL
KW_LET KW_FN KW_IF KW_ELSE KW_WHILE KW_FOR KW_IN
KW_RETURN KW_BREAK KW_CONTINUE KW_IMPORT KW_EXPORT KW_AS
OP_AND OP_OR OP_NOT
OP_PLUS OP_MINUS OP_STAR OP_SLASH OP_PERCENT OP_DOTDOT
OP_EQ OP_NE OP_LT OP_LE OP_GT OP_GE
BITAND BITOR BXOR BNOT SHL SHR
OP_ASSIGN OP_BANG
PUNC_LPAREN PUNC_RPAREN PUNC_LBRACKET PUNC_RBRACKET
PUNC_LBRACE PUNC_RBRACE
PUNC_COMMA PUNC_SEMI PUNC_COLON PUNC_DOT
```

共 56 个稳定 kind 字符串。**新增 kind 必须先改本文件并升版本号**，不得在实现里偷偷加。

---

## 2. 位置模型（Span）

与 `src/diag.h` 的 `Span` 结构一一对应（五元组），并继承 `docs/07 §5` 的列号规则：

| 字段 | 类型 | 含义 |
|---|---|---|
| `file` | `const char *`（驻留字符串） | 源码路径；`siu tokens --json` 不输出此字段（命令行只处理一个文件） |
| `line` | `int`（1 基） | 起始行号，第一行是 1 |
| `column` | `int`（1 基） | 起始列号，按**码点**计数，不是字节 |
| `end_line` | `int`（1 基） | 结束行号 |
| `end_column` | `int`（1 基） | 结束列号（**开区间右端**，即 `column + 码点长度`；同一列的空 token 也允许 `end == column`） |

规则（引自 `docs/07 §5`，本节只是复述成可照做的清单）：

1. 源码按 UTF-8 解码；非法字节报 `SIU-E0106`（给字节偏移）。
2. 允许并跳过 UTF-8 BOM（`EF BB BF`）；BOM 不计入任何 token 的位置。
3. 列号按**码点**计数（1 基）：一个汉字 = 1 列，一个 emoji = 1 列，UTF-8 多字节序列算 1 列。
4. 渲染时把 Tab 展开为 **4 空格**后再算显示列；但 `column`/`end_column` 字段本身按"码点列"记录，不做 Tab 展开——展开只发生在 `diag.c` 渲染插入符时。
5. 跨行 token（如多行字符串、未闭合块注释）的 `line != end_line`；`column`/`end_column` 分别落在起止行内。
6. 插入符（`^^^^`）长度 = token 的**码点长度**，不是字节长度；ASCII token 时两者相同。

---

## 3. `siu tokens <file.siu> [--json]` 输出契约

### 3.1 命令行

```
siu tokens <file.siu> [--json]
```

- 位置参数：恰好一个 `.siu` 源文件；多给 → `SIU-E0701`，退出码 64。
- 选项：只认 `--json`；其它 `--xxx` → `SIU-E0701`，退出码 64。
- 未给文件 → `SIU-E0702`，退出码 64。
- 文件不存在/不可读 → `SIU-E0601`，退出码 66（与 `docs/01 §5` 退出码表一致）。
- 文件存在但读失败（权限/IO）→ `SIU-E0602`，退出码 74。

### 3.2 `--json` 模式

输出到 **stdout**，UTF-8 **无 BOM**，每行一个 JSON 对象（JSONL），最后一行以 `\n` 结尾。
字段顺序**固定**如下（任何重排都视为契约破坏）：

```json
{"kind":"KW_LET","text":"let","line":1,"column":1,"end_line":1,"end_column":4,"offset":0}
{"kind":"IDENT","text":"x","line":1,"column":5,"end_line":1,"end_column":6,"offset":4}
{"kind":"OP_ASSIGN","text":"=","line":1,"column":7,"end_line":1,"end_column":8,"offset":6}
{"kind":"INT","text":"42","line":1,"column":9,"end_line":1,"end_column":11,"offset":8}
{"kind":"NEWLINE","text":"\n","line":1,"column":11,"end_line":2,"end_column":1,"offset":10}
{"kind":"EOF","text":"","line":2,"column":1,"end_line":2,"end_column":1,"offset":11}
```

字段定义：

| 字段 | 类型 | 说明 |
|---|---|---|
| `kind` | string | 见 §1 总表，必为 56 个之一 |
| `text` | string | token 原文（JSON 转义后）；`EOF` 为空串 `""`；`NEWLINE` 为 `"\n"`；`STR` 含首尾引号与原始反斜杠（不解码转义） |
| `line` | int | 1 基起始行 |
| `column` | int | 1 基起始列（码点列） |
| `end_line` | int | 结束行 |
| `end_column` | int | 结束列（开区间右端） |
| `offset` | int | 自文件起始（BOM 之后）的**字节偏移**，指向 token 第一个字节；`EOF` 的 `offset` = 文件字节长度 |

> 本轮新增六个位运算符 kind（`BITAND`/`BITOR`/`BXOR`/`BNOT`/`SHL`/`SHR`，见 §1.7）的 `text` 字段即其原文：`&`、`|`、`^`、`~`、`<<`、`>>`（`<<`/`>>` 为两个字符，`end_column - column == 2`）。本 `--json` 契约（字段顺序、JSONL 格式、退出码 0/64/65/66/74、错误处理）**不因新增这 6 个 kind 而改变**；`siu tokens --json` 仍按原契约逐行输出，只是 `kind` 取值集合从 50 扩到 56。

错误处理：

- 词法错误（`ERROR` token）仍照常输出该 token 行；错误详情走 **stderr** 的 DiagList 渲染（与其它子命令同一套），退出码 65。
- 即使有词法错误，stdout 仍输出完整 token 流（直到 EOF），不中途截断。
- 读取文件失败时 stdout 不输出任何 token 行，错误走 stderr，退出码 66 或 74。

### 3.3 非 `--json` 模式

输出到 stdout，人读格式，每行一个 token：

```
KW_LET        "let"        @ 1:1-1:4   (off=0)
IDENT         "x"          @ 1:5-1:6   (off=4)
OP_ASSIGN     "="          @ 1:7-1:8   (off=6)
INT           "42"         @ 1:9-1:11  (off=8)
NEWLINE       "\n"         @ 1:11-2:1  (off=10)
EOF           ""           @ 2:1-2:1   (off=11)
```

列宽对齐仅作人读用途，**不是机器契约**；外部工具必须用 `--json`。

### 3.4 与 `docs/01 §5` 的核对

`docs/01 §5` 已列出 `siu tokens <file.siu> [--json]`，与本文件 §3.1 完全一致：
位置参数、`--json` 选项、退出码（64/65/66/74）均不冲突。
本文件不修改 `docs/01`；如未来 `docs/01` 变更 `tokens` 子命令签名，必须回头改本节。

---

## 4. Token 层与 AST / 诊断的边界

1. **词法器不做任何语义判断**：
   - 不判断 `let` 是否被用作标识符（那是 resolver 的 `SIU-E0301/E0302`）；
   - 不判断 `+` 两侧类型（那是 VM 的 `SIU-E0501`）；
   - 不判断 `123abc` 是"数字后接标识符"——它在词法层就是 `SIU-E0104`（`docs/02 §2.3` 明确归词法）；
   - 不判断 `..` 与 `.` 的歧义（见 §1.9 注）；
   - 不做分号插入（自动分号），只把换行原样吐成 `NEWLINE`，由 parser 决定语义。

2. **诊断的 Span 指向"最小可解释区间"**：
   - 词法错误（`E0101`–`E0108`）：Span 指向出错的那个字符或那一段 token；例如未闭合字符串的 Span 指向**开引号**（`docs/02 §2.4` 明确）。
   - 语法错误（`E02xx`）：Span 指向触发错误的 token；恢复点由 parser 的同步集决定。
   - 名字/类型错误（`E03xx`/`E05xx`）：Span 指向表达式中**最窄的可解释子树**——例如 `count + " items"` 报类型错误时，主 Span 指向 `count`，次 Span 指向 `" items"`（`docs/02 §9.3` 范例）。

3. **插入符长度 = 码点长度**：见 §2 第 6 条。渲染层不得按字节画插入符。

4. **`token.text` 的生命周期**：C 侧 `Token.text` 指向驻留字符串池（`StrPool`/`SourceSet`），词法器存活期间有效；`siu tokens --json` 在词法器存活期间一次性写完所有行。

---

## 5. Stage 0（C）→ Stage 1（Siu）自举路线

### 5.1 范围定义

- **Stage 0**：当前 C 实现（`src/*.c`，含 146 个标准库函数）。它本身就是"用 C 写的 Siu 编译器 + VM"。
- **Stage 1**：用 Siu 本身重写**前端 + 中端**（lexer、parser、resolver、compiler、bytecode 序列化），产出与 stage 0 完全相同的 `.siuc` 字节码容器。
- **VM 不重写**：stage 1 产出的 `.siuc` 仍由 stage 0 的 `vm.c` 加载执行。自举的目标是"编译器自己能编译自己"，不是"VM 也用 Siu 写"。

### 5.2 阶段划分

| 阶段 | 输入 | 输出 | 判定标准 |
|---|---|---|---|
| S0（当前） | `.siu` 源码 | `.siuc` + 执行结果 | `tools/verify.ps1` 全绿；146 函数全注册 |
| S1a | 用 Siu 重写的 lexer.siu | token 流（JSONL） | 对 `tests/suite/*.siu`，`siu tokens --json` 由 Siu 版 tokenizer 产出的 JSONL 与 C 版**逐行 diff 为空** |
| S1b | Siu 版 parser + resolver | AST（调试用 S-expression 文本） | 对同一批用例，AST 文本与 C 版 `--dump-ast` （待加）逐行 diff 为空 |
| S1c | Siu 版 compiler + bytecode 写 | `.siuc` | 对每个 `examples/*.siu` 与 `tests/suite/*.siu`，Siu 版产出的 `.siuc` 与 C 版产出的 `.siuc` **逐字节一致**（CRC32 相同、魔数相同、版本字段相同） |
| S1d | 用 Siu 版编译器编译 Siu 版编译器自己 | 自举 `.siuc` | 用自举 `.siuc` 再编译同一批 `.siu`，产物与 S1c 逐字节一致（不动点） |

### 5.3 判定标准细节

- **逐字节一致**：`.siuc` 是二进制容器（`docs/05`），S1c/S1d 必须做到 `fc /b` 输出"no differences encountered"。
  - 元数据 JSON 中的时间戳字段（如有）必须在 Siu 版里也写成固定值 `"1970-01-01T00:00:00Z"` 或从命令行传入，否则时间戳会让逐字节比较失败。
- **token 流逐行一致**：JSONL 的字段顺序、空白（JSON 紧凑无空格）、转义规则必须与 C 版完全一致。
- **退出码一致**：Siu 版编译器对错误用例的退出码必须落在 `docs/01 §5` 同一张表上。

### 5.4 自举能力盘点（SH-xx）

下表把 S1a/S1b/S1c/S1d 所需的每一项能力，逐条映射到 `tests/manifest.json` 里真实存在的 146 个函数。
三态：**已有**（直接可用，已写探针跑通）/ **部分**（最接近的函数存在但缺行为，可绕过）/ **缺口**（146 里没有，必须新增）。
机器可读版本：`tests/selfhost/capability_map.json`；一致性校验：`tests/selfhost/check_capability.ps1`（输出 `SELFHOST: 25/25 CONSISTENT`）；真跑证据：`tests/selfhost/run_capability.ps1`（输出落盘 `build/selfhost_run.txt`）。

| ID | 能力需求 | 最接近的现有函数 | 状态 | 缺什么 / 怎么绕 | 阶段 |
|---|---|---|---|---|---|
| SH-01 | 读 .siu 源码全文 | `fs.read_text` (row 85) | 已有 | — | S1a |
| SH-02 | 写文本（JSONL/AST dump） | `fs.write_text` (row 86) | 已有 | — | S1c |
| SH-03 | 命令行参数 | `env.args` (row 117) | 已有 | — | S1a |
| SH-04 | 进程退出码 | `os.exit` (row 129) | 已有 | — | S1a |
| SH-05 | stdout 写一行 | `io.writeln` (row 82) | 已有 | — | S1a |
| SH-06 | 按码点遍历源码 | `str.chars` (row 45) | 已有 | — | S1a |
| SH-07 | 十进制整数字面量 | `str.parse_int` (row 50) | 已有 | — | S1a |
| SH-08 | JSON 紧凑序列化 | `json.stringify` (row 103) | 已有 | 实测输出 `{"b":"x","a":1}` 紧凑无空格 | S1a |
| SH-09 | JSON 反序列化 | `json.parse` (row 102) | 已有 | — | S1b |
| SH-10 | 动态数组（token 流/AST） | `list.push` (row 51) | 已有 | Siu list 无按下标自动扩容，必须 `push`（越界赋值 E0503） | S1b |
| SH-11 | 有序 map（符号表/常量池） | `map.set` (row 76) | 已有 | — | S1b |
| SH-12 | 字符串拼接 | `str.join` (row 37) | 已有 | 也可直接用 `..` | S1a |
| SH-13 | 环境变量 | `env.get` (row 115) | 已有 | — | S1a |
| SH-14 | 路径规范化 | `path.normalize` (row 101) | 已有 | — | S1b |
| SH-15 | 原子写（tmp+rename+remove） | `fs.rename` (row 94) | 已有 | 配 `fs.write_text`/`fs.remove` (93) | S1c |
| SH-16 | UTC ISO 时间戳 | `time.iso` (row 108) | 已有 | — | S1c |
| SH-17 | 内容完整性对照 | `hash.sha256` (row 121) | 已有 | 不是 .siuc 规定的 CRC32；S1c 产物仍须按 docs/05 写 CRC32，但回归比对可用 sha256 | S1c |
| SH-18 | 诊断消息格式化 | `fmt.format` (row 134) | 已有 | — | S1b |
| SH-19 | 整数→十六进制串 | `hash.hex` (row 124) | 已有 | — | S1c |
| SH-20 | 警告输出 | `diag.warn` (row 142) | 已有 | — | S1b |
| SH-21 | 十六进制/二进制字面量 | Siu 语言字面量语法（`docs/02 §2.3`） | 已有（实测 `0xFF==255`、`0b1010==10`、`0x1_2A==298`） | 纠正此前误判：Siu **原本就支持** `0x`/`0b` 字面量，不是"只能十进制"；minisiu 的词法器必须解析这两种前缀（`parse_int` 只吃十进制与本项无关） | S1a |
| SH-22 | 码点↔整数互转（`\u{4E2D}` 转义、列号） | `str.ord` (row 145) / `str.chr` (row 146) | 已有（前置已补齐 → PASS） | 本轮新增 `str.ord(s, i?)->int`（0 基码点索引）与 `str.chr(n)->str`（UTF-8 码点，拒绝代理区/越界）；`str.chars` (row 45) 仍可遍历 | S1a |
| SH-23 | 写任意二进制字节（.siuc 容器） | `fs.write_bytes` (row 144) | 已有（前置已补齐 → PASS） | 本轮新增 `fs.write_bytes(path, list<int>)->nil`：每元素 int 且 0..255（否则 `E0313`），二进制精确写入不走 UTF-8，tmp+rename 原子写（失败 `E0604`） | S1c |
| SH-24 | 位运算（CRC32 查表、小端序列化） | 语言运算符 `& \| ^ ~ << >>` | 已有（前置已补齐 → PASS） | 本轮新增语言位运算符（`docs/02 §3.6`，字节码 42–47 BAND/BOR/BXOR/BNOT/SHL/SHR）：64 位二补数、SHL 溢出高位丢弃、SHR 算术右移、移位量越界 `E0520`；非 int `E0501` | S1c |
| SH-25 | 读任意二进制字节（加载 .siuc 自举） | `fs.read_text` (row 85) | **缺口（stage2 前置，未在 146 内提供）** | `read_text` 只返回 str，二进制含 `0x00` 会破坏字符串。若 stage2 需要 Siu 自解析 `.siuc`，须新增 `fs.read_bytes(path)->list<int>`——**需用户批准，本轮不擅自加第 4 个函数**。证据见 `build\selfhost_sh25_evidence.md`：stage1（minisiu 编译器）只读 `.siu` 文本、只写 `.siuc`，加载与执行由 C 版 VM 完成，故 stage1 不需要它 | S2 |
| SH-26 | **minisiu：stage1 最小编译器**（见 §5.5） | 依赖 SH-22/SH-23/SH-24 全部转 PASS | **进行中**（实现与证据见 `tests\minisiu\`、`build\minisiu\`） | 用 Siu 自己写的最小编译器 `minisiu.siu`；排在"加能力（位运算 + 144–146）+ Windows 工业级门禁"之后启动。不占标准库 146 名额，不新增关键字（仍 13/30） | S1c/S1d |

**盘点结论**：**stage1 硬缺口 = 0**（SH-01..SH-24 全部"已有"，其中 SH-21/22/23/24 本轮实测转 PASS）、stage2 登记缺口 1 条（SH-25 `fs.read_bytes`，阻塞 S1d 自播加载，不阻塞 stage1 编译器）。
**唯一剩余缺口**：
1. **SH-25 二进制字节读**（stage2）——`fs.read_bytes` 仍缺，阻塞"用自举产出的 `.siuc` 再由 Siu 自己加载"；stage1 的 `.siuc` 写出与执行（由 C 版 VM）已完全跑通。

> 旧版本表曾用"建议 issue #150…#156"占位编号；这些编号是拍脑袋的，没有对应真实 issue。本版改用稳定 ID `SH-01..SH-26`，与 `tests/selfhost/capability_map.json` 一一对应，不再依赖外部 issue 系统。SH-26（minisiu）是本轮新增的里程碑，详见 §5.5。

### 5.5 minisiu：stage1 最小编译器（SH-26）

自举目标具体化为 **minisiu**：用 Siu 自己写的最小编译器 `minisiu.siu`。它是一个 `.siu` 源文件（或一组 `.siu` 模块），**其内部实现不得用 C 或外部脚本代替**——minisiu 本身必须是 Siu 代码。

**覆盖范围（最低线）**：词法（`siu tokens` 等价的 token 流）、表达式 / 变量 / 函数 / `if` / `while` / `for` / `import` / `export` 的解析、字节码生成、`.siuc` 容器写出（含 header/payload JSON 与 CRC32）。VM 仍复用 stage 0 的 `vm.c`，不重写。

**行为等价判据（stage1 minisiu vs stage0 `siu.exe`）**：
- 取一组事先约定的 Siu 语料（hello、闭包、循环、跨文件 import、错误用例各至少 1 个），分别用 minisiu 与 C 版 `siu.exe` 编译并执行。
- 两者对同一程序必须：**stdout 一致、退出码一致、诊断码一致**。
- `.siuc` **逐字节相同是加分项，不是硬门槛**；若不同，必须给出**差异白名单**——按字段（如时间戳 `created_at_utc`）或按字节偏移分类列出每一处差异并说明理由，**不许笼统写"行为等价"就算过**。

**固定点判据**：
- minisiu 能编译 `minisiu.siu` 自身（或等价的 stage1 源），产出的 `.siuc` 能被现有 VM 正常执行；
- 再用这个自举产物去编译同一批语料，结果稳定：stage1 → stage1 固定点，两次产物 **SHA256 相同**，或差异全部落在上面那张白名单内。

**排期与前置**：
- minisiu 排在"加能力（位运算 + 标准库 144–146）+ Windows 工业级门禁（G0–G11）"**之后**启动；
- 它的 3 个前置能力缺口就是 **SH-24（位运算）、SH-23（`fs.write_bytes`）、SH-22（`str.ord`/`str.chr`）**——本轮已补齐并转 PASS；
- 补完这三项后**先跑能力门禁**（`tests/selfhost/run_capability.ps1`），全绿再启动 minisiu；
- Linux 仍等云电脑阶段，顺序不变（minisiu 在 Windows 上完成，不依赖 Linux）。

**边界红线**：
- minisiu **不占**标准库 146 的名额——它是 Siu 源码产物，不是新的库函数，不得为它往 `stdlib.c` 注册表加条目；
- 关键字仍 **13/30**（minisiu 是用现有语法写的程序，不引入新关键字）；
- 验收**禁止"只跑 hello 就宣称自举完成"**：必须真跑并留证——命令、语料清单、双方 stdout/退出码/诊断、`.siuc` diff（或白名单）、失败项逐条记录，落盘到 `build/selfhost_run.txt`。

---

## 6. 平台移植清单（Windows → Linux）

当前只做 Windows。Linux 待云电脑阶段实现；本节是移植时的对照清单。
每个差异项标注"由 `platform_*.c` 里哪几个函数承担"。

| 差异维度 | Windows 现状 | Linux 目标 | 承担函数（`include/siu/platform.h`） |
|---|---|---|---|
| 路径分隔符 | `\`（`plat_path_sep()` 返回 `'\\'`） | `/` | `plat_path_sep`、`plat_norm_path` |
| 盘符 / 根路径 | `C:\...`、`\\server\share` | `/home/...` | `plat_norm_path`、`plat_open_read/write`、`plat_stat_size` |
| 路径大小写 | 文件系统不敏感 | 敏感 | `plat_open_read`、`plat_stat_size`、`plat_is_dir`（调用方不得自行 lower/upper） |
| 换行 | 源码里 `\n` 与 `\r\n` 都接受（lexer 已处理）；写文件时保留原文 | 同左（lexer 不转换） | `plat_read_all`（原样读字节，不做 CRLF↔LF 转换） |
| 文件锁 | 暂不需要（v0.1 无并发写） | 同左 | （v0.1 不实现；未来如加，用 `flock`/`fcntl` 对照 `LockFileEx`） |
| 进程创建 | `cmd /c <cmd>` + `CreateProcessW` + `CreatePipe` + 读线程 | `/bin/sh -c <cmd>` + `fork`/`execvp` + `pipe`/`waitpid` | `plat_run_capture` |
| 环境变量 | `GetEnvironmentVariableW` / `SetEnvironmentVariableW`（UTF-8 转 wide） | `getenv` / `setenv`（直接 UTF-8） | `plat_env_get`、`plat_env_set`、`plat_env_has` |
| 时间（墙钟 UTC） | `GetSystemTimeAsFileTime` → `FILETIME` → `SYSTEMTIME` | `clock_gettime(CLOCK_REALTIME)` → `gmtime_r` | `plat_now_utc_iso` |
| 时间（单调） | `QueryPerformanceCounter` + `QueryPerformanceFrequency` | `clock_gettime(CLOCK_MONOTONIC)` | `plat_monotonic_ms` |
| 编码（文件路径） | UTF-8 → wide via `MultiByteToWideChar` + `_wopen`/`_wfopen` | 直接 UTF-8（Linux 文件系统即 UTF-8 字节） | `plat_open_read/write`、`plat_stat_size`、`plat_is_dir` |
| 编码（stdout/stderr） | `SetConsoleOutputCP(CP_UTF8)` + 虚拟终端处理 | 无需（Linux 终端默认 UTF-8） | `plat_get_stdout`、`plat_get_stderr` |
| PID | `GetCurrentProcessId()` | `getpid()` | `plat_pid` |
| 平台名 | `"windows"` | `"linux"` | `plat_platform_name` |
| 架构名 | `IsWow64Process2` / 编译宏推断（`mod_os.c` 现有逻辑） | `uname(2)` machine 字段映射 | `plat_arch_name` |
| argv | `GetCommandLineW` + `CommandLineToArgvW`（宽字符）→ UTF-8 | `main(argc, argv)` 直接 UTF-8 | `plat_set_argv`、`plat_argc`、`plat_argv` |

实现纪律：

- `src/platform_win.c` 在 `#if defined(_WIN32)` 内全部实现；
- `src/platform_posix.c` 在 `#if !defined(_WIN32)` 内目前是**空壳**（函数体返回 `SIU_ERR`，附 `/* Linux 待云电脑阶段实现，见 docs/08 §6 移植清单 */`），**不得声称已实现**；
- 业务代码（`mod_*.c`、`main.c`）不得直接调 Win32/POSIX API，必须走 `plat_*`；已有的 `mod_fs.c`/`mod_os.c`/`mod_env.c`/`mod_time.c` 里的 Win32 调用在 v0.1 阶段允许保留，重构到 `plat_*` 是后续清理项，不在本次范围。

---

## 7. 与其它文档的关系

- `docs/02 §1 §2`：关键字表、词法规则——本文件 §1 是它的"机器可读 kind 字符串"投影，不改语义。
- `docs/03 §`：诊断 Span 规范——本文件 §2 §4 复述并对齐。
- `docs/05`：字节码容器——本文件 §5.3 逐字节比对的对象。
- `docs/07 §5`：UTF-8 与列号——本文件 §2 引用并展开成可照做清单。
- `docs/01 §5`：CLI 契约——本文件 §3.4 已核对一致。
- `docs/09`：原生 EXE 产物——与本文件无冲突。

---

## 8. 实现备注（v0.1 落地 `siu tokens` 时追加，不改上面契约）

- §1 正文曾写"共 47 个稳定 kind 字符串"，系**计数笔误**；§1.11 总表逐项清点实为 **50 个**（特殊 3 + 字面量/标识符 7 + 13 关键字 + and/or/not 3 + 算术 6 + 比较 6 + 赋值/! 2 + 标点 10 = 50）。实现以 §1.11 总表与 `src/lexer.h` 的 `TokenKind` 全集（当时 50）为准；`tests/tokens/check_kinds.ps1` 断言当时 50 个全部出现。§1 正文与 §3.2 表格已同步更正为 50；kind 字符串本身未增删。
- 本轮（位运算新增）把稳定 kind 从 **50 扩到 56**：新增 `BITAND`/`BITOR`/`BXOR`/`BNOT`/`SHL`/`SHR` 六个运算符 kind（§1.7，原文 `&` `|` `^` `~` `<<` `>>`）。它们是运算符标点、不是关键字，13 个关键字不变；§1.11 总表与 §3.2 的"56 个之一"已同步。`siu tokens --json` 字段顺序与退出码契约不变，`check_kinds.ps1` 的断言数应相应从 50 升到 56。
- `siu tokens <file.siu> [--json]` 已落地：`--json` 输出 JSONL 到 stdout（字段顺序固定 `kind,text,line,column,end_line,end_column,offset`），诊断走 stderr，退出码 0/64/65/66/74 与 §3.1 一致。
- 词法层两处实现修正（均对齐 docs/02 §2.4 与 docs/07 §5，不改 token 契约）：
  1. 字符串允许真实换行（多行字符串），此前在 `\n` 处提前断开误报未闭合；
  2. 行/块注释内的多字节 UTF-8 此前按字节累计列号，改为按码点累计，使注释后 token 的列号符合 §2 第 3 条。
- §5.4 原"B1–B9 + 建议 issue #150…#156"是拍脑袋占位，已替换为 `SH-01..SH-25` 真实盘点：每条映射到 `tests/manifest.json` 的具体 doc_row，三态（已有/部分/缺口）由 `tests/selfhost/run_capability.ps1` 真跑探针验证；一致性由 `tests/selfhost/check_capability.ps1` 守护，输出 `SELFHOST: 25/25 CONSISTENT`；真跑证据落盘 `build/selfhost_run.txt`。

