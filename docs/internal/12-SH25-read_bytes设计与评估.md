# 12. SH-25 `fs.read_bytes` 设计与评估（只评估，不实现）

> 状态：**评估完成，未动代码、未加第 147 号函数。**
> 日期：2026-11-09。证据全部来自对 stage0 `build\siu.exe` 的真实探针，日志：`build\sh25_probes.txt`。
> 本文件是「先写 MD 再改代码」流程的 MD 部分；是否实现由业主拍板（见 §6）。

---

## 1. 为什么现有函数不够（真实探针，非论证）

现有最接近的读函数是 `fs.read_text(path) -> str`（doc_row 85）。它是为 **UTF-8 源码文本** 设计的，不是为二进制。用两个探针文件实测（输入 hex 见 `build\sh25_probes.txt`）：

### 1.1 `read_text` 遇 `0x00` 静默截断

`bin1.bin` 共 **20 字节**：
`53 49 55 55 00 48 65 6C 6C 6F 00 80 FF 0A 01 02 03 41 42 43`
（"SIUU" + NUL + "Hello" + NUL + 0x80 + 0xFF + …）

`build\siu.exe run build\sh25_repro\probe_readtext.siu` 实测输出：

```
bin1 len=4
bin1 content=[SIUU]
```

**文件 20 字节，Siu 只拿到 4 字节 `"SIUU"`。** 第一个 NUL（偏移 4）之后的 16 字节被静默丢弃，无任何报错或警告。

根因（只读源码定位）：
- `src\mod_fs.c:193` `fn_fs_read_text` 把整个文件读进 `StrBuf` 后调用 `v_str(d + off)`；
- `src\value.c:28-39` `v_str` → `str_from_cstr` → `src\value.c:64-69` `str_new(s, strlen(s))`。
- `strlen` 在第一个 `\0` 处停止，于是 NUL 之后的字节永远进不了 `Str`。

### 1.2 无 NUL 但有高位字节：不报错，但变乱码

`bin2.bin` 共 5 字节 `41 80 FF 42 43`（'A' + 0x80 + 0xFF + 'B' + 'C'），实测：

```
bin2 len=4
bin2 content=[A��BC]
```

`read_text` **不做 UTF-8 合法性校验**（contrary to a naive "UTF-8 读取" reading），既不报错也不丢弃，但 0x80/0xFF 以乱码形式存在字符串里，字节原值已不可辨认。

### 1.3 `len(str)` 数的是码点，不是字节

探针 `probe_len.siu` 实测：

```
"ABC"  len=3
"你好"  len=2     ← 实际 6 个 UTF-8 字节
"A中"  len=2     ← 实际 4 个 UTF-8 字节
```

即 `len()` 返回 `len_cp`（码点数，见 `src\value.h:30-35`）。哪怕侥幸读出了二进制，也无法从 `len()` 得到文件字节长度。

### 1.4 连「用 `read_text` + `str.ord` 绕过」都不行

探针 `probe_optionc.siu` 对 `bin2.bin` 的结果字符串逐个 `str.ord`：

```
read_text len(cp)=4
cp[0] = 65
error[SIU-E0503]: str.ord：索引 1 超出范围（长度 4，有效 0..3）
```

第 0 个 `'A'=65` 成功，第 1 个（原字节 0x80）立刻 E0503——`src\mod_str.c:547` `utf8_byte_of_cp` 在非法字节上找不到码点边界，直接抛错。**二进制字节既被截断、又被替换、还无法枚举**，现有文本 API 没有任何路径能还原原始字节。

### 1.5 写方向已存在且字节级精确 → 读写不对称

`fs.write_bytes(path, list<int>)`（doc_row 144，本轮 SH-23 已加）实测写 `AA 00 55 FF 80 01 00 BB`，python `read_bytes` 回读 `aa0055ff800100bb` **逐字节一致**。于是 fs 模块呈现：能写任意二进制、却不能读任意二进制的不对称。

### 1.6 `fs.read_bytes` 当前确实不存在

探针 `probe_readbytes.siu` 实测（exit 70）：

```
error[SIU-E0310]: 模块 "fs" 没有导出 "read_bytes"
   = note: 可用导出："read_text" "write_text" "append_text" "exists" "is_file" "is_dir" "list_dir" "mkdir" …
```

---

## 2. 签名候选对比

