#ifndef SIU_ELF_PACK_H
#define SIU_ELF_PACK_H
#include <stdbool.h>
#include <stddef.h>

bool elf_pack(const char *runtime_path,
              const unsigned char *siuc, size_t siuc_len,
              const unsigned char *srcpkg, size_t src_len,
              const char *out_path,
              char *err, size_t errcap);

#endif
