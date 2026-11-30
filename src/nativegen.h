/* Siu 原生后端（M1）：resolved AST -> x64 机器码 -> 手写 PE32+ .exe。
 *
 * 路线：Siu AST -> x64 machine code -> hand-written PE（不内嵌 siurt_image.bin，
 *       不产 .siud 节，不走解释器容器）。
 *
 * 仅支持 M1 子集；范围外构造一律通过 diags 报 SEV_ERROR(SIU-E0403)，不静默降级。
 * 成功时把原生 exe 写到 out_exe，返回 true；失败/不支持返回 false（diags 已填）。
 *
 * PE 布局/导入表配方借鉴自 D:\CBBC\src\pe.c 与 D:\CBBC\src\codegen.c 的 build_idata()，
 * 详见 build/nativecodegen/01_cbbc_assessment.md。
 */
#ifndef SIU_NATIVEGEN_H
#define SIU_NATIVEGEN_H

#include <stddef.h>
#include <stdbool.h>
#include "diag.h"

/* entry_path: 入口 .siu；out_exe: 输出 exe 路径；
 * sources: 调用方持有的 SourceSet（resolver 会把源码登记进去，供诊断渲染用）。
 * 失败时 diags 追加错误。 */
bool siu_native_build(const char *entry_path, DiagList *diags,
                      const char *out_exe, SourceSet *sources);

#endif /* SIU_NATIVEGEN_H */
