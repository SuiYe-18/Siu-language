/* ELF artifact packer for --pc=elf.
 *
 * The runtime is a normal ELF executable. Appending data to an ELF file is safe:
 * the loader maps the program headers and ignores bytes after the last mapped
 * segment. Layout:
 *
 *   [runtime ELF][SIUD payload][20-byte footer]
 *
 * Footer: "SIUE", version, payload length, bytecode CRC32, source-package length.
 * rt_main_posix reads it from /proc/self/exe and runs the embedded bytecode.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>

#include "elf_pack.h"
#include "bytecode.h"

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static unsigned char *read_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

bool elf_pack(const char *runtime_path,
              const unsigned char *siuc, size_t siuc_len,
              const unsigned char *srcpkg, size_t src_len,
              const char *out_path,
              char *err, size_t errcap) {
    if (err && errcap) err[0] = '\0';
    if (siuc_len > UINT32_MAX || src_len > UINT32_MAX ||
        siuc_len + src_len + 20 > UINT32_MAX) {
        if (err) snprintf(err, errcap, "payload is too large for the 32-bit footer");
        return false;
    }

    size_t runtime_len = 0;
    unsigned char *runtime = read_all(runtime_path, &runtime_len);
    if (!runtime) {
        if (err) snprintf(err, errcap, "cannot read runtime ELF: %s", runtime_path);
        return false;
    }

    uint32_t crc = siu_crc32(siuc, siuc_len);
    uint32_t payload_len = (uint32_t)(20u + siuc_len + src_len);
    unsigned char siud[20];
    memcpy(siud, "SIUD", 4);
    put32(siud + 4, 1);
    put32(siud + 8, (uint32_t)siuc_len);
    put32(siud + 12, crc);
    put32(siud + 16, (uint32_t)src_len);

    unsigned char footer[20];
    memcpy(footer, "SIUE", 4);
    put32(footer + 4, 1);
    put32(footer + 8, payload_len);
    put32(footer + 12, crc);
    put32(footer + 16, (uint32_t)src_len);

    FILE *out = fopen(out_path, "wb");
    if (!out) {
        free(runtime);
        if (err) snprintf(err, errcap, "cannot write %s", out_path);
        return false;
    }
    bool ok = fwrite(runtime, 1, runtime_len, out) == runtime_len &&
              fwrite(siud, 1, sizeof siud, out) == sizeof siud &&
              (siuc_len == 0 || fwrite(siuc, 1, siuc_len, out) == siuc_len) &&
              (src_len == 0 || fwrite(srcpkg, 1, src_len, out) == src_len) &&
              fwrite(footer, 1, sizeof footer, out) == sizeof footer;
    free(runtime);
    if (fclose(out) != 0) ok = false;
    if (!ok) {
        remove(out_path);
        if (err) snprintf(err, errcap, "failed while writing %s", out_path);
        return false;
    }
    chmod(out_path, 0755);
    return true;
}