> 内存数字来自真实编译探针 `build\sh25_repro\sizes.exe`（gcc 15.2 x86_64）：
> `sizeof(Value)=16`、`sizeof(List)=32`、`sizeof(Str)=32`；
> list 增长为 **1.5x**（`src\value.c:166` `ncap = cap==0?4:cap+cap/2`）。
> 基准文件取 stage2 目标：10 万行 `.siuc` 约 **35 MiB = 36,700,160 字节**。

### 方案 A：`fs.read_bytes(path) -> list<int>`（全量读，与 write_bytes 对称）

- 语义：一次性把整个文件读成 `list<int>`，每元素一个字节（0..255）。
- **内存实测推算**：36.7M 元素 × 16 B/Value = **560 MiB** 的 `items[]`；1.5x 增长重分配峰值最高约 **840 MiB**。相对原文件 **16× 放大**。
- 优点：与 `write_bytes` 完全对称，API 心智简单；实现直接复用 `fn_fs_read_text` 的打开/读取循环，只是把 `StrBuf` 换成逐字节 `list_push(v_int(b))`。
- 缺点：大文件内存爆炸；逐个 `list_push` 有 1.5x 扩容拷贝；35 MiB 变成 ~0.6 GiB 常驻。
- 对字节码/VM：无新增指令；纯 stdlib 函数。
- 对 146→147：+1 个函数。

### 方案 B：`fs.read_bytes(path, offset?, len?) -> list<int>`（分块读）

- 语义：1 参 = 全量（同 A）；3 参 = 从 `offset` 读至多 `len` 字节。越界：`offset<0` 或 `len<0` → E0515；`offset` 超过文件长度 → 返回空 `[]`（契约哨兵，不报错，与 `substring` 越界自动截断一致）；`offset+len` 超过文件尾 → 截断到实际可读字节数。
- 优点：stage2 解析 `.siuc` 头/常量池可以分块流式加载，不必一次性 560 MiB；可逐段 parse 小端整数。
- 缺点：API 比 A 略复杂；分块意味着调用方自己维护文件游标与 seek；仍按块吃 16× 放大（但单块可控）。
- 对 146→147：仍只 +1 个函数（可选参，不新增函数号）。

### 方案 C：不新增函数，用现有 `fs.read_text` + 编码约定绕过

- 语义设想：让调用方把二进制当文本读，再用 `str.ord`/`str.chr` 还原。
- **已被探针 1.4 证伪**：NUL 截断、非法字节变乱码、`str.ord` 在首处非法字节即 E0503。无任何编码约定能绕过——这不是「约定不严」，是 `v_str→strlen` 与 UTF-8 码点模型从根上拒绝 NUL 与高位字节。
- 结论：**不可行，排除。**

### 方案 D（追加建议）：`fs.read_bytes(path) -> str`，但 Str 改为字节串（bytes）类型

- 语义：不引入 list，而是让返回值是一个「不做 UTF-8 解释、NUL 安全、按字节索引」的新值类型（类似 Python `bytes`）。
- 优点：内存最优（Str 本身就是 len+data，35 MiB 文件 ≈ 35 MiB + 32 B，**无 16× 放大**）；NUL 安全（Str 已是 len-prefixed，见 `src\value.h:30-35`，只是 `v_str` 走了 cstr 路径）。
- 缺点：**这是语言/类型层改动**——要新增 V_BYTES 或给 Str 加「字节模式」标志，影响 `len()`、`str()` 转换、`==`、`json.stringify`、VM 所有值路径，远不止加一个 stdlib 函数。本轮预算（关键字 13、编号冻结）不允许。
- 结论：**方向正确但本轮不做**，记为 stage2 之后的长期演进方向。

### 横向对比

| 维度 | A 全量 list<int> | B 分块 list<int> | C 文本绕过 | D bytes 类型 |
|---|---|---|---|---|
| 语义清晰 | 高 | 中 | — | 高 |
| 35MiB 内存 | ~560 MiB（峰值 840） | 单块可控 | — | ~35 MiB |
| NUL 安全 | 是 | 是 | **否（截断）** | 是 |
| 实现成本 | 低（~60 行 C） | 中（加 fseek） | 0 | **高（动 VM/类型）** |
| 新增函数号 | +1 | +1 | 0 | 0（但加类型） |
| 本轮可落地 | 是 | 是 | 否 | 否 |

---

## 3. 错误码与边界语义（一律复用既有码，不新造）

