/* Siu PE32+ artifact writer and source package (docs/09 route B).
 *
 * Build time (siu build): reads the prebuilt runtime image bin/run-time/exepc_runtime.bin,
 * copies its existing sections byte for byte, appends a .siud section (embedded .siuc + source package),
 * disables ASLR, and produces a self-contained exe. gcc/link/ld are never invoked.
 *
 * Runtime (rt_main): only uses pe_unpack_sources to unpack the source package.
 */
#ifndef SIU_PE_H
#define SIU_PE_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "diag.h"   /* SourceSet */

/* Assemble the runtime image + .siuc bytes + source package into a self-contained PE32+ exe.
 * image_path: bin/run-time/exepc_runtime.bin (a valid PE32+).
 * siuc/siuc_len: complete .siuc container bytes (embedded in .siud after CRC validation).
 * srcpkg/srcpkg_len: source package produced by pe_pack_sources (may be NULL/0).
 * out_exe: target exe (write .tmp first, then replace atomically).
 * Returns false on failure; errbuf receives the reason; no partial file is left behind. */
bool pe_build_exe(const char *image_path,
                  const unsigned char *siuc, size_t siuc_len,
                  const unsigned char *srcpkg, size_t srcpkg_len,
                  const char *out_exe,
                  char *errbuf, size_t errcap);

/* Pack the (path,text) list into a source package blob (malloc'd; caller frees with siu_free).
 * paths/texts are parallel arrays; textlens may be NULL (then strlen is used). Returns NULL on failure. */
unsigned char *pe_pack_sources(char **paths, char **texts, const size_t *textlens,
                               size_t n, size_t *out_len);

/* Unpack the blob produced by pe_pack_sources into a SourceSet. Returns 0 on success, -1 if corrupt. */
int pe_unpack_sources(const unsigned char *blob, size_t len, SourceSet *ss);

#endif /* SIU_PE_H */
