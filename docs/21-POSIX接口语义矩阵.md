# 21 — POSIX 接口语义矩阵

> 本文档是人读版；机器可读证据见 `build/posixmatrix/matrix.csv` 与 `build/posixmatrix/probe.log`；
> 状态与复算方法见 `build/posixmatrix_status.md`。
>
> **运行环境**：MSYS2（`msys-2.0.dll` on Win32），`/usr/bin/gcc` 16.2.0，`x86_64-pc-cygwin`。
> **口径**：
> - ✅ **实测通过**：MSYS2 下行为符合 POSIX 语义，预期在真实 Linux 上同样通过。
> - 🟡 **仅仿真证明**：MSYS2 下行为合理，但受 `msys-2.0.dll` 仿真限制，不能据此断言 Linux 行为。
> - ❌ **失败**：本次为 0。
>
> 共 25 个接口、77 条用例（75 PASS + 2 SIM_ONLY + 0 FAIL）。

---

## 1. 文件 I/O

### 1.1 `plat_open_read(path, &out)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| normal | 已存在的 `hello.txt`（5 字节） | rc=0, out≠NULL | rc=0 | ✅ |
| missing_file | `/no/such/...` | rc=-1, out=NULL, `plat_last_error_utf8` 可读 | `No such file or directory` | ✅ |
| open_directory | 一个目录路径 | POSIX 允许 open 目录；Windows 拒绝 | open 成功（POSIX 行为） | 🟡 |
| null_path | NULL | rc=-1 | rc=-1 | ✅ |
| null_out | path, NULL | rc=-1 | rc=-1 | ✅ |

### 1.2 `plat_open_write(path, append, &out)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| create_truncate | 新路径 | rc=0 | rc=0 | ✅ |
| append_open | 已存在文件，append=true | rc=0，写在末尾 | rc=0 | ✅ |
| bad_dir | `/no/such/dir/x` | rc=-1, err 可读 | `No such file or directory` | ✅ |

### 1.3 `plat_close(f)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| normal | 打开的 fd | rc=0 | rc=0 | ✅ |
| null_safe | NULL | rc=0 不崩 | rc=0 | ✅ |

### 1.4 `plat_read_exact(f, buf, n)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| normal_3b | 3 字节文件读 3 字节 | rc=0, buf=="XYZ" | `XYZ` | ✅ |
| short_read_eof | 文件已结束再读 1 字节 | rc=-1（短读=失败） | rc=-1 | ✅ |
| null_file | NULL | rc=-1 | rc=-1 | ✅ |

### 1.5 `plat_write_all(f, buf, n)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| normal_7b | 写 "ABCDEFG" | rc=0 | rc=0 | ✅ |
| append_semantics | 先写 "AAA"，再 append "BBB" | 文件内容 "AAABBB" | `AAABBB` | ✅ |
| null_buf | NULL buf | rc=-1 | rc=-1 | ✅ |

### 1.6 `plat_read_all(path, &out, &len)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| normal | 5 字节文件 | len=5, buf=="12345", NUL 结尾 | `12345` | ✅ |
| zero_byte | 0 字节文件 | len=0, out[0]='\0' | empty | ✅ |
| missing | 不存在 | rc=-1, out=NULL | rc=-1 | ✅ |

---

## 2. 文件系统元数据

### 2.1 `plat_stat_size(path, &size)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| normal_4 | 4 字节文件 | size=4 | 4 | ✅ |
| missing | 不存在 | rc=-1 | rc=-1 | ✅ |
| null_path | NULL | rc=-1 | rc=-1 | ✅ |

### 2.2 `plat_is_dir(path, &out)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| tmp_is_dir | 临时目录 | rc=0, *out=true | true | ✅ |
| file_is_not_dir | 普通文件 | rc=0, *out=false | false | ✅ |
| missing_returns_false | 不存在 | rc=0（不报错）, *out=false | false | ✅ |
| null | NULL | rc=-1 | rc=-1 | ✅ |

### 2.3 `plat_path_sep()`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| is_slash | `'/'` | `/` | ✅ |

### 2.4 `plat_norm_path(path, buf, cap)`

| 输入 | 期望输出 | 实测 | 结果 |
|------|----------|------|:----:|
| `/a/b/c` | `/a/b/c` | `/a/b/c` | ✅ |
| `/a//b//c` | `/a/b/c` | `/a/b/c` | ✅ |
| `/a/./b/./c` | `/a/b/c` | `/a/b/c` | ✅ |
| `/a/b/../c` | `/a/c` | `/a/c` | ✅ |
| `/a/../../c` | `/c`（根处不退） | `/c` | ✅ |
| `/` | `/` | `/` | ✅ |
| `/a/` | `/a` | `/a` | ✅ |
| `relative/path` | `relative/path` | `relative/path` | ✅ |
| ``（空串） | `` | `` | ✅ |
| `/./` | `/` | `/` | ✅ |
| tiny_cap（cap=8） | rc=-1（截断） | rc=-1 | 🟡 |
| null_input | rc=-1 | rc=-1 | ✅ |

