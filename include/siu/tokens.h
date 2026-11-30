/* `siu tokens <file.siu> [--json]` —— docs/08 §3 机器可读 token 流契约。
 *
 * 本头文件是 token 子命令的唯一对外入口；kind 字符串投影见 docs/08 §1。
 * 本模块不做任何语义判断：词法错误由 lexer 记入 DiagList，本模块只负责
 * 把 token 流按契约打印到 stdout、把诊断渲染到 stderr。
 */
#ifndef SIU_TOKENS_H
#define SIU_TOKENS_H

typedef struct SourceSet SourceSet;

/* 对外 kind 字符串（docs/08 §1.10）。TokenKind 未知时回退 "ERROR"。 */
const char *siu_token_kind_name(int kind);

/* 执行 `siu tokens <file> [--json]`。
 * json_mode != 0 → stdout 每行一个 JSON 对象（字段顺序见 docs/08 §3.2）；
 * json_mode == 0 → stdout 人读表格。
 * 返回进程退出码：
 *   0  成功（无词法错误）
 *   64 用法错误（缺文件 / 多文件 / 未知选项——由 main.c 先行拦截，这里兜底）
 *   65 词法错误（stdout 仍输出完整 token 流，诊断走 stderr）
 *   66 输入文件不存在 / 不可读（SIU-E0601）
 *   74 读取失败或超过 64 MiB 上限（SIU-E0602）
 */
int siu_cmd_tokens(const char *file, int json_mode, SourceSet *sources);

#endif /* SIU_TOKENS_H */
