/* Siu PE32+ artifact writer (docs/09 route B).
 *
 * Strategy: the runtime image exepc_runtime.bin itself is a valid PE32+ produced by gcc/MinGW;
 * we keep all its existing sections (.text/.rdata/.data/.idata/.pdata/... and their data directories)
 * and perform only "surgery": NumberOfSections+1, extend SizeOfImage, disable ASLR,
 * and append a .siud section to hold the user bytecode and source package. No existing RVA is relocated,
 * because the image is still loaded at its preferred ImageBase (0x140000000, DYNAMIC_BASE disabled).
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "common.h"
#include "bytecode.h"   /* siu_crc32 */
#include "pe.h"

#define SIUD_VERSION   1u
#define SCN_HDR_SIZE   40u

/* Optional Header (PE32+) field offsets */
#define OH_ENTRY       0x10u
#define OH_IMAGEBASE   0x18u
#define OH_SECTALIGN   0x20u
#define OH_FILEALIGN   0x24u
#define OH_SIZEOFIMG   0x38u
#define OH_SIZEOFHDR   0x3Cu
#define OH_DLLCHAR     0x46u

#define IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA 0x0020u
#define IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE    0x0040u

#define IMAGE_SCN_CNT_INITIALIZED_DATA 0x00000040u
#define IMAGE_SCN_MEM_READ             0x40000000u

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}
static void wr32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}
static size_t align_up(size_t v, size_t a)
{
    return (v + a - 1) / a * a;
}

/* Read the whole file; returns NULL on failure. */
static unsigned char *read_whole(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    unsigned char *buf = siu_malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); siu_free(buf);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

