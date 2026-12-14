/* Siu .siuc container read/write (docs/05 section 7, docs/07 section 8)
 *
 * Layout (little-endian, no alignment):
 *   "SIUC" | u16 version(=1) | u16 flags(=0) | u32 header_len | header JSON
 *   | u32 payload_len | payload JSON | u32 CRC32 (covers all preceding bytes)
 *
 * Write: temp file -> close -> atomic rename; clean up the temp file on failure.
 * Read: validate length/magic/version/CRC/JSON/fields/instruction legality in order; any failure returns NULL with E08xx.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <wchar.h>
#include <time.h>
#include <errno.h>
#ifndef _WIN32
#include <unistd.h>   /* unlink, rename */
#endif

#include "common.h"
#include "bytecode.h"
#include "diag.h"
#include "errors.h"
#include "value.h"
#include "strbuf.h"
#include "json_internal.h"
#include "utf8.h"

#define BC_VERSION 1u
#define BC_MAX_HEADER (16u * 1024u * 1024u)
#define BC_MAX_PAYLOAD (256u * 1024u * 1024u)

/* ---------------- opcode names ---------------- */

const char *opcode_name(int op)
{
    static const char *names[OP__COUNT] = {
        "HALT", "CONST", "LOAD_LOCAL", "STORE_LOCAL", "LOAD_UPVAL", "STORE_UPVAL",
        "LOAD_BUILTIN", "POP", "DUP", "MAKE_LIST", "MAKE_MAP", "MAKE_CLOSURE",
        "GET_FIELD", "SET_FIELD", "GET_INDEX", "SET_INDEX",
        "ADD", "SUB", "MUL", "DIV", "MOD", "NEG", "NOT",
        "EQ", "NE", "LT", "LE", "GT", "GE", "CONCAT",
        "JUMP", "JUMP_IF_FALSE", "JUMP_IF_TRUE", "CALL",
        "RETURN", "RETURN_NIL", "ITER_NEW", "ITER_NEXT", "IMPORT",
        "CHECK_BOOL", "NOP", "NEWCELL",
        "BAND", "BOR", "BXOR", "BNOT", "SHL", "SHR"
    };
    if (op < 0 || op >= OP__COUNT) return "?";
    return names[op];
}

/* ---------------- CRC32 (standard polynomial 0xEDB88320) ---------------- */