既有可用码（以 `src\errors.c` 与 `docs\03` 真实存在为准）：
`E0601` 文件不存在或不可读；`E0602` 打开后读取中途失败；`E0604` 路径非法（是目录等）；
`E0515` 内建参数类型/取值非法；`E9000` 内部错误（含 OOM）。
注意：**E0313「字节值越界」只对 `write_bytes` 的入参 list 有意义**（`src\errors.c:289-295`），读侧没有"字节值"入参，不复用。

| 场景 | 应抛 | 依据/备注 |
|---|---|---|
| 路径不存在 | `E0601` | 与 `read_text` row 85 一致，note 带系统错误原文 |
| 无读取权限 | `E0601` | 同上（read_text 把不存在/不可读统一到 E0601） |
| 路径指向目录 | `E0604` | `_wfopen(目录,"rb")` 在 Windows 失败；按「路径不可用」给系统原文 |
| 空文件 | 返回 `[]`（**不报错**） | 契约：空文件是合法结果，不是失败 |
| 超大文件（>可用内存） | `E9000`（分配 list 失败时） | 与 read_text 的 OOM 路径一致（`mod_fs.c:195`） |
| `offset`/`len` 非 int 或 `<0`（方案 B） | `E0515` | 与其它 stdlib 参数校验一致 |
| `offset` 超过文件长度（方案 B） | 返回 `[]` | 契约哨兵，同 `substring` 越界截断，不抛 E0503 |
| `offset+len` 越过文件尾（方案 B） | 截断到实际可读字节，不报错 | 同 substring 自动截断 |
| 读中途失败（文件被独占占用等） | `E0602` | 与 read_text 完全一致 |
| 内存不足（list_push/realloc 失败） | `E9000` | `value.c` 已返回 false，转 E9000 |

---

## 4. 对 146→147 的完整影响链（文件:行 + 改法，只列不动手）

若业主批准加 `fs.read_bytes`（doc_row **147**），下列位置**必须同步**，否则 G1/G5 门禁必红。所有行号来自 2026-11-09 现状：

### 4.1 代码层
- `src\mod_fs.c`
  - 新增 `fn_fs_read_bytes`（仿 `fn_fs_read_text` 的打开/读取循环；结果 push 进 `list<int>`；方案 B 再加 `_wfseek`/`fseeko`）。
  - `entries[]`（`src\mod_fs.c:760-772`）追加一行：`{ "fs","read_bytes", fn_fs_read_bytes, 1, 3, false, "read_bytes(path, offset?, len?) -> list<int>", "list", "raise:SIU-E0601/E0602/E0604", false, 147 }`。
  - 文件头注释（`src\mod_fs.c:1-12`）补 row 147 说明。
- `src\stdlib.c`：无需改（注册表按 `mod_*_entries()` 自动汇总，无硬编码 146）。

### 4.2 文档层
- `docs\04-标准库规范.md`
  - L3「总数：**146** 个函数」→ 147。
  - L321「## 20. 追加函数（…编号 144–146）」标题与 L323/L324 说明扩到 147；L324「fs 模块实际合计 11 个」→ 12 个。
  - L329 之后新增 row 147 行（签名、失败码、语义照搬 §3）。
  - L342 `"count": 146,` → 147。
  - L352-355 自检清单里的 146 → 147。
- `docs\03-诊断规范.md`：**无需加新码**；若在 E0313 条目旁补一句"读侧不涉及"可选。
- `docs\06-验收标准.md` L21/L25/L50-55/L81/L87-88/L195/L203 的 146 → 147；G5 新增 read_bytes 正反用例。
- `docs\01-总览与架构.md` L102/L111/L176 的 146 → 147。
- `docs\07-C实现约定.md` L39「146 条注册表」→ 147。
- `docs\08-自举与Token规范.md` L273/L281/L296/L326/L329/L331/L351/L357：SH-25 状态从「缺口（stage2 前置）」改「已有」；L329「stage2 登记缺口 1 条」→ 0。
- `docs\10-第二阶段验收报告.md` §10.1(L178)「143→146」补记 146→147；§10.2(L188) SUITE 146→147、CALLED 146/146→147/147；§10.5(L220) 删除「SH-25 未加」一条。

