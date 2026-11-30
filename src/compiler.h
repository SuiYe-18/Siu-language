/* Siu 编译入口：源码 → 模块图 → 字节码 Program（docs/01 §3）
 * 有 error 级诊断时返回 NULL，且调用方绝不能写 .siuc（N2）。
 */
#ifndef SIU_COMPILER_H
#define SIU_COMPILER_H

#include "bytecode.h"
#include "diag.h"
#include "resolver.h"

Program *siu_compile_entry(const char *entry_path, DiagList *diags, SourceSet *sources);

#endif /* SIU_COMPILER_H */