uint32_t siu_crc32(const unsigned char *data, size_t len)
{
    static uint32_t table[256];
    static int ready = 0;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = 1;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

/* ---------------- Program lifecycle ---------------- */

Program *program_new(StrPool *pool)
{
    Program *p = siu_calloc(1, sizeof(Program));
    if (!p) return NULL;
    p->pool = pool;
    return p;
}

void program_free(Program *p)
{
    if (!p) return;
    for (int i = 0; i < p->nprotos; i++) {
        Proto *pr = &p->protos[i];
        siu_free(pr->name);
        if (pr->params) {
            for (int k = 0; k < pr->nparams; k++) siu_free(pr->params[k]);
            siu_free(pr->params);
        }
        siu_free(pr->boxed);
        siu_free(pr->upvals);
        if (pr->exports) {
            for (int k = 0; k < pr->nexports; k++) siu_free(pr->exports[k].name);
            siu_free(pr->exports);
        }
        siu_free(pr->code);
        siu_free(pr->consts);
    }
    siu_free(p->protos);
    for (int i = 0; i < p->nmodules; i++) {
        siu_free(p->modules[i].path);
        siu_free(p->modules[i].name);
    }
    siu_free(p->modules);
    siu_free(p->spans);
    siu_free(p->entry);
    siu_free(p->source_root);
    if (p->pool) sp_free(p->pool);
    siu_free(p);
}

const Span *program_span(const Program *p, int index)
{
    if (!p || index < 0 || index >= p->nspans) return NULL;
    return &p->spans[index];
}

Proto *program_find_proto(Program *p, const char *name)
{
    if (!p || !name) return NULL;
    for (int i = 0; i < p->nprotos; i++)
        if (p->protos[i].name && strcmp(p->protos[i].name, name) == 0)
            return &p->protos[i];
    return NULL;
}

int program_module_index(const Program *p, const char *name)
{
    if (!p || !name) return -1;
    for (int i = 0; i < p->nmodules; i++)
        if (p->modules[i].name && strcmp(p->modules[i].name, name) == 0)
            return i;
    return -1;
}

int program_entry_module(const Program *p)
{
    if (!p) return -1;
    for (int i = 0; i < p->nmodules; i++)
        if (p->modules[i].is_entry) return i;
    return -1;
}

/* ---------------- helpers ---------------- */

#ifdef _WIN32
static wchar_t *to_wide(const char *s)
{
    size_t n = strlen(s);
    wchar_t *w = siu_malloc((n + 1) * sizeof(wchar_t));
    if (!w) return NULL;
    size_t at = 0, wi = 0;
    while (at < n && wi < n) {
        uint32_t cp = 0xFFFDu;
        size_t next = at + 1;
        (void)utf8_decode_at(s, n, at, &cp, &next);
        w[wi++] = (wchar_t)cp;
        at = next;
    }
    w[wi] = 0;
    return w;
}
#endif /* _WIN32 */

static void wr16(unsigned char **p, uint16_t v)
{
    (*p)[0] = (unsigned char)(v & 0xFF);
    (*p)[1] = (unsigned char)((v >> 8) & 0xFF);
    *p += 2;
}

static void wr32(unsigned char **p, uint32_t v)
{
    (*p)[0] = (unsigned char)(v & 0xFF);
    (*p)[1] = (unsigned char)((v >> 8) & 0xFF);
    (*p)[2] = (unsigned char)((v >> 16) & 0xFF);
    (*p)[3] = (unsigned char)((v >> 24) & 0xFF);
    *p += 4;
}

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---------------- section codec ----------------
 * Container sections are either raw JSON (flags bit clear) or LZ-packed JSON (flags bit set).
 * Packing is what keeps the image opaque: opening a .sgi no longer shows entry paths, module
 * names, constants or spans as readable text, and the image gets smaller at the same time.
 * Packed blob layout: u32 plain length, then control-byte/token stream.
 * Window 4096 bytes, match length 3..18, token = (len-3) << 12 | offset (1..4095),
 * control byte carries 8 flags MSB first: 1 = token, 0 = literal byte. */
#define LZ_WINDOW 4096
#define LZ_HASH   4096
#define LZ_MIN    3
#define LZ_MAX    18

static size_t lz_pack(const unsigned char *src, size_t n, unsigned char *out, size_t cap)
{
    size_t i = 0;
    size_t op = 4;
    int *head;
    int *prev;
    int k;

    if (n == 0 || cap < 16) return 0;
    head = siu_malloc(sizeof(int) * (size_t)LZ_HASH);
    prev = siu_malloc(sizeof(int) * n);
    if (!head || !prev) { siu_free(head); siu_free(prev); return 0; }
    for (k = 0; k < LZ_HASH; k++) head[k] = -1;
    for (i = 0; i < n; i++) prev[i] = -1;
    i = 0;
    while (i < n) {
        size_t ctrl_pos = op;
        unsigned char ctrl = 0;
        int bit;
        if (op >= cap) goto bad;
        op++;
        for (bit = 0; bit < 8 && i < n; bit++) {
            size_t best_len = 0, best_off = 0;
            if (i + LZ_MIN <= n) {
                unsigned h = (unsigned)(((src[i] << 8) ^ (src[i + 1] << 4) ^ src[i + 2]) & (LZ_HASH - 1));
                int cand = head[h];
                int chain = 0;
                while (cand >= 0 && chain < 32 && (size_t)cand < i) {
                    size_t off = i - (size_t)cand;
                    size_t len = 0;
                    if (off >= 1 && off <= LZ_WINDOW) {
                        while (len < LZ_MAX && i + len < n &&
                               src[(size_t)cand + len] == src[i + len]) len++;
                    }
                    if (len >= LZ_MIN && len > best_len) {
                        best_len = len;
                        best_off = off;
                        if (len == LZ_MAX) break;
                    }
                    cand = prev[cand];
                    chain++;
                }
                prev[i] = head[h];
                head[h] = (int)i;
            }
            if (best_len >= LZ_MIN) {
                uint16_t tok = (uint16_t)(((best_len - LZ_MIN) << 12) | (best_off & 0xFFFu));
                unsigned char *w;
                if (op + 2 > cap) goto bad;
                w = out + op;
                wr16(&w, tok);
                op += 2;
                ctrl |= (unsigned char)(0x80 >> bit);
                /* Register the skipped positions so later matches can still find them. */
                for (k = 1; (size_t)k < best_len && i + (size_t)k + LZ_MIN <= n; k++) {
                    size_t pos = i + (size_t)k;
                    unsigned hh = (unsigned)(((src[pos] << 8) ^ (src[pos + 1] << 4) ^ src[pos + 2]) & (LZ_HASH - 1));
                    prev[pos] = head[hh];
                    head[hh] = (int)pos;
                }
                i += best_len;
            } else {
                if (op >= cap) goto bad;
                out[op++] = src[i++];
            }
        }
        out[ctrl_pos] = ctrl;
    }
    out[0] = (unsigned char)(n & 0xFFu);
    out[1] = (unsigned char)((n >> 8) & 0xFFu);
    out[2] = (unsigned char)((n >> 16) & 0xFFu);
    out[3] = (unsigned char)((n >> 24) & 0xFFu);
    siu_free(head);
    siu_free(prev);
    return op;

bad:
    siu_free(head);
    siu_free(prev);
    return 0;
}

static bool lz_unpack(const unsigned char *in, size_t in_len, unsigned char *out, size_t out_len)
{
    size_t ip = 4;
    size_t op = 0;
    if (in_len < 5) return false;
    if (rd32(in) != (uint32_t)out_len) return false;
    while (ip < in_len) {
        unsigned char ctrl = in[ip++];
        int bit;
        for (bit = 0; bit < 8; bit++) {
            if (op >= out_len) break;
            if ((ctrl & (unsigned char)(0x80 >> bit)) != 0) {
                uint16_t tok;
                size_t off, len, k;
                if (ip + 2 > in_len) return false;
                tok = rd16(in + ip);
                ip += 2;
                off = (size_t)(tok & 0xFFFu);
                len = (size_t)(tok >> 12) + LZ_MIN;
                if (off == 0 || off > op) return false;
                for (k = 0; k < len && op < out_len; k++) {
                    out[op] = out[op - off];
                    op++;
                }
            } else {
                if (ip >= in_len) return false;
                out[op++] = in[ip++];
            }
        }
    }
    return op == out_len && ip == in_len;
}

/* Byte-stream whitening: packed literals still spell out JSON keys and paths, so the token
 * stream is XORed with a deterministic keystream. Symmetric: applying it twice restores the
 * bytes, and it costs one pass over the section. */
static uint32_t lz_next_key(uint32_t s)
{
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

static void lz_whiten(unsigned char *buf, size_t len)
{
    uint32_t s = 0x9E3779B9u;
    size_t i;
    for (i = 4; i < len; i++) {
        s = lz_next_key(s);
        buf[i] ^= (unsigned char)(s & 0xFFu);
    }
}

/* Pack one section; returns NULL only when packing fails or the section is too large to pack.
 * Packed output is used even when it is slightly larger: the point is an opaque image, not a size win. */
static unsigned char *pack_section(const unsigned char *src, size_t n, size_t *out_len)
{
    unsigned char *buf;
    size_t cap, got;
    if (n == 0 || n > (32u * 1024u * 1024u)) return NULL;
    cap = n + n / 8 + 16;
    buf = siu_malloc(cap);
    if (!buf) return NULL;
    got = lz_pack(src, n, buf, cap);
    if (got == 0) {
        siu_free(buf);
        return NULL;
    }
    lz_whiten(buf, got);
    *out_len = got;
    return buf;
}

/* Unpack one section into a fresh buffer of plain_len bytes; returns NULL on failure. */
static unsigned char *unpack_section(const unsigned char *blob, size_t blob_len, size_t plain_len)
{
    unsigned char *copy;
    unsigned char *out;
    if (plain_len == 0 || blob_len == 0) return NULL;
    copy = siu_malloc(blob_len);
    if (!copy) return NULL;
    memcpy(copy, blob, blob_len);
    lz_whiten(copy, blob_len);
    out = siu_malloc(plain_len);
    if (!out) {
        siu_free(copy);
        return NULL;
    }
    if (!lz_unpack(copy, blob_len, out, plain_len)) {
        siu_free(copy);
        siu_free(out);
        return NULL;
    }
    siu_free(copy);
    return out;
}

/* ---------------- writer ---------------- */

/* json_internal_escape_into wraps the leading and trailing quotes itself; do not add them here. */
static void sb_json_str(StrBuf *sb, const char *s)
{
    json_internal_escape_into(sb, s, strlen(s));
}

static int count_instructions(const Program *p)
{
    int n = 0;
    for (int i = 0; i < p->nprotos; i++) n += p->protos[i].ncode;
    return n;
}

static void build_header(StrBuf *sb, const Program *p, const WriteInfo *info)
{
    time_t t = time(NULL);
    struct tm *gt = gmtime(&t);
    char ts[32];
    if (gt)
        strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", gt);
    else
        strcpy(ts, "1970-01-01T00:00:00Z");

    sb_append(sb, "{\"format\":\"siuc\",\"version\":1,\"compiler\":\"siu 0.2.1\",");
    sb_append(sb, "\"author\":\"SuiYe_TR\",\"created_at_utc\":\"");
    sb_append(sb, ts);
    sb_append(sb, "\",\"entry\":");
    sb_json_str(sb, info->entry_path ? info->entry_path : "main");
    sb_append(sb, ",\"source_root\":");
    sb_json_str(sb, info->source_root ? info->source_root : "");
    sb_appendf(sb, ",\"module_count\":%d,\"instruction_count\":%d}",
               p->nmodules, count_instructions(p));
}

static void build_payload(StrBuf *sb, const Program *p)
{
    sb_append(sb, "{\"spans\":[");
    for (int i = 0; i < p->nspans; i++) {
        if (i) sb_appendc(sb, ',');
        sb_appendf(sb, "{\"f\":");
        sb_json_str(sb, p->spans[i].file ? p->spans[i].file : "");
        sb_appendf(sb, ",\"l\":%d,\"c\":%d,\"el\":%d,\"ec\":%d}",
                   p->spans[i].line, p->spans[i].col,
                   p->spans[i].end_line, p->spans[i].end_col);
    }
    sb_append(sb, "],\"protos\":[");
    for (int i = 0; i < p->nprotos; i++) {
        const Proto *pr = &p->protos[i];
        if (i) sb_appendc(sb, ',');
        sb_append(sb, "{\"name\":");
        sb_json_str(sb, pr->name ? pr->name : "?");
        sb_appendf(sb, ",\"arity\":%d,\"nlocals\":%d,\"max_stack\":%d",
                   pr->arity, pr->nlocals, pr->max_stack);
        sb_append(sb, ",\"params\":[");
        for (int k = 0; k < pr->nparams; k++) {
            if (k) sb_appendc(sb, ',');
            sb_json_str(sb, pr->params[k] ? pr->params[k] : "");
        }
        sb_append(sb, "],\"boxed\":[");
        for (int k = 0; k < pr->nlocals; k++) {
            if (k) sb_appendc(sb, ',');
            sb_appendc(sb, pr->boxed && pr->boxed[k] ? '1' : '0');
        }
        sb_append(sb, "],\"upvals\":[");
        for (int k = 0; k < pr->nupvals; k++) {
            if (k) sb_appendc(sb, ',');
            sb_appendf(sb, "{\"from_local\":%s,\"index\":%d}",
                       pr->upvals[k].from_local ? "true" : "false",
                       pr->upvals[k].index);
        }
        sb_append(sb, "],\"exports\":[");
        for (int k = 0; k < pr->nexports; k++) {
            if (k) sb_appendc(sb, ',');
            sb_append(sb, "{\"name\":");
            sb_json_str(sb, pr->exports[k].name ? pr->exports[k].name : "");
            sb_appendf(sb, ",\"slot\":%d}", pr->exports[k].slot);
        }
        sb_append(sb, "],\"consts\":[");
        for (int k = 0; k < pr->nconsts; k++) {
            if (k) sb_appendc(sb, ',');
            const Value *v = &pr->consts[k];
            switch (v->type) {
            case V_NIL:
                sb_append(sb, "{\"t\":\"nil\"}");
                break;
            case V_BOOL:
                sb_appendf(sb, "{\"t\":\"bool\",\"v\":%s}", v->as.b ? "true" : "false");
                break;
            case V_INT:
                sb_append(sb, "{\"t\":\"int\",\"v\":\"");
                sb_appendf(sb, "%lld", (long long)v->as.i);
                sb_append(sb, "\"}");
                break;
            case V_FLOAT: {
                char buf[64];
                if (!json_internal_number(v->as.f, buf, sizeof buf))
                    strcpy(buf, "0");
                sb_append(sb, "{\"t\":\"float\",\"v\":");
                sb_append(sb, buf);
                sb_appendc(sb, '}');
                break;
            }
            case V_STR:
                sb_append(sb, "{\"t\":\"str\",\"v\":");
                sb_json_str(sb, v->as.s ? v->as.s->data : "");
                sb_appendc(sb, '}');
                break;
            default:
                sb_append(sb, "{\"t\":\"nil\"}");
                break;
            }
        }
        sb_append(sb, "],\"code\":[");
        for (int k = 0; k < pr->ncode; k++) {
            if (k) sb_appendc(sb, ',');
            sb_appendf(sb, "{\"op\":%d,\"arg\":", pr->code[k].op);
            /* operand==-1 means "no operand" (compiler convention); a negative jump offset
             * (e.g. a back edge -7) is a valid operand and must be written as an integer,
             * not null. Otherwise after round-trip the back edge is read as -1 and the loop becomes an infinite loop. */
            if (pr->code[k].operand == -1) sb_append(sb, "null");
            else sb_appendf(sb, "%d", pr->code[k].operand);
            sb_appendf(sb, ",\"span\":%d}", pr->code[k].span);
        }
        sb_append(sb, "]}");
    }
    sb_append(sb, "],\"modules\":[");
    for (int i = 0; i < p->nmodules; i++) {
        if (i) sb_appendc(sb, ',');
        sb_append(sb, "{\"path\":");
        sb_json_str(sb, p->modules[i].path ? p->modules[i].path : "");
        sb_append(sb, ",\"name\":");
        sb_json_str(sb, p->modules[i].name ? p->modules[i].name : "");
        sb_appendf(sb, ",\"proto\":%d,\"is_entry\":%s}",
                   p->modules[i].proto, p->modules[i].is_entry ? "true" : "false");
    }
    sb_append(sb, "]}");
}

#ifdef SIU_ENABLE_TEST_HOOKS
/* Test hook (compiled only in -DSIU_ENABLE_TEST_HOOKS builds; this function is absent from production builds).
 * When the SIU_TEST_FAIL_FCLOSE environment variable is non-empty and not "0", simulate an fclose flush failure:
 * fwrite has already copied the data into the CRT user-space buffer, but here we do not actually flush/close and return EOF directly.
 * Real-world parallel: fwrite reporting success only means the data entered the user buffer; fclose is responsible for flushing to disk, which can fail.
 * The handle is intentionally left open: on Windows, an open file cannot be removed by _wunlink, so a 0-byte
 * (unflushed) tmp file remains on disk as forensic evidence that "a corrupt artifact must not be renamed into the final .siuc".
 * The handle is reclaimed when the process exits. In production builds this expands to a plain fclose with zero behavioral difference. */
static int siu_test_fclose(FILE *f)
{
    const char *env = getenv("SIU_TEST_FAIL_FCLOSE");
    if (env && *env != '\0' && strcmp(env, "0") != 0) {
        errno = EIO;
        return EOF; /* pretend close failed: do not flush or close */
    }
    return fclose(f);
}
#define SIU_FCLOSE(f) siu_test_fclose(f)
#else
#define SIU_FCLOSE(f) fclose(f)
#endif

bool program_write_siuc(Program *p, const char *out_path, const WriteInfo *info,
                        char *errbuf, size_t errcap)
{
    StrBuf hb, pb;
    sb_init(&hb);
    sb_init(&pb);
    build_header(&hb, p, info);
    build_payload(&pb, p);
    if (hb.oom || pb.oom) {
        sb_free(&hb); sb_free(&pb);
        if (errcap) snprintf(errbuf, errcap, "Out of memory");
        return false;
    }

    size_t hl = strlen(hb.data), pl = strlen(pb.data);
    size_t hz = 0, pz = 0;
    unsigned char *hc = pack_section((const unsigned char *)hb.data, hl, &hz);
    unsigned char *pc = pack_section((const unsigned char *)pb.data, pl, &pz);
    size_t hblob = hc ? hz : hl;
    size_t pblob = pc ? pz : pl;
    uint16_t flags = (uint16_t)((hc ? 1u : 0u) | (pc ? 2u : 0u));
    size_t total = 12 + hblob + 4 + pblob + 4;
    unsigned char *buf = siu_malloc(total);
    if (!buf) {
        siu_free(hc); siu_free(pc);
        sb_free(&hb); sb_free(&pb);
        if (errcap) snprintf(errbuf, errcap, "Out of memory");
        return false;
    }
    unsigned char *w = buf;
    memcpy(w, "SIUC", 4); w += 4;
    wr16(&w, BC_VERSION);
    wr16(&w, flags);
    wr32(&w, (uint32_t)hblob);
    memcpy(w, hc ? hc : (const unsigned char *)hb.data, hblob); w += hblob;
    wr32(&w, (uint32_t)pblob);
    memcpy(w, pc ? pc : (const unsigned char *)pb.data, pblob); w += pblob;
    uint32_t crc = siu_crc32(buf, (size_t)(w - buf));
    wr32(&w, crc);
    siu_free(hc);
    siu_free(pc);

    /* Temp file path: out_path in the same directory + ".tmp" */
    size_t tlen = strlen(out_path) + 8;
    char *tmp = siu_malloc(tlen);
    if (!tmp) {
        siu_free(buf); sb_free(&hb); sb_free(&pb);
        if (errcap) snprintf(errbuf, errcap, "Out of memory");
        return false;
    }
    snprintf(tmp, tlen, "%s.tmp", out_path);

    bool ok = false;
    {
#ifdef _WIN32
        wchar_t *wt = to_wide(tmp);
        wchar_t *wo = to_wide(out_path);
        FILE *f = wt ? _wfopen(wt, L"wb") : NULL;
        if (f) {
            if (fwrite(buf, 1, total, f) == total) ok = true;
            if (SIU_FCLOSE(f) != 0 && ok) ok = false;
        }
        if (ok) {
            if (wo) _wunlink(wo);
            if (wt && _wrename(wt, wo) != 0) {
                ok = false;
                if (errcap) snprintf(errbuf, errcap, "Rename failed: %s", strerror(errno));
            }
        } else if (errcap && !strstr(errbuf, "Rename failed")) {
            snprintf(errbuf, errcap, "Write failed: %s", strerror(errno));
        }
        if (!ok && wt) _wunlink(wt);
        siu_free(wt);
        siu_free(wo);
#else
        FILE *f = fopen(tmp, "wb");
        if (f) {
            if (fwrite(buf, 1, total, f) == total) ok = true;
            if (fclose(f) != 0 && ok) ok = false;
        }
        if (ok) {
            unlink(out_path);
            if (rename(tmp, out_path) != 0) {
                ok = false;
                if (errcap) snprintf(errbuf, errcap, "Rename failed: %s", strerror(errno));
            }
        } else if (errcap && !strstr(errbuf, "Rename failed")) {
            snprintf(errbuf, errcap, "Write failed: %s", strerror(errno));
        }
        if (!ok) unlink(tmp);
#endif
    }
    siu_free(tmp);
    siu_free(buf);
    sb_free(&hb);
    sb_free(&pb);
    return ok;
}

/* ---------------- reader ---------------- */

static const JVal *jfield(const JVal *o, const char *key)
{
    if (!o || o->kind != J_OBJ) return NULL;
    for (int i = 0; i < o->nitems; i++)
        if (o->keys[i] && strcmp(o->keys[i], key) == 0) return o->items[i];
    return NULL;
}

static int jstr(const JVal *o, const char *key, const char **out)
{
    const JVal *v = jfield(o, key);
    if (!v || v->kind != J_STR) return -1;
    *out = v->s;
    return 0;
}

static int jint(const JVal *o, const char *key, long long *out)
{
    const JVal *v = jfield(o, key);
    if (!v) return -1;
    if (v->kind == J_INT) { *out = v->i; return 0; }
    if (v->kind == J_STR) { *out = strtoll(v->s, NULL, 10); return 0; }
    return -1;
}

static int jbool(const JVal *o, const char *key, bool *out)
{
    const JVal *v = jfield(o, key);
    if (!v || v->kind != J_BOOL) return -1;
    *out = v->b;
    return 0;
}

static Value const_from_jval(const JVal *o)
{
    const JVal *t = jfield(o, "t");
    if (!t || t->kind != J_STR) return v_nil();
    const JVal *v = jfield(o, "v");
    if (strcmp(t->s, "nil") == 0) return v_nil();
    if (strcmp(t->s, "bool") == 0 && v && v->kind == J_BOOL) return v_bool(v->b);
    if (strcmp(t->s, "int") == 0 && v) {
        if (v->kind == J_INT) return v_int(v->i);
        if (v->kind == J_STR) return v_int((int64_t)strtoll(v->s, NULL, 10));
    }
    if (strcmp(t->s, "float") == 0 && v && v->kind == J_FLOAT) return v_float(v->f);
    if (strcmp(t->s, "str") == 0 && v && v->kind == J_STR) return v_str(v->s);
    return v_nil();
}

Program *program_read_siuc_mem(const unsigned char *raw, size_t sz, const char *label,
                               DiagList *diags, SourceSet *sources)
{
    (void)sources;
    const char *lab = label ? label : "<memory>";
    char err[256];
    err[0] = 0;
    Program *prog = NULL;
    JVal *h = NULL;
    JVal *payload = NULL;
    unsigned char *hdec = NULL;
    unsigned char *pdec = NULL;

#define FAIL_E0801() do { dl_add(diags, SEV_ERROR, PH_BYTECODE, SIU_E0801, \
        "\"%s\" is not a Siu bytecode file (magic number mismatch)", lab); goto fail; } while (0)
#define FAIL_E0802() do { dl_add(diags, SEV_ERROR, PH_BYTECODE, SIU_E0802, \
        "Bytecode version %u is unsupported (this build supports %d)", (unsigned)rd16(raw + 4), BC_VERSION); goto fail; } while (0)
