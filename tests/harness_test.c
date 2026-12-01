/* harness 包真测试：与真实 .c 同链，不再自带任何 common/diag/value/... 桩。
 *
 * 链接方式：由 tools/th_smoke.ps1 把本文件与 build/v_th/ 下除 main.o 外的
 * 全部真实对象一起链接成 build/harness/harness_test.exe。本文件只提供 main()。
 *
 * 退出码：全部 PASS 返回 0；任一 FAIL 返回 1。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "common.h"
#include "diag.h"
#include "errors.h"
#include "bytecode.h"
#include "value.h"

static int failures = 0;
static int passed   = 0;

static void check_impl(const char *name, bool cond, const char *detail)
{
    if (cond) {
        passed++;
        printf("  [PASS] %s%s%s\n", name, detail ? "  -- " : "", detail ? detail : "");
    } else {
        failures++;
        printf("  [FAIL] %s%s%s\n", name, detail ? "  -- " : "", detail ? detail : "");
    }
}
#define CHECK(name, cond) check_impl((name), (cond), NULL)
#define CHECK_D(name, cond, detail) check_impl((name), (cond), (detail))

static int count_with_code(DiagList *dl, const char *code)
{
    int n = 0;
    for (int i = 0; i < dl->len; i++)
        if (dl->items[i].code && strcmp(dl->items[i].code, code) == 0) n++;
    return n;
}

static void dump_diags(DiagList *dl)
{
    for (int i = 0; i < dl->len; i++)
        printf("      diag[%d] %s: %s\n", i,
               dl->items[i].code ? dl->items[i].code : "(null)",
               dl->items[i].message ? dl->items[i].message : "");
}

/* 用真实 siu_* 分配器手工搭一个最小 Program。
 * 所有字段都由 program_free 用 siu_free 释放，所以这里必须用 siu_* 申请。 */
static Program *build_sample_program(void)
{
    Program *p = program_new(sp_new());
    if (!p) return NULL;

    p->nspans = 2;
    p->spans = siu_calloc(2, sizeof(Span));
    p->spans[0] = span_make("main.siu", 1, 1, 1, 5);
    p->spans[1] = span_make("main.siu", 2, 3, 2, 7);

    p->nprotos = 1;
    p->protos = siu_calloc(1, sizeof(Proto));
    Proto *pr = &p->protos[0];
    pr->name = siu_strdup("main");
    pr->arity = 0;
    pr->nparams = 0;
    pr->nlocals = 2;
    pr->boxed = siu_calloc(1, 2);
    pr->boxed[0] = 1;
    pr->nexports = 1;
    pr->exports = siu_calloc(1, sizeof(ExportDesc));
    pr->exports[0].name = siu_strdup("x");
    pr->exports[0].slot = 0;
    pr->max_stack = 8;

    pr->nconsts = 5;
    pr->consts = siu_calloc(5, sizeof(Value));
    pr->consts[0] = v_nil();
    pr->consts[1] = v_bool(true);
    pr->consts[2] = v_int(42);
    pr->consts[3] = v_float(1.5);
    pr->consts[4] = v_str("hi");

    pr->ncode = 6;
    pr->code = siu_calloc(6, sizeof(Insn));
    pr->code[0] = (Insn){ OP_CONST,        4, 0 };
    pr->code[1] = (Insn){ OP_LOAD_BUILTIN, 1, 0 };
    pr->code[2] = (Insn){ OP_CALL,         1, 0 };
    pr->code[3] = (Insn){ OP_LOAD_LOCAL,   0, 0 };
    pr->code[4] = (Insn){ OP_RETURN,      -1, 0 };
    pr->code[5] = (Insn){ OP_HALT,        -1, 0 };

    p->nmodules = 1;
    p->modules = siu_calloc(1, sizeof(ModuleDesc));
    p->modules[0].path = siu_strdup("main.siu");
    p->modules[0].name = siu_strdup("main");
    p->modules[0].proto = 0;
    p->modules[0].is_entry = true;

    return p;
}

