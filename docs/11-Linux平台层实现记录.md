# 11. Linux / POSIX 平台抽象层实现记录

本文件是 `src/platform_posix.c` 的设计与移植记录，按 docs/08 §6 的 15 个差异维度逐项对照
`src/platform_win.c` 的既有行为。头文件 `include/siu/platform.h` 是唯一事实来源；本文件
不新增/不改任何对外接口。

> 编译状态：本阶段在 Windows + MinGW（无 WSL / 无 docker）环境下开发，代码已落地但
> **未在真实 Linux 上编译运行**。所有「实测」字样均指 Windows 侧的语法/空 TU 检查；
> POSIX 语义正确性待 Linux 云电脑复验，见 `build/posix_status.md` §5。

---

## 1. 总览

- 文件：`src/platform_posix.c`
- 守卫：`#if !defined(_WIN32) ... #endif`。`_WIN32` 下文件为空编译单元（仅含守卫，无代码），
  保证 Windows 构建树（`build.bat` / `tools/build_variant.bat`）链接 `platform_win.c` 时
  本文件零参与。
- 内存分配：复用 `src/common.h` 的 `siu_malloc/siu_realloc/siu_free/siu_strdup/siu_strndup`，
  与 Windows 侧一致；OOM 一律返回 `NULL`，由调用方映射为 SIU-E9000。
- 错误文本：线程局部 `char plat_err_buf[256]`，由 `plat_set_last_error(errno)` 写入，
  `plat_last_error_utf8` 拷出；与 Windows 侧 `_Thread_local` 缓冲同语义。
- 路径编码：POSIX 文件系统即字节流，直接使用 `const char *path_utf8`，无需 UTF-8 ↔ wide 转换。
- 二进制 I/O：POSIX `read/write` 系统调用本身不做 CRLF↔LF 转换；`plat_read_all` 原样读字节。

## 2. 错误码映射（与 platform.h 注释一致）

| 接口 | 失败 errno 场景 | 调用方应抛 |
|---|---|---|
| plat_open_read | ENOENT/ENOTDIR | SIU-E0601 |
| plat_open_read | EACCES/EIO/其它 | SIU-E0602 |
| plat_open_write | 任意失败（创建/写入） | SIU-E0603 |
| plat_read_exact | 任意失败 / 短读 / EOF | SIU-E0602 |
| plat_write_all | 任意失败 / 短写 | SIU-E0603 |
| plat_read_all | 不存在 | SIU-E0601 |
| plat_read_all | 其它 IO | SIU-E0602 |
| plat_read_all | OOM | SIU-E9000 |
| plat_stat_size | 不存在 | SIU-E0601 |
| plat_stat_size | 是目录 / 权限 / 非法路径 | SIU-E0604 |
| plat_is_dir | 不存在（*out=false, 返回 0） | — |
| plat_is_dir | 其它异常 | SIU-E0604 |
| plat_norm_path | 参数非法（NULL / cap==0） | SIU-E0515 |
| plat_norm_path | 规范化后越界 | SIU-E0604 |
| plat_now_utc_iso | 时钟调用失败 | SIU-E9000 |
| plat_env_get | 其它异常 | SIU-E0604；OOM → SIU-E9000 |
| plat_env_set | setenv 失败 | SIU-E0604；name/value 非法 → SIU-E0515 |
| plat_run_capture | 仅 OOM | SIU-E9000；启动失败走 *out_code=-1 + *out_error |

本文件只负责把 errno 写入 `plat_err_buf`；是否抛 Diag、抛哪个码由业务层（mod_fs/mod_os/
mod_env/mod_time）按上表判断。本文件**不直接 #include diag.h**，保持 PAL 自包含。

## 3. 逐接口实现要点

### 3.1 文件 I/O

- **PlatFile** 不透明结构，POSIX 侧只包一个 `int fd`。
- `plat_open_read(path, out)` → `open(path, O_RDONLY | O_CLOEXEC)`。失败写 errno；`malloc(PlatFile)`
  失败时先 `close(fd)` 再返回。
- `plat_open_write(path, append, out)` →
  - append=false: `O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC`, mode `0644`
  - append=true:  `O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC`, mode `0644`
- `plat_close(f)` → `close(fd)`；NULL 安全（与 Windows 侧一致返回 0）。
- `plat_read_exact(f, buf, n)` → 循环 `read()`，处理 `EINTR` 重启；短读/EOF 返回 -1。
- `plat_write_all(f, buf, n)` → 循环 `write()`，处理 `EINTR`；短写返回 -1。
- `plat_read_all(path, out, out_len)`：
  1. `plat_open_read`
  2. `fstat(fd)` 拿 `st_size`（普通文件）；若 `st_size == 0` 或非 regular（pipe/socket），
     走「边读边扩 buffer」兜底（与 Windows 侧只信 `GetFileSizeEx` 略有差异，但更稳健）。
  3. `malloc(st_size+1)`，`plat_read_exact`，末尾补 `\0`。
  4. **绝不做 `\r\n → \n` 转换**（docs/08 §6 行 373）。