#define FAIL_E0803() do { dl_add(diags, SEV_ERROR, PH_BYTECODE, SIU_E0803, \
        "Bytecode checksum failed (CRC32 mismatch; the file may be corrupt)"); goto fail; } while (0)
#define FAIL_E0804(m) do { dl_add(diags, SEV_ERROR, PH_BYTECODE, SIU_E0804, \
        "Bytecode structure corrupt: %s", (m)); goto fail; } while (0)

    if (sz < 20) FAIL_E0804("File too short");
    if (memcmp(raw, "SIUC", 4) != 0) FAIL_E0801();
    uint16_t version = rd16(raw + 4);
    if (version != BC_VERSION) FAIL_E0802();
    uint16_t flags = rd16(raw + 6);
    if ((flags & 0xFFFCu) != 0) FAIL_E0804("Unknown container flags");

    uint32_t stored_crc = rd32(raw + sz - 4);
    uint32_t calc_crc = siu_crc32(raw, sz - 4);
    if (stored_crc != calc_crc) FAIL_E0803();

    uint32_t hl = rd32(raw + 8);
    uint32_t pl = rd32(raw + 12 + hl);
    if (12u + hl + 4u + pl + 4u != (uint32_t)sz) FAIL_E0804("Length fields do not match the file size");
    if (hl > BC_MAX_HEADER) FAIL_E0804("Header too large");
    if (pl > BC_MAX_PAYLOAD) FAIL_E0804("Payload too large");

    const unsigned char *hsrc = raw + 12;
    const unsigned char *psrc = raw + 12 + hl + 4;
    size_t hlen = hl, plen = pl;
    if ((flags & 1u) != 0) {
        uint32_t plain;
        if (hl < 5) FAIL_E0804("Header section is truncated");
        plain = rd32(hsrc);
        if (plain > BC_MAX_HEADER) FAIL_E0804("Header too large");
        hdec = unpack_section(hsrc, hl, plain);
        if (!hdec) FAIL_E0804("Header section cannot be unpacked");
        hsrc = hdec;
        hlen = plain;
    }
    if ((flags & 2u) != 0) {
        uint32_t plain;
        if (pl < 5) FAIL_E0804("Payload section is truncated");
        plain = rd32(psrc);
        if (plain > BC_MAX_PAYLOAD) FAIL_E0804("Payload too large");
        pdec = unpack_section(psrc, pl, plain);
        if (!pdec) FAIL_E0804("Payload section cannot be unpacked");
        psrc = pdec;
        plen = plain;
    }

    char jerr[128];
    int el = 0, ec = 0;
    h = json_internal_parse((const char *)hsrc, hlen, 64,
                            jerr, sizeof jerr, &el, &ec);
    if (!h) FAIL_E0804("Header is not valid JSON");
    payload = json_internal_parse((const char *)psrc, plen, 200,
                                  jerr, sizeof jerr, &el, &ec);
    if (!payload) FAIL_E0804("Payload is not valid JSON");

    siu_free(hdec);
    siu_free(pdec);
    hdec = NULL;
    pdec = NULL;

    const JVal *jspans = jfield(payload, "spans");
    const JVal *jprotos = jfield(payload, "protos");
    const JVal *jmods = jfield(payload, "modules");
    if (!jspans || jspans->kind != J_ARR) FAIL_E0804("Missing array field spans");
    if (!jprotos || jprotos->kind != J_ARR) FAIL_E0804("Missing array field protos");
    if (!jmods || jmods->kind != J_ARR) FAIL_E0804("Missing array field modules");

    prog = program_new(sp_new());
    if (!prog) FAIL_E0804("Out of memory");

    prog->spans = siu_calloc((size_t)(jspans->nitems > 0 ? jspans->nitems : 1), sizeof(Span));
    for (int i = 0; i < jspans->nitems; i++) {
        const JVal *so = jspans->items[i];
        const char *f = NULL; long long l, c, el2, ec2;
        if (jstr(so, "f", &f) != 0 || jint(so, "l", &l) != 0 || jint(so, "c", &c) != 0 ||
            jint(so, "el", &el2) != 0 || jint(so, "ec", &ec2) != 0) {
            snprintf(err, sizeof err, "spans: missing field in item %d", i);
            FAIL_E0804(err);
        }
        prog->spans[i] = span_make(sp_intern(prog->pool, f),
                                   (int)l, (int)c, (int)el2, (int)ec2);
        prog->nspans++;
    }

    prog->protos = siu_calloc((size_t)(jprotos->nitems > 0 ? jprotos->nitems : 1), sizeof(Proto));
    for (int i = 0; i < jprotos->nitems; i++) {
        const JVal *po = jprotos->items[i];
        Proto *pr = &prog->protos[i];
        const char *nm = NULL;
        long long ar = 0, nl = 0, ms = 0;
        if (jstr(po, "name", &nm) != 0) { snprintf(err, sizeof err, "protos: missing name in item %d", i); FAIL_E0804(err); }
        if (jint(po, "arity", &ar) != 0) { snprintf(err, sizeof err, "protos: missing arity in item %d", i); FAIL_E0804(err); }
        if (jint(po, "nlocals", &nl) != 0) { snprintf(err, sizeof err, "protos: missing nlocals in item %d", i); FAIL_E0804(err); }
        if (jint(po, "max_stack", &ms) != 0) { snprintf(err, sizeof err, "protos: missing max_stack in item %d", i); FAIL_E0804(err); }
        pr->name = siu_strdup(nm);
        pr->arity = pr->nparams = (int)ar;
        pr->nlocals = (int)nl;
        pr->max_stack = (int)ms;

        const JVal *jb = jfield(po, "boxed");
        if (jb && jb->kind == J_ARR && pr->nlocals > 0) {
            pr->boxed = siu_calloc(1, (size_t)pr->nlocals);
            for (int k = 0; k < pr->nlocals && k < jb->nitems; k++)
                pr->boxed[k] = jb->items[k]->kind == J_INT && jb->items[k]->i != 0;
        }
        const JVal *ju = jfield(po, "upvals");
        if (ju && ju->kind == J_ARR && ju->nitems > 0) {
            pr->upvals = siu_calloc((size_t)ju->nitems, sizeof(UpvalDesc));
            for (int k = 0; k < ju->nitems; k++) {
                bool fl = false; long long ix = 0;
                jbool(ju->items[k], "from_local", &fl);
                jint(ju->items[k], "index", &ix);
                pr->upvals[k].from_local = fl;
                pr->upvals[k].index = (int)ix;
            }
            pr->nupvals = ju->nitems;
        }
        const JVal *je = jfield(po, "exports");
        if (je && je->kind == J_ARR && je->nitems > 0) {
            pr->exports = siu_calloc((size_t)je->nitems, sizeof(ExportDesc));
            for (int k = 0; k < je->nitems; k++) {
                const char *en = NULL; long long sl = 0;
                jstr(je->items[k], "name", &en);
                jint(je->items[k], "slot", &sl);
                pr->exports[k].name = siu_strdup(en ? en : "");
                pr->exports[k].slot = (int)sl;
            }
            pr->nexports = je->nitems;
        }
        const JVal *jc = jfield(po, "consts");
        if (jc && jc->kind == J_ARR && jc->nitems > 0) {
            pr->consts = siu_calloc((size_t)jc->nitems, sizeof(Value));
            for (int k = 0; k < jc->nitems; k++)
                pr->consts[k] = const_from_jval(jc->items[k]);
            pr->nconsts = jc->nitems;
        }
        const JVal *jcode = jfield(po, "code");
        if (!jcode || jcode->kind != J_ARR) {
            snprintf(err, sizeof err, "protos: missing code in item %d", i);
            FAIL_E0804(err);
        }
        pr->code = siu_calloc((size_t)(jcode->nitems > 0 ? jcode->nitems : 1), sizeof(Insn));
        for (int k = 0; k < jcode->nitems; k++) {
            const JVal *io = jcode->items[k];
            long long op = 0, arg = -1, sp = 0;
            if (jint(io, "op", &op) != 0) { snprintf(err, sizeof err, "code: missing op in item %d", k); FAIL_E0804(err); }
            jint(io, "arg", &arg);
            jint(io, "span", &sp);
            pr->code[k].op = (int)op;
            pr->code[k].operand = (int)arg;
            pr->code[k].span = (int)sp;
        }
        pr->ncode = jcode->nitems;
        prog->nprotos++;
    }

    prog->modules = siu_calloc((size_t)(jmods->nitems > 0 ? jmods->nitems : 1), sizeof(ModuleDesc));
    for (int i = 0; i < jmods->nitems; i++) {
        const JVal *mo = jmods->items[i];
        const char *mp = NULL, *mn = NULL; long long pi = 0; bool ie = false;
        if (jstr(mo, "path", &mp) != 0) { snprintf(err, sizeof err, "modules: missing path in item %d", i); FAIL_E0804(err); }
        if (jstr(mo, "name", &mn) != 0) { snprintf(err, sizeof err, "modules: missing name in item %d", i); FAIL_E0804(err); }
        if (jint(mo, "proto", &pi) != 0) { snprintf(err, sizeof err, "modules: missing proto in item %d", i); FAIL_E0804(err); }
        jbool(mo, "is_entry", &ie);
        prog->modules[i].path = siu_strdup(mp);
        prog->modules[i].name = siu_strdup(mn);
        prog->modules[i].proto = (int)pi;
        prog->modules[i].is_entry = ie;
        prog->nmodules++;
    }

    {
        const char *en = NULL, *sr = NULL;
        if (jstr(h, "entry", &en) == 0) prog->entry = siu_strdup(en);
        if (jstr(h, "source_root", &sr) == 0) prog->source_root = siu_strdup(sr);
    }
    if (!prog->entry) prog->entry = siu_strdup("main");
    jv_free(h);
    jv_free(payload);

    {
        const char *v = program_validate(prog);
        if (v) {
            dl_add(diags, SEV_ERROR, PH_BYTECODE, SIU_E0804, "Bytecode structure corrupt: %s", v);
            program_free(prog);
            return NULL;
        }
    }
    return prog;

