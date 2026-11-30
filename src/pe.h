/* Siu PE32+ 产物写出器与源码包（docs/09 路线 B）。
 *
 * 构建期（siu build）：读取预编译运行时镜像 runtime/siurt_image.bin，
 * 逐字节复制其原有节，追加一个 .siud 节（内嵌 .siuc + 源码包），
 * 关闭 ASLR，产出自包含 exe。不启动 gcc/link/ld。
 *
 * 运行期（rt_main）：只用 pe_unpack_sources 解包源码包。
 */
#ifndef SIU_PE_H
#define SIU_PE_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "diag.h"   /* SourceSet */

/* 把运行时镜像 + .siuc 字节 + 源码包组装成自包含 PE32+ exe。
 * image_path: runtime/siurt_image.bin（一份合法 PE32+）。
 * siuc/siuc_len: 完整 .siuc 容器字节（CRC 校验后嵌入 .siud）。
 * srcpkg/srcpkg_len: pe_pack_sources 产出的源码包（可为 NULL/0）。
 * out_exe: 目标 exe（先写 .tmp 再原子替换）。
 * 失败返回 false，errbuf 写原因；不产生半截文件。 */
bool pe_build_exe(const char *image_path,
                  const unsigned char *siuc, size_t siuc_len,
                  const unsigned char *srcpkg, size_t srcpkg_len,
                  const char *out_exe,
                  char *errbuf, size_t errcap);

/* 把 (path,text) 列表打包成源码包 blob（malloc，调用方用 siu_free 释放）。
 * paths/texts 为平行数组；textlens 可为 NULL（此时用 strlen）。失败返回 NULL。 */
unsigned char *pe_pack_sources(char **paths, char **texts, const size_t *textlens,
                               size_t n, size_t *out_len);

/* 把 pe_pack_sources 产出的 blob 解包进 SourceSet。返回 0 成功，-1 损坏。 */
int pe_unpack_sources(const unsigned char *blob, size_t len, SourceSet *ss);

#endif /* SIU_PE_H */
