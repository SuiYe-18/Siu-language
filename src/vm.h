/* Siu 虚拟机接口（docs/05 §4–§6）
 * 强制：Siu 函数调用一律走堆上帧栈，绝不用 C 递归；错误全部经彻底诊断返回。
 */
#ifndef SIU_VM_H
#define SIU_VM_H

#include <stdint.h>
#include <stdbool.h>
#include "status.h"
#include "value.h"
#include "diag.h"
#include "bytecode.h"

typedef struct VM VM;

VM  *vm_new(Program *prog, int64_t step_limit, bool trace_mode);
void vm_free(VM *vm);

/* 执行入口模块，正常结束返回 S_OK。失败时 vm_has_error() 为 true。 */
Status vm_run(VM *vm, Value *result);

/* 运行指定模块（按 modules 下标），用于模块初始化。 */
Status vm_run_module(VM *vm, int module_index, Value *out);

/* 供标准库回调使用（list.map 等）。Siu 闭包会压入新帧并就地执行到返回。 */
Status vm_call_value(VM *vm, Value fn, int argc, const Value *argv,
                     const Span *call_span, Value *out);

bool              vm_has_error(const VM *vm);
const Diagnostic *vm_error(const VM *vm);
void              vm_clear_error(VM *vm);

/* 产生一条运行期诊断；返回 S_ERR 以便 `return vm_raise(...)`。 */
Status vm_raise(VM *vm, const Span *span, const char *code, const char *fmt, ...);
/* 产生 SIU-E9000（内部错误），msg 必须是人话；internal_id 形如 "vm-bad-opcode"。 */
Status vm_internal(VM *vm, const char *internal_id, const char *fmt, ...);

const Span *vm_current_span(const VM *vm);

/* 程序参数（env.args 使用，不含脚本名） */
void    vm_set_argv(VM *vm, int argc, char **argv);
int     vm_argc(const VM *vm);
char  **vm_argv(VM *vm);

Program *vm_program(VM *vm);

/* 源码访问：assert 的表达式文本、diag 渲染都依赖它 */
void  vm_set_sources(VM *vm, SourceSet *sources);
bool  vm_span_text(VM *vm, const Span *span, char *buf, size_t cap);

/* --no-warn 与运行期警告计数（mod_diag.warn 使用） */
void  vm_set_no_warn(VM *vm, bool value);
bool  vm_no_warn(const VM *vm);
void  vm_add_suppressed_warning(VM *vm, int n);
int   vm_suppressed_warnings(const VM *vm);

/* os.exit：立即结束，退出码原样返回（不打印诊断） */
void  vm_signal_exit(VM *vm, int code);
bool  vm_exited(const VM *vm);
int   vm_exit_code(const VM *vm);

#endif /* SIU_VM_H */
