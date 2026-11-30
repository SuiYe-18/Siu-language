/* Siu 语法分析入口（docs/02 §4）
 * 解析器负责错误恢复：一次报告多条诊断，不因第一条错误停摆。
 */
#ifndef SIU_PARSER_H
#define SIU_PARSER_H

#include <stddef.h>
#include "ast.h"
#include "diag.h"
#include "common.h"

/* 解析整份源码，构建 N_PROGRAM 节点。永不返回 NULL（顶层节点总会建立）。
 * 所有语法错误写入 diags；调用方用 dl_error_count() 判断是否成功。 */
Node *parse_program(AstArena *ar, const char *file, const char *src, size_t len,
                    DiagList *diags, SourceSet *sources, StrPool *pool);

#endif /* SIU_PARSER_H */