### 3.2 元数据

- `plat_stat_size(path, out)` → `stat(path, &st)`；`ENOENT/ENOTDIR` 由调用方映射 E0601；
  `EISDIR`/`EACCES` 映射 E0604。`*out_size = (int64_t)st.st_size`。
- `plat_is_dir(path, out)` → `stat(path, &st)`；`ENOENT/ENOTDIR` 时 `*out=false` 返回 0
  （与 Windows 侧 `ERROR_FILE_NOT_FOUND/ERROR_PATH_NOT_FOUND` 对齐）；其它 errno 返回 -1。
- `plat_path_sep()` 返回 `'/'`。

### 3.3 plat_norm_path（纯词法）

与 Windows 侧同算法，差异：
- 只认 `/` 为分隔符（POSIX 不接受 `\` 作分隔符——`\` 在 POSIX 是合法文件名字符）。
- 无盘符逻辑。
- 输出统一 `/`。
- 规则：合并重复 `/`；`.` 丢弃；`..` 回退一个分量（根 `/` 处不退）；去尾 `/`（根 `/` 除外）。
- 栈上 `tmp[4096]` 缓冲，与 Windows 侧同尺寸；`snprintf(buf, cap, "%s", tmp)` 返回 snprintf
  风格长度；截断返回 -1。
- 越界（tmp 满）返回 -1（调用方映射 E0604）。

### 3.4 时间

- `plat_now_utc_iso(buf, cap)`：
  - `clock_gettime(CLOCK_REALTIME, &ts)`
  - `gmtime_r(&ts.tv_sec, &tm)`（线程安全，对应 Windows 侧 `FileTimeToSystemTime`）
  - `snprintf(buf, cap, "%04d-%02d-%02dT%02d:%02d:%02dZ", ...)`
  - cap < 21 或调用失败返回 -1。
- `plat_monotonic_ms()`：
  - `clock_gettime(CLOCK_MONOTONIC, &ts)` → `ts.tv_sec*1000 + ts.tv_nsec/1000000`。
  - 失败返回 0（理论上 Linux 2.6.32+ 不会失败；与 Windows 侧「永不失败」承诺对齐）。

### 3.5 进程

- `plat_pid()` → `(int64_t)getpid()`。
- `plat_platform_name()` → `"linux"`（静态字符串）。
- `plat_arch_name()`：
  - 编译期宏优先：`__x86_64__` → `"x86_64"`；`__aarch64__` → `"arm64"`；`__i386__` → `"x86"`。
  - 否则运行期 `uname(&u)` 看 `u.machine`：`x86_64/amd64` → x86_64；`aarch64/arm64` → arm64；
    `i386/i686` → x86；其余 → `"unknown"`。
- `plat_run_capture(cmd, out_stdout, out_stderr, out_code, out_error)`：
  1. 预分配 `*out_stdout = strdup("")`、`*out_stderr = strdup("")`、`*out_error=NULL`、`*out_code=-1`。
     OOM 返回 -1。
  2. `pipe(out_pipe)`、`pipe(err_pipe)`；任一失败 → `*out_error = "pipe: <strerror>"`，返回 0。
  3. `fork()`：
     - 子进程：关闭两对读端；`dup2(out_w, STDOUT_FILENO)`、`dup2(err_w, STDERR_FILENO)`；
       `close` 剩余 fd；`execl("/bin/sh", "sh", "-c", cmd, (char*)NULL)`；exec 失败 →
       `_exit(127)`（与 `/bin/sh` 找不到命令的传统退出码一致）。
     - 父进程：关闭两对写端。
  4. **避免管道死锁**：父进程用 `poll()` 同时监视两个读端，谁可读就 `read()` 谁，
     追加到动态 buffer；两个都 POLLHUP 后停止。**不**先读 stdout 再读 stderr（那样当
     子进程 stderr 写满 64KB 管道时会死锁）。
  5. `waitpid(pid, &status, 0)`：`WIFEXITED` → `*out_code = WEXITSTATUS`；
     `WIFSIGNALED` → `*out_code = 128 + WTERMSIG`（shell 惯例）；其它 → `*out_code = -1`。
  6. 用收集到的 buffer 替换预先分配的空串。
  7. 启动失败场景：`fork() < 0` → `*out_error = "fork: <strerror>"`，返回 0（与 Windows
     侧 `CreateProcess` 失败语义一致：业务层不抛错，靠 out_code/out_error）。

### 3.6 环境变量

- `plat_env_get(name, out)`：`getenv(name)`；未命中 → `*out=NULL` 返回 0；命中 → `strdup`。
- `plat_env_set(name, value)`：`setenv(name, value, 1)`；name 含 `'='` 或为空 → 返回 -1
  （调用方映射 E0515）；setenv 失败写 errno。
- `plat_env_has(name)`：`getenv(name) != NULL`。
- 注意：POSIX 环境变量名大小写敏感（与 Windows 侧 `GetEnvironmentVariableW` 不敏感不同）；
  docs/08 §6 行 372 已声明「大小写敏感」是 Linux 目标，业务层不得自行 lower/upper。

### 3.7 stdio

- `plat_get_stdout()` → `stdout`；`plat_get_stderr()` → `stderr`。
- Linux 终端默认 UTF-8，无需 `SetConsoleOutputCP`（docs/08 §6 行 380）。

### 3.8 argv

- 模块级 `static char **argv_store; static int argc_store;`
- `plat_set_argv(argc, argv)`：先 free 旧副本，再逐 `strdup`；argc<=0 或 argv==NULL 清空后返回 0。
- `plat_argc()` / `plat_argv(i)`：越界返回 `""`（与 Windows 侧一致）。
- Linux `main(argc, argv)` 本身就是 UTF-8 字节，无需 wide 转换。

### 3.9 plat_last_error_utf8

- `static __thread char plat_err_buf[256]`（POSIX 用 `__thread`，等价 Windows `_Thread_local`）。
- `plat_set_last_error(int e)` → `strerror_r(e, plat_err_buf, sizeof)`。
- `plat_last_error_utf8(buf, cap)`：buf 为空或 cap==0 直接返回；否则 `strncpy` 风格拷出，
  保证 NUL 结尾；无错误时拷空串。

## 4. 与 platform_win.c 的行为对齐点

| 维度 | Windows | POSIX | 是否对齐 |
|---|---|---|---|
| 返回值约定 | 0 成功 / -1 失败 | 同 | ✅ |
| PlatFile 不透明 | HANDLE | int fd | ✅（对调用方不透明） |
| read_exact 短读即失败 | ERROR_HANDLE_EOF | 短读/EOF 返回 -1 | ✅ |
| run_capture 启动失败不抛错 | out_code=-1 + out_error | 同 | ✅ |
| run_capture OOM 返回 -1 | ERROR_OUTOFMEMORY | 同 | ✅ |
| env_get 未命中返回 NULL + 0 | 同 | 同 | ✅ |
| is_dir 不存在返回 false + 0 | 同 | 同 | ✅ |
| norm_path 纯词法不访问磁盘 | 同 | 同 | ✅ |
| now_utc_iso 21 字节 YYYY-...Z | 同 | 同 | ✅ |
| monotonic_ms 不回拨 | QPC | CLOCK_MONOTONIC | ✅ |
| argv 越界返回 "" | 同 | 同 | ✅ |
| last_error 永不失败、无错写空串 | 同 | 同 | ✅ |

## 5. 已知限制与差异

1. **未在真实 Linux 编译/运行**：本机 Windows + MinGW（`x86_64-w64-mingw32`），无 WSL、
   无 docker。代码仅做 `gcc -fsyntax-only` 级别的静态检查；POSIX 语义（poll 死锁规避、
   exec 失败码、uname machine 字符串）需 Linux 复验。
2. **O_CLOEXEC / _GNU_SOURCE**：`O_CLOEXEC` 是 POSIX.1-2008，编译脚本统一加
   `-D_POSIX_C_SOURCE=200809L`；老于 glibc 2.11 的系统需改用 `fcntl(fd, F_SETFD, FD_CLOEXEC)`。
3. **`struct PlatFile` 字段在 POSIX 是 `int fd`**，与 Windows 的 `HANDLE h` 二进制布局不同；
   但 PlatFile 本身是不透明指针，跨平台 ABI 不共享，无问题。
4. **`plat_arch_name` 不读 auxv**：仅靠编译宏 + `uname(2)`；在特殊架构（RISC-V、s390x）
   会落到 `"unknown"`，可接受（头文件允许 unknown）。
5. **`plat_run_capture` 无超时**：与 Windows 侧一致，子进程永不退出则父进程阻塞在
   `waitpid`。未来如需超时，加 `alarm` 或 `ppoll`，不在本次范围。
6. **`plat_norm_path` 不处理 `~` 和环境变量展开**：Windows 侧也不处理，保持对齐。
7. **符号链接**：`stat(2)` 不跟踪 symlink（用 `lstat` 才跟踪差异）；Windows 侧
   `GetFileAttributesW` 默认跟踪 symlink，行为近似但不完全等价。v0.1 不依赖 symlink 语义。

## 6. 文件清单

- `src/platform_posix.c` — 本文件的实现本体。
- `tools/build_posix.sh` — Linux 构建脚本（gcc -std=c11 -Wall -Wextra -Werror -O2）。
- `tools/build_posix.ps1` — Windows 侧前置检查；检测到非 Linux 环境直接报错退出，不假跑。
- `tests/platform_posix.ps1` — Linux 上跑的语义断言集；找不到二进制明确报错。
- `build/posix_status.md` — 本任务的状态与证据。