fail:
    siu_free(hdec);
    siu_free(pdec);
    if (h) jv_free(h);
    if (payload) jv_free(payload);
    if (prog) program_free(prog);
    return NULL;

#undef FAIL_E0801
#undef FAIL_E0802
#undef FAIL_E0803
#undef FAIL_E0804
}

Program *program_read_siuc(const char *path, DiagList *diags, SourceSet *sources)
{
    Program *prog;
#ifdef _WIN32
    wchar_t *wp = to_wide(path);
    FILE *f = wp ? _wfopen(wp, L"rb") : NULL;
    siu_free(wp);
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) {
        dl_add(diags, SEV_ERROR, PH_IO, SIU_E0601, "Cannot read file \"%s\"", path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    if (sz < 0) { fclose(f); dl_add(diags, SEV_ERROR, PH_IO, SIU_E0602, "Read failed"); return NULL; }
    unsigned char *raw = siu_malloc((size_t)sz + 1);
    if (!raw) { fclose(f); dl_add(diags, SEV_ERROR, PH_INTERNAL, SIU_E9000, "Out of memory"); return NULL; }
    if (fread(raw, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); siu_free(raw);
        dl_add(diags, SEV_ERROR, PH_IO, SIU_E0602, "Read failed");
        return NULL;
    }
    fclose(f);

    prog = program_read_siuc_mem(raw, (size_t)sz, path, diags, sources);
    siu_free(raw);
    return prog;
}

/* ---------------- instruction legality validation ---------------- */

const char *program_validate(Program *p)
{
    static char msg[160];
    for (int i = 0; i < p->nprotos; i++) {
        Proto *pr = &p->protos[i];
        for (int k = 0; k < pr->ncode; k++) {
            Insn *in = &pr->code[k];
            if (in->op < 0 || in->op >= OP__COUNT) {
                snprintf(msg, sizeof msg, "Prototype \"%s\": opcode out of range in instruction %d",
                         pr->name, k + 1);
                return msg;
            }
            if (in->span < 0 || in->span >= p->nspans) {
                snprintf(msg, sizeof msg, "Prototype \"%s\": span out of range in instruction %d",
                         pr->name, k + 1);
                return msg;
            }
            switch (in->op) {
            case OP_CONST: case OP_GET_FIELD: case OP_SET_FIELD: case OP_IMPORT:
                if (in->operand < 0 || in->operand >= pr->nconsts) {
                    snprintf(msg, sizeof msg, "Prototype \"%s\": constant index out of range in instruction %d",
                             pr->name, k + 1);
                    return msg;
                }
                break;
            case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_NEWCELL:
                if (in->operand < 0 || in->operand >= pr->nlocals) {
                    snprintf(msg, sizeof msg, "Prototype \"%s\": local slot out of range in instruction %d",
                             pr->name, k + 1);
                    return msg;
                }
                break;
            case OP_LOAD_UPVAL: case OP_STORE_UPVAL:
                if (in->operand < 0 || in->operand >= pr->nupvals) {
                    snprintf(msg, sizeof msg, "Prototype \"%s\": upvalue index out of range in instruction %d",
                             pr->name, k + 1);
                    return msg;
                }
                break;
            case OP_LOAD_BUILTIN:
                if (in->operand < 0 || in->operand >= 12) {
                    snprintf(msg, sizeof msg, "Prototype \"%s\": built-in index out of range in instruction %d",
                             pr->name, k + 1);
                    return msg;
                }
                break;
            case OP_MAKE_CLOSURE:
                if (in->operand < 0 || in->operand >= p->nprotos) {
                    snprintf(msg, sizeof msg, "Prototype \"%s\": prototype index out of range in instruction %d",
                             pr->name, k + 1);
                    return msg;
                }
                break;
            case OP_JUMP: case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE: case OP_ITER_NEXT: {
                int target = k + 1 + in->operand;
                if (target < 0 || target > pr->ncode) {
                    snprintf(msg, sizeof msg, "Prototype \"%s\": jump target out of range in instruction %d",
                             pr->name, k + 1);
                    return msg;
                }
                break;
            }
            default:
                break;
            }
        }
    }
    return NULL;
}

/* Readable instruction listing on top of the decoded payload JSON. */
static void dump_protos(const JVal *payload, FILE *out) {
    const JVal *protos = jv_obj_get(payload, "protos");
    int i;
    if (!protos || protos->kind != J_ARR) return;
    fprintf(out, "\n--- disassembly (%d prototype(s)) ---\n", protos->nitems);
    for (i = 0; i < protos->nitems; i++) {
        const JVal *p = protos->items[i];
        const JVal *name = jv_obj_get(p, "name");
        const JVal *arity = jv_obj_get(p, "arity");
        const JVal *nlocals = jv_obj_get(p, "nlocals");
        const JVal *consts = jv_obj_get(p, "consts");
        const JVal *code = jv_obj_get(p, "code");
        int k;
        if (!p || p->kind != J_OBJ) continue;
        fprintf(out, "\nproto %s (arity %lld, locals %lld)\n",
                (name && name->kind == J_STR) ? name->s : "?",
                (arity && arity->kind == J_INT) ? (long long)arity->i : 0,
                (nlocals && nlocals->kind == J_INT) ? (long long)nlocals->i : 0);
        if (consts && consts->kind == J_ARR) {
            fprintf(out, "  consts:\n");
            for (k = 0; k < consts->nitems; k++) {
                char *s = json_internal_stringify(consts->items[k], 0);
                fprintf(out, "    [%d] %s\n", k, s ? s : "?");
                siu_free(s);
            }
        }
        if (code && code->kind == J_ARR) {
            fprintf(out, "  code:\n");
            for (k = 0; k < code->nitems; k++) {
                const JVal *in = code->items[k];
                const JVal *op = jv_obj_get(in, "op");
                const JVal *arg = jv_obj_get(in, "arg");
                long long opv = (op && op->kind == J_INT) ? (long long)op->i : -1;
                long long argv = (arg && arg->kind == J_INT) ? (long long)arg->i : 0;
                fprintf(out, "    %04d  %-14s %lld\n", k,
                        opcode_name((int)opv), argv);
            }
        }
    }
}

/* Dump the container as readable JSON. This is a decoder, not a decompiler:
 * it restores what program_write_siuc put in (header + payload), with the same
 * validation order as the VM reader, and prints both sections indented. */

bool siu_bc_dump(const char *path, FILE *out, char *errbuf, size_t errcap) {
    FILE *f;
    unsigned char *raw = NULL;
    unsigned char *hdec = NULL;
    unsigned char *pdec = NULL;
    char *htext = NULL;
    char *ptext = NULL;
    JVal *hj = NULL;
    JVal *pj = NULL;
    char *hpretty = NULL;
    char *ppretty = NULL;
    long sz;
    uint16_t version, flags;
    uint32_t hl, pl;
    size_t hlen, plen;
    const unsigned char *hsrc;
    const unsigned char *psrc;
    bool ok = false;

#ifdef _WIN32
    wchar_t *wp = to_wide(path);
    f = wp ? _wfopen(wp, L"rb") : NULL;
    siu_free(wp);
#else
    f = fopen(path, "rb");
#endif
    if (!f) {
        snprintf(errbuf, errcap, "cannot open \"%s\"", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    rewind(f);
    if (sz < 0) {
        fclose(f);
        snprintf(errbuf, errcap, "cannot read \"%s\"", path);
        return false;
    }
    raw = siu_malloc((size_t)sz + 1);
    if (!raw) {
        fclose(f);
        snprintf(errbuf, errcap, "out of memory");
        return false;
    }
    if (fread(raw, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        siu_free(raw);
        snprintf(errbuf, errcap, "cannot read \"%s\"", path);
        return false;
    }
    fclose(f);

#define DUMP_FAIL(msg) do { snprintf(errbuf, errcap, "%s", msg); goto done; } while (0)

    if (sz < 20) { DUMP_FAIL("file too short to be a Siu bytecode image"); }
    if (memcmp(raw, "SIUC", 4) != 0) { DUMP_FAIL("magic number mismatch (not a Siu bytecode image)"); }
    version = rd16(raw + 4);
    if (version != BC_VERSION) { DUMP_FAIL("unsupported bytecode version"); }
    flags = rd16(raw + 6);
    if ((flags & 0xFFFCu) != 0) { DUMP_FAIL("unknown container flags"); }
    if (rd32(raw + (size_t)sz - 4) != siu_crc32(raw, (size_t)sz - 4)) {
        DUMP_FAIL("CRC32 mismatch (the file is corrupt)");
    }
    hl = rd32(raw + 8);
    pl = rd32(raw + 12 + hl);
    if (12u + hl + 4u + pl + 4u != (uint32_t)sz) {
        DUMP_FAIL("length fields do not match the file size");
    }
    if (hl > BC_MAX_HEADER || pl > BC_MAX_PAYLOAD) { DUMP_FAIL("section too large"); }

    hsrc = raw + 12;
    psrc = raw + 12 + hl + 4;
    hlen = hl;
    plen = pl;
    if ((flags & 1u) != 0) {
        uint32_t plain;
        if (hl < 5) { DUMP_FAIL("header section is truncated"); }
        plain = rd32(hsrc);
        if (plain > BC_MAX_HEADER) { DUMP_FAIL("header section is too large"); }
        hdec = unpack_section(hsrc, hl, plain);
        if (!hdec) { DUMP_FAIL("header section cannot be unpacked"); }
        hsrc = hdec;
        hlen = plain;
    }
    if ((flags & 2u) != 0) {
        uint32_t plain;
        if (pl < 5) { DUMP_FAIL("payload section is truncated"); }
        plain = rd32(psrc);
        if (plain > BC_MAX_PAYLOAD) { DUMP_FAIL("payload section is too large"); }
        pdec = unpack_section(psrc, pl, plain);
        if (!pdec) { DUMP_FAIL("payload section cannot be unpacked"); }
        psrc = pdec;
        plen = plain;
    }

    htext = siu_malloc(hlen + 1);
    ptext = siu_malloc(plen + 1);
    if (!htext || !ptext) { DUMP_FAIL("out of memory"); }
    memcpy(htext, hsrc, hlen);
    htext[hlen] = '\0';
    memcpy(ptext, psrc, plen);
    ptext[plen] = '\0';

    {
        char jerr[128];
        int jline = 0, jcol = 0;
        hj = json_internal_parse(htext, hlen, 200, jerr, sizeof jerr, &jline, &jcol);
        pj = json_internal_parse(ptext, plen, 200, jerr, sizeof jerr, &jline, &jcol);
    }
    if (!hj || !pj) { DUMP_FAIL("section is not valid JSON"); }
    hpretty = json_internal_stringify(hj, 2);
    ppretty = json_internal_stringify(pj, 2);
    if (!hpretty || !ppretty) { DUMP_FAIL("out of memory while formatting JSON"); }

    fprintf(out, "SIUC version %u, flags 0x%04x (header:%s payload:%s), %ld B\n",
            (unsigned)version, (unsigned)flags,
            (flags & 1u) ? "packed" : "plain",
            (flags & 2u) ? "packed" : "plain",
            sz);
    fprintf(out, "\n--- header (%zu B on disk, %zu B decoded) ---\n%s\n", (size_t)hl, hlen, hpretty);
    dump_protos(pj, out);
    fprintf(out, "\n--- payload (%zu B on disk, %zu B decoded) ---\n%s\n", (size_t)pl, plen, ppretty);
    ok = true;

done:
    jv_free(hj);
    jv_free(pj);
    siu_free(hpretty);
    siu_free(ppretty);
    siu_free(htext);
    siu_free(ptext);
    siu_free(hdec);
    siu_free(pdec);
    siu_free(raw);
    return ok;
#undef DUMP_FAIL
}
