/* Siu PE32+ 产物写出器（docs/09 路线 B）。
 *
 * 策略：运行时镜像 siurt_image.bin 本身是 gcc/MinGW 产出的合法 PE32+，
 * 我们保留它全部既有节（.text/.rdata/.data/.idata/.pdata/... 及其数据目录），
 * 仅做"外科手术"：NumberOfSections+1、SizeOfImage 扩展、关闭 ASLR，
 * 并追加一个 .siud 节承载用户字节码与源码包。不重定位任何既有 RVA，
 * 因为镜像仍被装载在其首选 ImageBase（0x140000000，关闭 DYNAMIC_BASE）。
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

/* Optional Header (PE32+) 字段偏移 */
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

/* 读取整个文件；失败返回 NULL。 */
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
        if (errcap) snprintf(errbuf, errcap, "无法读取运行时镜像 “%s”", image_path);
        return false;
    }

    bool ok = false;
    unsigned char *out = NULL;
    char *tmp = NULL;

    /* ---- 解析 DOS / PE 头 ---- */
    do {
        if (img_len < 0x40 || img[0] != 'M' || img[1] != 'Z') {
            snprintf(errbuf, errcap, "运行时镜像不是 MZ/PE");
            break;
        }
        uint32_t e_lfanew = rd32(img + 0x3C);
        if ((size_t)e_lfanew + 24 > img_len) {
            snprintf(errbuf, errcap, "运行时镜像 PE 头越界");
            break;
        }
        unsigned char *nt = img + e_lfanew;
        if (memcmp(nt, "PE\0\0", 4) != 0) {
            snprintf(errbuf, errcap, "运行时镜像缺 PE\\0\\0 签名");
            break;
        }
        unsigned char *fh = nt + 4;                 /* COFF FileHeader */
        unsigned char *oh = nt + 24;                /* OptionalHeader */
        uint16_t machine = rd16(fh + 0);
        uint16_t num_sec = rd16(fh + 2);
        uint16_t opt_size = rd16(fh + 16);   /* SizeOfOptionalHeader */
        if (machine != 0x8664u) {
            snprintf(errbuf, errcap, "运行时镜像 Machine=0x%X 非 AMD64", machine);
            break;
        }
        if (rd16(oh + 0) != 0x20Bu) {
            snprintf(errbuf, errcap, "运行时镜像 Optional Magic 非 PE32+");
            break;
        }
        unsigned char *sect_tab = nt + 24 + opt_size;
        if ((size_t)(num_sec + 1) * SCN_HDR_SIZE > img_len - (size_t)(sect_tab - img)) {
            snprintf(errbuf, errcap, "运行时镜像节表越界");
            break;
        }

        uint32_t sect_align = rd32(oh + OH_SECTALIGN);
        uint32_t file_align = rd32(oh + OH_FILEALIGN);
        uint32_t size_of_img = rd32(oh + OH_SIZEOFIMG);
        uint32_t size_of_hdr = rd32(oh + OH_SIZEOFHDR);
        if (sect_align == 0 || file_align == 0) {
            snprintf(errbuf, errcap, "运行时镜像对齐字段为 0");
            break;
        }

        /* 现有节原始数据最大末尾；文件可能还有 overlay，取二者较大者，
         * 新节 raw 必须排在整个既有文件之后，绝不覆盖既有字节。 */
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

        /* ---- 组装 .siud 载荷 ---- */
        uint32_t crc = siu_crc32(siuc, siuc_len);
        size_t payload_len = 20u + siuc_len + srcpkg_len;
        unsigned char *payload = siu_malloc(payload_len);
        if (!payload) { snprintf(errbuf, errcap, "内存不足"); break; }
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

        /* 头区是否有空间多放一个节表项 */
        size_t need_hdr = (size_t)(sect_tab - img) + (size_t)(num_sec + 1) * SCN_HDR_SIZE;
        if (need_hdr > size_of_hdr) {
            siu_free(payload);
            snprintf(errbuf, errcap, "运行时镜像头区不足，无法追加节");
            break;
        }

        /* ---- 构造输出：复制镜像，打补丁，追加节 ---- */
        size_t out_len = new_raw_ptr + new_raw_sz;
        out = siu_malloc(out_len);
        if (!out) { siu_free(payload); snprintf(errbuf, errcap, "内存不足"); break; }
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

        /* 新节表项 */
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

        /* ---- 原子写：先写 .tmp 再替换 ---- */
        size_t tlen = strlen(out_exe) + 8;
        tmp = siu_malloc(tlen);
        if (!tmp) { snprintf(errbuf, errcap, "内存不足"); break; }
        snprintf(tmp, tlen, "%s.tmp", out_exe);

        FILE *f = fopen(tmp, "wb");
        if (!f) { snprintf(errbuf, errcap, "无法创建临时文件 “%s”", tmp); break; }
        size_t written = fwrite(out, 1, out_len, f);
        int close_rc = fclose(f);
#ifdef SIU_ENABLE_TEST_HOOKS
        /* 确定性故障注入（仅测试钩子构建生效，生产构建零影响）：
         *   SIU_TEST_FAIL_FCLOSE_PE=1  → 强制收尾 fclose 报非零，
         *   触发 "written!=out_len || close_rc!=0" 失败分支。
         * 真实 fclose 已执行（数据已 flush 到临时文件），这里只覆盖返回值；
         * 同时把临时文件快照到 <tmp>.snap 作为取证（生产路径随后 remove(tmp)），
         * 用以证明"损坏的临时文件不会被 rename 成正式 .exe"。
         * 仅当真实 fclose 已成功时才注入，避免掩盖真实故障。 */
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
            snprintf(errbuf, errcap, "写临时文件不完整");
            break;
        }
        remove(out_exe);
        if (rename(tmp, out_exe) != 0) {
            remove(tmp);
            snprintf(errbuf, errcap, "替换 “%s” 失败", out_exe);
            break;
        }
        ok = true;
    } while (0);

    siu_free(out);
    siu_free(tmp);
    siu_free(img);
    return ok;
}

/* ---------------- 源码包 ----------------
 * 布局（小端、无对齐）：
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
        /* ss_add 拷贝文本；这里传 NUL 结尾副本 */
        char *text = siu_malloc(tl + 1);
        if (!text) { siu_free(path); return -1; }
        memcpy(text, blob + pos, tl); text[tl] = '\0'; pos += tl;
        ss_add(ss, path, text, tl);
        siu_free(path);
        siu_free(text);
    }
    return 0;
}
