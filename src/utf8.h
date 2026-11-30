/* Siu UTF-8 基础设施（docs/07 §5）
 * 约定：所有长度/索引按 Unicode 码点；内部同时缓存字节长度与码点数量。
 */
#ifndef SIU_UTF8_H
#define SIU_UTF8_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* 校验整段 UTF-8。返回 0 表示合法；否则返回第一个非法字节偏移（0 基）。
 * 允许并自动跳过开头 BOM（EF BB BF）由调用方处理，本函数不特殊对待 BOM。 */
size_t utf8_validate(const unsigned char *buf, size_t len);

/* 统计码点数量（输入必须是已验证合法的 UTF-8） */
size_t utf8_count_cp(const char *s, size_t len_bytes);

/* 解码 at 处的码点；成功返回 true 并写入 *cp 和 *next（下一码点字节偏移）。
 * at 越界或字节非法返回 false。 */
bool utf8_decode_at(const char *s, size_t len, size_t at, uint32_t *cp, size_t *next);

/* 把码点编码为 UTF-8；返回 malloc 的 NUL 结尾缓冲区，*out_len 为字节数（可传 NULL） */
char *utf8_encode_cp(uint32_t cp, size_t *out_len);

/* 第 cp_index 个码点的字节偏移；cp_index == 码点总数时返回 len_bytes。
 * 越界返回 (size_t)-1。 */
size_t utf8_byte_of_cp(const char *s, size_t len_bytes, size_t cp_index);

/* 把码点拼进缓冲区（追加，不分配）；返回写入的字节数；非法码点返回 0 */
size_t utf8_write_cp(char *dst, uint32_t cp);

#endif /* SIU_UTF8_H */