int main(void)
{
    /* 输出目录 build/harness/ 由 th_smoke.ps1 提前创建。 */

    printf("== T1: CRC32 标准校验值（\"123456789\" 应为 0xCBF43926） ==\n");
    {
        uint32_t c = siu_crc32((const unsigned char *)"123456789", 9);
        char buf[64];
        snprintf(buf, sizeof buf, "actual=0x%08X expected=0xCBF43926", (unsigned)c);
        CHECK_D("crc32(\"123456789\")==0xCBF43926", c == 0xCBF43926u, buf);
        uint32_t z = siu_crc32((const unsigned char *)"", 0);
        snprintf(buf, sizeof buf, "crc32(\"\")=0x%08X expected=0x00000000", (unsigned)z);
        CHECK_D("crc32(\"\")==0", z == 0u, buf);
    }

    printf("== T2: opcode_name ==\n");
    {
        CHECK("opcode_name(23)==\"EQ\"",     strcmp(opcode_name(23), "EQ") == 0);
        CHECK("opcode_name(40)==\"NOP\"",    strcmp(opcode_name(40), "NOP") == 0);
        CHECK("opcode_name(99)==\"?\"",      strcmp(opcode_name(99), "?") == 0);
        CHECK("opcode_name(-1)==\"?\"",      strcmp(opcode_name(-1), "?") == 0);
    }

    printf("== T3: 写 build/harness/rt.siuc ==\n");
    Program *p = build_sample_program();
    CHECK("build_sample_program", p != NULL);
    {
        WriteInfo wi = { "main.siu", "D:\\Siu" };
        char err[256] = {0};
        bool ok = program_write_siuc(p, "build/harness/rt.siuc", &wi, err, sizeof err);
        char buf[320];
        snprintf(buf, sizeof buf, "write=%d err=%s", (int)ok, err);
        CHECK_D("program_write_siuc rt.siuc", ok, buf);
        FILE *fp = fopen("build/harness/rt.siuc", "rb");
        long fsz = 0;
        if (fp) { fseek(fp, 0, SEEK_END); fsz = ftell(fp); fclose(fp); }
        snprintf(buf, sizeof buf, "file size=%ld bytes", fsz);
        CHECK_D("rt.siuc exists and nonempty", fp != NULL && fsz > 20, buf);
    }
    program_free(p);

    printf("== T4: 读回 rt.siuc 逐字段比对 ==\n");
    {
        DiagList dl; dl_init(&dl);
        Program *q = program_read_siuc("build/harness/rt.siuc", &dl, NULL);
        CHECK_D("read back non-NULL", q != NULL,
                q ? "" : "see diags below");
        if (!q) dump_diags(&dl);
        if (q) {
            CHECK("nspans==2",     q->nspans == 2);
            CHECK("nprotos==1",    q->nprotos == 1);
            CHECK("nmodules==1",   q->nmodules == 1);
            CHECK("entry module 0", program_entry_module(q) == 0);
            CHECK("module[0].is_entry", q->modules[0].is_entry);
            CHECK("span[1].line==2 col==3",
                  q->nspans >= 2 && q->spans[1].line == 2 && q->spans[1].col == 3);
            char buf[128];
            snprintf(buf, sizeof buf, "entry=\"%s\" expected=\"main.siu\"",
                     q->entry ? q->entry : "(null)");
            CHECK_D("header entry==main.siu",
                    q->entry && strcmp(q->entry, "main.siu") == 0, buf);

            Proto *pr = &q->protos[0];
            CHECK("proto ncode==6",    pr->ncode == 6);
            CHECK("proto nlocals==2",  pr->nlocals == 2);
            CHECK("proto max_stack==8",pr->max_stack == 8);
            CHECK("boxed[0]==true",    pr->boxed && pr->boxed[0]);
            CHECK("export x slot0",
                  pr->nexports == 1 && pr->exports[0].name &&
                  strcmp(pr->exports[0].name, "x") == 0 && pr->exports[0].slot == 0);
            CHECK("consts count==5",   pr->nconsts == 5);
            CHECK("const[2] int 42",
                  pr->consts[2].type == V_INT && pr->consts[2].as.i == 42);
            CHECK("const[3] float 1.5",
                  pr->consts[3].type == V_FLOAT && pr->consts[3].as.f == 1.5);
            CHECK("const[4] str hi",
                  pr->consts[4].type == V_STR && pr->consts[4].as.s &&
                  strcmp(pr->consts[4].as.s->data, "hi") == 0);
            CHECK("code[0].op==CONST(1) arg==4",
                  pr->code[0].op == OP_CONST && pr->code[0].operand == 4);
            CHECK("code[4].op==RETURN(34) arg==-1",
                  pr->code[4].op == OP_RETURN && pr->code[4].operand == -1);
            CHECK("code[5].op==HALT(0)", pr->code[5].op == OP_HALT);
            program_free(q);
        }
        dl_free(&dl);
    }

    /* 读 rt.siuc 字节，做篡改变体 */
    unsigned char *blob = NULL;
    long fsz = 0;
    {
        FILE *fp = fopen("build/harness/rt.siuc", "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END); fsz = ftell(fp); rewind(fp);
            blob = (unsigned char *)siu_malloc((size_t)fsz + 1);
            fread(blob, 1, (size_t)fsz, fp);
            fclose(fp);
        }
    }
    CHECK_D("read rt.siuc bytes for tamper variants", blob != NULL && fsz > 20,
            blob ? "" : "cannot read rt.siuc");

    printf("== T5: 篡改 payload 内一字节 → 期望 SIU-E0803 ==\n");
    {
        unsigned char *tmp = (unsigned char *)siu_malloc((size_t)fsz);
        memcpy(tmp, blob, (size_t)fsz);
        size_t pos = (size_t)(fsz / 2);          /* 文件中段，落在 payload */
        tmp[pos] ^= 0xFF;
        FILE *f = fopen("build/harness/rt_bad.siuc", "wb");
        fwrite(tmp, 1, (size_t)fsz, f);
        fclose(f);
        siu_free(tmp);

        DiagList dl; dl_init(&dl);
        Program *r = program_read_siuc("build/harness/rt_bad.siuc", &dl, NULL);
        int n = count_with_code(&dl, SIU_E0803);
        char buf[128];
        snprintf(buf, sizeof buf, "tampered offset=%ld, e0803_count=%d, returned_null=%d",
                 (long)pos, n, (int)(r == NULL));
        CHECK_D("tamper → NULL + E0803", r == NULL && n > 0, buf);
        dump_diags(&dl);
        if (r) program_free(r);
        dl_free(&dl);
    }

    printf("== T6: 坏魔数 → 期望 SIU-E0801 ==\n");
    {
        unsigned char *tmp = (unsigned char *)siu_malloc((size_t)fsz);
        memcpy(tmp, blob, (size_t)fsz);
        tmp[0] = 'X';
        FILE *f = fopen("build/harness/rt_magic.siuc", "wb");
        fwrite(tmp, 1, (size_t)fsz, f);
        fclose(f);
        siu_free(tmp);

        DiagList dl; dl_init(&dl);
        Program *r = program_read_siuc("build/harness/rt_magic.siuc", &dl, NULL);
        int n = count_with_code(&dl, SIU_E0801);
        char buf[128];
        snprintf(buf, sizeof buf, "e0801_count=%d, returned_null=%d", n, (int)(r == NULL));
        CHECK_D("bad magic → NULL + E0801", r == NULL && n > 0, buf);
        if (r) program_free(r);
        dl_free(&dl);
    }

    printf("== T7: 坏版本 → 期望 SIU-E0802 ==\n");
    {
        unsigned char *tmp = (unsigned char *)siu_malloc((size_t)fsz);
        memcpy(tmp, blob, (size_t)fsz);
        tmp[4] = 9;                              /* version u16 LE 低字节 */
        FILE *f = fopen("build/harness/rt_ver.siuc", "wb");
        fwrite(tmp, 1, (size_t)fsz, f);
        fclose(f);
        siu_free(tmp);

        DiagList dl; dl_init(&dl);
        Program *r = program_read_siuc("build/harness/rt_ver.siuc", &dl, NULL);
        int n = count_with_code(&dl, SIU_E0802);
        char buf[128];
        snprintf(buf, sizeof buf, "e0802_count=%d, returned_null=%d", n, (int)(r == NULL));
        CHECK_D("bad version → NULL + E0802", r == NULL && n > 0, buf);
        if (r) program_free(r);
        dl_free(&dl);
    }

    printf("== T8: 截断到 10 字节 → 期望 SIU-E0804 ==\n");
    {
        FILE *f = fopen("build/harness/rt_short.siuc", "wb");
        fwrite(blob, 1, 10, f);
        fclose(f);

        DiagList dl; dl_init(&dl);
        Program *r = program_read_siuc("build/harness/rt_short.siuc", &dl, NULL);
        int n = count_with_code(&dl, SIU_E0804);
        char buf[128];
        snprintf(buf, sizeof buf, "e0804_count=%d, returned_null=%d", n, (int)(r == NULL));
        CHECK_D("truncated → NULL + E0804", r == NULL && n > 0, buf);
        dump_diags(&dl);
        if (r) program_free(r);
        dl_free(&dl);
    }

    printf("== T9: 空程序写→读回 ==\n");
    {
        Program *e = program_new(sp_new());      /* nspans=0,nprotos=0,nmodules=0 */
        WriteInfo wi = { "empty.siu", "D:\\Siu" };
        char err[256] = {0};
        bool wok = program_write_siuc(e, "build/harness/rt_empty.siuc", &wi, err, sizeof err);
        CHECK_D("write empty program", wok, err);
        program_free(e);

        DiagList dl; dl_init(&dl);
        Program *q = program_read_siuc("build/harness/rt_empty.siuc", &dl, NULL);
        CHECK("read empty program non-NULL", q != NULL);
        if (q) {
            CHECK("empty nspans==0",   q->nspans == 0);
            CHECK("empty nprotos==0",  q->nprotos == 0);
            CHECK("empty nmodules==0", q->nmodules == 0);
            program_free(q);
        }
        dl_free(&dl);
    }

    printf("== T10: 不存在的文件 → 期望 SIU-E0601 而非崩溃 ==\n");
    {
        DiagList dl; dl_init(&dl);
        Program *r = program_read_siuc("build/harness/rt_nope.siuc", &dl, NULL);
        int n = count_with_code(&dl, SIU_E0601);
        char buf[128];
        snprintf(buf, sizeof buf, "e0601_count=%d, returned_null=%d", n, (int)(r == NULL));
        CHECK_D("missing file → NULL + E0601", r == NULL && n > 0, buf);
        if (r) program_free(r);
        dl_free(&dl);
    }

    printf("== T11: 全零垃圾 → 期望 SIU-E0801（不静默通过） ==\n");
    {
        FILE *f = fopen("build/harness/rt_garbage.siuc", "wb");
        unsigned char zeros[64] = {0};
        fwrite(zeros, 1, sizeof zeros, f);
        fclose(f);

        DiagList dl; dl_init(&dl);
        Program *r = program_read_siuc("build/harness/rt_garbage.siuc", &dl, NULL);
        int n = count_with_code(&dl, SIU_E0801);
        char buf[128];
        snprintf(buf, sizeof buf, "e0801_count=%d, returned_null=%d", n, (int)(r == NULL));
        CHECK_D("garbage → NULL + E0801", r == NULL && n > 0, buf);
        if (r) program_free(r);
        dl_free(&dl);
    }

    if (blob) siu_free(blob);

    printf("== 结果：passed=%d failed=%d ==\n", passed, failures);
    return failures == 0 ? 0 : 1;
}