bool pe_build_exe(const char *image_path,
                  const unsigned char *siuc, size_t siuc_len,
                  const unsigned char *srcpkg, size_t srcpkg_len,
                  const char *out_exe,
                  char *errbuf, size_t errcap)
{
    size_t img_len = 0;
    unsigned char *img = read_whole(image_path, &img_len);
    if (!img) {
        if (errcap) snprintf(errbuf, errcap, "Cannot read runtime image \"%s\"", image_path);
        return false;
    }

    bool ok = false;
    unsigned char *out = NULL;
    char *tmp = NULL;

    /* ---- Parse the DOS / PE headers ---- */
    do {
        if (img_len < 0x40 || img[0] != 'M' || img[1] != 'Z') {
            snprintf(errbuf, errcap, "Runtime image is not MZ/PE");
            break;
        }
        uint32_t e_lfanew = rd32(img + 0x3C);
        if ((size_t)e_lfanew + 24 > img_len) {
            snprintf(errbuf, errcap, "Runtime image PE header out of range");
            break;
        }
        unsigned char *nt = img + e_lfanew;
        if (memcmp(nt, "PE\0\0", 4) != 0) {
            snprintf(errbuf, errcap, "Runtime image is missing the PE\\0\\0 signature");
            break;
        }
        unsigned char *fh = nt + 4;                 /* COFF FileHeader */
        unsigned char *oh = nt + 24;                /* OptionalHeader */
        uint16_t machine = rd16(fh + 0);
        uint16_t num_sec = rd16(fh + 2);
        uint16_t opt_size = rd16(fh + 16);   /* SizeOfOptionalHeader */
        if (machine != 0x8664u) {
            snprintf(errbuf, errcap, "Runtime image Machine=0x%X is not AMD64", machine);
            break;
        }
        if (rd16(oh + 0) != 0x20Bu) {
            snprintf(errbuf, errcap, "Runtime image Optional Magic is not PE32+");
            break;
        }
        unsigned char *sect_tab = nt + 24 + opt_size;
        if ((size_t)(num_sec + 1) * SCN_HDR_SIZE > img_len - (size_t)(sect_tab - img)) {
            snprintf(errbuf, errcap, "Runtime image section table out of range");
            break;
        }

        uint32_t sect_align = rd32(oh + OH_SECTALIGN);
        uint32_t file_align = rd32(oh + OH_FILEALIGN);
        uint32_t size_of_img = rd32(oh + OH_SIZEOFIMG);
        uint32_t size_of_hdr = rd32(oh + OH_SIZEOFHDR);
        if (sect_align == 0 || file_align == 0) {
            snprintf(errbuf, errcap, "Runtime image alignment fields are 0");
            break;
        }

        /* Largest end of the existing sections' raw data; the file may also have an overlay,
         * so take the larger of the two. The new section's raw data must follow the entire existing file;
         * never overwrite existing bytes. */
        size_t max_raw_end = img_len;
        for (uint16_t i = 0; i < num_sec; i++) {
            unsigned char *s = sect_tab + (size_t)i * SCN_HDR_SIZE;
            uint32_t raw_ptr = rd32(s + 0x14);
            uint32_t raw_sz = rd32(s + 0x10);
            size_t end = (size_t)raw_ptr + raw_sz;
            if (end > max_raw_end) max_raw_end = end;
        }
        size_t new_raw_ptr = align_up(max_raw_end, file_align);
        uint32_t new_rva = (uint32_t)align_up(size_of_img, sect_align);

        /* ---- Assemble the .siud payload ---- */
        uint32_t crc = siu_crc32(siuc, siuc_len);
        size_t payload_len = 20u + siuc_len + srcpkg_len;
        unsigned char *payload = siu_malloc(payload_len);
        if (!payload) { snprintf(errbuf, errcap, "Out of memory"); break; }
        unsigned char *w = payload;
        memcpy(w, "SIUD", 4); w += 4;
        wr32(w, SIUD_VERSION); w += 4;
        wr32(w, (uint32_t)siuc_len); w += 4;
        wr32(w, crc); w += 4;
        wr32(w, (uint32_t)srcpkg_len); w += 4;
        if (siuc_len) { memcpy(w, siuc, siuc_len); w += siuc_len; }
        if (srcpkg_len) { memcpy(w, srcpkg, srcpkg_len); w += srcpkg_len; }

        uint32_t new_raw_sz = (uint32_t)align_up(payload_len, file_align);
        uint32_t new_size_of_img = new_rva + (uint32_t)align_up(payload_len, sect_align);

        /* Whether the header has room for one more section table entry */
        size_t need_hdr = (size_t)(sect_tab - img) + (size_t)(num_sec + 1) * SCN_HDR_SIZE;
        if (need_hdr > size_of_hdr) {
            siu_free(payload);
            snprintf(errbuf, errcap, "Runtime image header has no room to append a section");
            break;
        }

        /* ---- Build the output: copy the image, patch it, append the section ---- */
        size_t out_len = new_raw_ptr + new_raw_sz;
        out = siu_malloc(out_len);
        if (!out) { siu_free(payload); snprintf(errbuf, errcap, "Out of memory"); break; }
        memcpy(out, img, img_len);
        memset(out + img_len, 0, out_len - img_len);

        unsigned char *nt2 = out + e_lfanew;
        unsigned char *fh2 = nt2 + 4;
        unsigned char *oh2 = nt2 + 24;
        unsigned char *st2 = nt2 + 24 + opt_size;

        wr16(fh2 + 2, (uint16_t)(num_sec + 1));
        wr32(oh2 + OH_SIZEOFIMG, new_size_of_img);
        uint16_t dllc = rd16(oh2 + OH_DLLCHAR);
        dllc &= (uint16_t)~(IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA |
                            IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE);
        wr16(oh2 + OH_DLLCHAR, dllc);

        /* New section table entry */
        unsigned char *ns = st2 + (size_t)num_sec * SCN_HDR_SIZE;
        memset(ns, 0, SCN_HDR_SIZE);
        memcpy(ns, ".siud", 5);
        wr32(ns + 0x08, (uint32_t)payload_len);   /* VirtualSize */
        wr32(ns + 0x0C, new_rva);                 /* VirtualAddress */
        wr32(ns + 0x10, new_raw_sz);              /* SizeOfRawData */
        wr32(ns + 0x14, (uint32_t)new_raw_ptr);   /* PointerToRawData */
        wr32(ns + 0x24, IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ);

        memcpy(out + new_raw_ptr, payload, payload_len);
        siu_free(payload);

        /* ---- Atomic write: write .tmp first, then replace ---- */
        size_t tlen = strlen(out_exe) + 8;
        tmp = siu_malloc(tlen);
        if (!tmp) { snprintf(errbuf, errcap, "Out of memory"); break; }
        snprintf(tmp, tlen, "%s.tmp", out_exe);

        FILE *f = fopen(tmp, "wb");
        if (!f) { snprintf(errbuf, errcap, "Cannot create temporary file \"%s\"", tmp); break; }
        size_t written = fwrite(out, 1, out_len, f);
        int close_rc = fclose(f);
#ifdef SIU_ENABLE_TEST_HOOKS
        /* Deterministic fault injection (active only in test-hook builds; zero impact on production):
         *   SIU_TEST_FAIL_FCLOSE_PE=1  ->  force the final fclose to report non-zero,
         *   triggering the "written!=out_len || close_rc!=0" failure branch.
         * The real fclose has already run (data flushed to the temp file); here only the return value is overridden.
         * The temp file is also snapshotted to <tmp>.snap as forensic evidence (the production path then remove(tmp)),
         * to prove that "a corrupt temp file is not renamed into the final .exe".
         * Injection happens only when the real fclose already succeeded, to avoid masking a real failure. */
        if (close_rc == 0) {
            const char *hook = getenv("SIU_TEST_FAIL_FCLOSE_PE");
            if (hook && hook[0] != '\0' && strcmp(hook, "0") != 0) {
                size_t slen = strlen(tmp) + 6;
                char *snap = siu_malloc(slen);
                if (snap) {
                    snprintf(snap, slen, "%s.snap", tmp);
                    FILE *fi = fopen(tmp, "rb");
                    if (fi) {
                        FILE *fo = fopen(snap, "wb");
                        if (fo) {
                            unsigned char buf[65536];
                            size_t n;
                            while ((n = fread(buf, 1, sizeof buf, fi)) > 0)
                                fwrite(buf, 1, n, fo);
                            fclose(fo);
                        }
                        fclose(fi);
                    }
                    siu_free(snap);
                }
                close_rc = -1;
            }
        }
#endif
        if (written != out_len || close_rc != 0) {
            remove(tmp);
            snprintf(errbuf, errcap, "Incomplete write to temporary file");
            break;
        }
        remove(out_exe);
        if (rename(tmp, out_exe) != 0) {
            remove(tmp);
            snprintf(errbuf, errcap, "Failed to replace \"%s\"", out_exe);
            break;
        }
        ok = true;
    } while (0);

    siu_free(out);
    siu_free(tmp);
    siu_free(img);
    return ok;
}