### 4.3 测试/门禁层
- `tests\manifest.json`：追加 `{doc_row:147, module:"fs", name:"read_bytes", case_file:"tests/suite/fs.siu", asserted:true}`。
- `tests\gen_manifest.ps1`：L56 `if ($out.Count -ne 146)` → 147；L58 `$expected = 1..146` → `1..147`；L66 `146-$nfail` → `147-$nfail`；L27 注释更新。
- `tools\verify.ps1`（G1）：L134 `if ($docNums.Count -eq 146)` → 147；L135 `(1..146)` → `(1..147)`；L141 `$manJson.count -eq 146` → 147。
- `tests\run_suite.ps1`：计数是**数据驱动**（L101 `$reg.functions.Count`、L108 `CALLED: x/$totalFn`、L111 `$called.Count -lt $totalFn`），**无需改 146 数字**；但必须在 `tests\suite\fs.siu` 末尾新增一次 `fs.read_bytes(...)` 直接调用并断言，否则 CALLED 停在 146/147 判 FAIL。同时仿 L62-90 的 `wb.bin` 模式加一段外部字节比对（用 `[IO.File]::ReadAllBytes` 对 read_bytes 结果逐字节核对）。
- `tests\stdlib_matrix.json`：`"total":146` → 147，functions 数组补 doc_row 147 条目（由 `tools\gen_matrix.ps1` 重新生成，不要手改）。
- `tests\selfhost\capability_map.json`（L219-226）：SH-25 `state` 由「缺口」改「已有」，`missing` 清空，`verify` 由「预期 E0310」改为真实用例 `build\siu.exe run tests\selfhost\cases\sh25_readbytes.siu`。
- 新增用例：`tests\selfhost\cases\sh25_readbytes.siu`（当前文件尚不存在；capability_map L225 的 verify 指向它）。
- `tools\check_keywords.ps1` L79 `$forbidden`：read_bytes 是库函数不是关键字，**不必**加入；但应人工确认它不进 KW_TABLE。

### 4.4 影响面小结
纯追加型改动，**不动 1..146 任何签名**；风险集中在「三处硬编码 146（gen_manifest/verify）+ 一处数据驱动计数（run_suite 需补调用点）」。漏改任意一处，G1 或 G5 即 FAIL。

---

## 5. 决策矩阵

| 选择 | 收益 | 成本 | 风险 | 对 stage2 必要性 |
|---|---|---|---|---|
| **做（推荐方案 B）** | 补齐 fs 读写对称；stage2 能在 Siu 内自解析 .siuc；分块控制内存 | ~80 行 C + §4 全链同步 + 新用例 | 低（纯追加，无破坏性）；唯一要验的是 16× 放大下大文件是否 OOM（分块缓解） | stage2 前置必需 |
| **做（方案 A）** | API 最简 | 同 B，但 35MiB→560MiB 常驻 | 中：大文件内存压力；分块缺失 | 必需但笨重 |
| **不做（维持现状）** | 零改动、零门禁风险；stage1 完全不受影响（证据见 `build\selfhost_sh25_evidence.md`） | 0 | 0；stage2 仍被 gate | stage1 不需要；stage2 才需要 |
| **延后** | 把 A/B 攒到真正开 stage2（重写 VM）时再定，届时可一并考虑方案 D（bytes 类型）避免 16× 放大 | 0 | 0 | 推迟决策成本最低 |

### 建议

**建议「延后到 stage2 真正启动时再做」，且届时优先方案 B（分块）、并同步评估方案 D（bytes 类型）。**
理由：
1. stage1（minisiu 编译器）只读 `.siu` 文本、只写 `.siuc`，`.siuc` 的加载执行由 C 版 `vm.c` 完成——SH-25 不阻塞任何本轮交付（已被 `build\selfhost_sh25_evidence.md` 证明）。
2. 现在加 A/B，35 MiB `.siuc` 会带来 560–840 MiB 的 list<int> 常驻；等真正写 stage2 VM 解析器时，很可能更想要零放大的 bytes 类型（方案 D）。提前加 list<int> 等于先背一个 16× 放大的包袱。
3. 本轮硬约束是「不擅自加第 147 号函数」，本评估即按约束只出证据与设计，不动代码。

### 需要业主拍板的问题（≤5）
1. SH-25 是**现在就加**（方案 A 或 B），还是**延后到 stage2 启动**？
2. 若现在加，选 **A 全量**（简单、吃内存）还是 **B 分块**（offset/len 可选参、内存可控）？
3. 是否要在 stage2 一并设计 **D 的 bytes 类型**（消除 16× 放大），还是接受 list<int>？
4. 空文件/越界 offset 用**契约哨兵**（`[]`）还是**报错**（E0503/E0601）？本评估倾向与 `substring` 一致的哨兵语义。
5. 是否接受「读侧不复用 E0313」（E0313 仅属于 write_bytes 入参校验）？