---

## 3. 时间

### 3.1 `plat_now_utc_iso(buf, cap)`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| format | `YYYY-MM-DDTHH:MM:SSZ`（UTC） | `2026-11-09T16:38:52Z` | ✅ |
| small_cap（cap=20 < 21） | rc=-1 | rc=-1 | ✅ |

### 3.2 `plat_monotonic_ms()`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| non_decreasing | 两次采样 b ≥ a | a=24519122, b=24519125 | ✅ |

---

## 4. 进程

### 4.1 `plat_pid()`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| positive | pid > 0 | 516 | ✅ |

### 4.2 `plat_platform_name()`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| equals_linux | `"linux"`（POSIX 分支硬编码） | `linux` | ✅ |

> 注：MSYS2 下这是抽象层的设计选择，不是真实 `uname`。

### 4.3 `plat_arch_name()`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| equals_x86_64 | `"x86_64"` | `x86_64` | ✅ |

### 4.4 `plat_run_capture(cmd, &out, &err, &code, &xerr)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| echo_ok | `echo hello_from_probe` | code=0, stdout 含 `hello_from_probe` | code=0 | ✅ |
| exit_code_3 | `exit 3` | code=3 | code=3 | ✅ |
| command_not_found | 不存在的命令 | sh 报 127 | code=127 | ✅ |
| large_output_64k | awk 打印 20000 行 | stdout > 60KB，管道不阻塞 | 708890 字节 | ✅ |
| stdout_stderr_split | 分别 echo 到 stdout/stderr | 两路分流正确 | stderr 含 `stderr_msg` | ✅ |

> 注：本接口**无超时参数**，超时杀子进程不在范围内。

---

## 5. 环境变量

### 5.1 `plat_env_get(name, &out)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| existing_PATH | `"PATH"` | rc=0, out 非空 | non-empty | ✅ |
| missing | 随机未设置名 | rc=0, out=NULL | NULL | ✅ |
| after_set | 刚 `setenv` 的 key | out 与 set 值一致 | `hello123` | ✅ |

### 5.2 `plat_env_set(name, value)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| set_new | 新 key | rc=0 | rc=0 | ✅ |
| overwrite | 已有 key 改值 | 新值生效 | `replaced` | ✅ |
| invalid_name_equals | name 含 `=` | rc=-1 | rc=-1 | ✅ |
| empty_name | `""` | rc=-1 | rc=-1 | ✅ |

> 注：抽象层**未暴露 env_unset**，删除语义不在本矩阵范围。

### 5.3 `plat_env_has(name)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| present | 已 set 的 key | true | true | ✅ |
| missing | 未设置 | false | false | ✅ |
| null | NULL | false（不崩） | false | ✅ |

---

## 6. stdio 与 argv

### 6.1 `plat_get_stdout()` / `plat_get_stderr()`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| stdout non-NULL | 非 NULL | FILE* | ✅ |
| stderr non-NULL | 非 NULL | FILE* | ✅ |
| stdout writable | 可写 marker | `# probe_stdio_marker` 出现在日志 | ✅ |

### 6.2 `plat_set_argv` / `plat_argc` / `plat_argv(i)`

| 用例 | 输入 | 期望 | 实测 | 结果 |
|------|------|------|------|:----:|
| set_3 | `{"one","two","three"}` | argc=3 | 3 | ✅ |
| index_in_range_and_out | argv(0), argv(2), argv(3), argv(-1) | `one`/`three`/`""`/`""` | 全对 | ✅ |
| replace_2 | 重新 set 为 2 个 | 旧值释放，新值生效 | `only` | ✅ |
| clear | set_argv(0, NULL) | argc=0 | 0 | ✅ |

---

## 7. 错误文本

### `plat_last_error_utf8(buf, cap)`

| 用例 | 期望 | 实测 | 结果 |
|------|------|------|:----:|
| after_success_empty | 成功后空串 | `` | ✅ |
| after_open_missing_readable | 失败后可读 strerror | `No such file or directory` | ✅ |
| null_safe | NULL buf / cap=0 不崩 | 无崩溃 | ✅ |

---

## 附：MSYS2 仿真限制（系统性说明）

即使是 ✅ 用例，也受以下仿真约束：

1. **fork/exec/pipe/poll** 由 `msys-2.0.dll` 翻译成 Win32 调用；信号语义（`WIFSIGNALED` 分支）未测。
2. **NTFS 权限位**是仿真的，`chmod 000` 不真正阻断读；"无权限路径"用例故意不做（做了会假通过）。
3. `/proc`、`/sys` 不存在；本层不依赖。
4. **路径大小写**敏感性未测。
5. `plat_platform_name()` 硬编码 `"linux"` 是抽象层选择，业务层不应据此判断是否原生 Linux。
6. 探针构建踩过一个坑：项目内 `src/stdlib.h`（Siu 自己的 stdlib 模块头）会在 `-Isrc` 时影子替换系统 `<stdlib.h>`。探针改用 `-iquote src`，不影响生产构建。