/* ---------------- source package ----------------
 * Layout (little-endian, no alignment):
 *   u32 count
 *   repeat: u32 path_len, path bytes, u32 text_len, text bytes
 */

unsigned char *pe_pack_sources(char **paths, char **texts, const size_t *textlens,
                               size_t n, size_t *out_len)
{
    size_t total = 4;
    for (size_t i = 0; i < n; i++) {
        size_t pl = strlen(paths[i]);
        size_t tl = textlens ? textlens[i] : strlen(texts[i]);
        total += 4 + pl + 4 + tl;
    }
    unsigned char *buf = siu_malloc(total ? total : 1);
    if (!buf) return NULL;
    unsigned char *w = buf;
    w[0] = (unsigned char)(n & 0xFF);
    w[1] = (unsigned char)((n >> 8) & 0xFF);
    w[2] = (unsigned char)((n >> 16) & 0xFF);
    w[3] = (unsigned char)((n >> 24) & 0xFF);
    w += 4;
    for (size_t i = 0; i < n; i++) {
        size_t pl = strlen(paths[i]);
        size_t tl = textlens ? textlens[i] : strlen(texts[i]);
        w[0] = (unsigned char)(pl & 0xFF); w[1] = (unsigned char)((pl >> 8) & 0xFF);
        w[2] = (unsigned char)((pl >> 16) & 0xFF); w[3] = (unsigned char)((pl >> 24) & 0xFF);
        w += 4;
        memcpy(w, paths[i], pl); w += pl;
        w[0] = (unsigned char)(tl & 0xFF); w[1] = (unsigned char)((tl >> 8) & 0xFF);
        w[2] = (unsigned char)((tl >> 16) & 0xFF); w[3] = (unsigned char)((tl >> 24) & 0xFF);
        w += 4;
        memcpy(w, texts[i], tl); w += tl;
    }
    *out_len = total;
    return buf;
}

int pe_unpack_sources(const unsigned char *blob, size_t len, SourceSet *ss)
{
    if (!blob || len < 4) return -1;
    size_t pos = 0;
    uint32_t count = rd32(blob + pos); pos += 4;
    for (uint32_t i = 0; i < count; i++) {
        if (pos + 4 > len) return -1;
        uint32_t pl = rd32(blob + pos); pos += 4;
        if (pos + pl > len) return -1;
        char *path = siu_malloc(pl + 1);
        if (!path) return -1;
        memcpy(path, blob + pos, pl); path[pl] = '\0'; pos += pl;
        if (pos + 4 > len) { siu_free(path); return -1; }
        uint32_t tl = rd32(blob + pos); pos += 4;
        if (pos + tl > len) { siu_free(path); return -1; }
        /* ss_add copies the text; pass a NUL-terminated copy here */
        char *text = siu_malloc(tl + 1);
        if (!text) { siu_free(path); return -1; }
        memcpy(text, blob + pos, tl); text[tl] = '\0'; pos += tl;
        ss_add(ss, path, text, tl);
        siu_free(path);
        siu_free(text);
    }
    return 0;
}
