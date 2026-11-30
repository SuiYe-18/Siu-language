/* Siu 原生产物内嵌运行时入口（docs/09 §4）。
 *
 * 这是 app.exe 的 main：不含编译期组件（lexer/parser/resolver/compiler）。
 * 启动后从自身镜像的 .siud 节取出 .siuc 载荷与源码包，校验 E0801..E0804，
 * 构造 Program 并走与 `siu run --bc` 完全相同的 VM/诊断路径。
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <io.h>
#include <fcntl.h>

#include <windows.h>

#include "siu/version.h"
#include "common.h"
#include "status.h"
#include "value.h"
#include "diag.h"
#include "errors.h"
#include "bytecode.h"
#include "vm.h"
#include "pe.h"

#define RT_EXIT_OK      0
#define RT_EXIT_RUNTIME 70

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void setup_console(void)
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    /* 与 CLI main.c 一致：stdio 二进制，不做 CRLF<->LF 翻译。 */
    _setmode(_fileno(stdin),  _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0;
    if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
        SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
        SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
}

/* 在自身镜像中找 .siud 节。返回数据指针，*out_size 写 VirtualSize；找不到返回 NULL。 */
static const unsigned char *find_siud(size_t *out_size)
{
    unsigned char *base = (unsigned char *)GetModuleHandleW(NULL);
    if (!base) return NULL;
    if (base[0] != 'M' || base[1] != 'Z') return NULL;
    uint32_t e_lfanew = rd32(base + 0x3C);
    unsigned char *nt = base + e_lfanew;
    if (memcmp(nt, "PE\0\0", 4) != 0) return NULL;
    unsigned char *fh = nt + 4;
    uint16_t num_sec = rd16(fh + 2);
    uint16_t opt_size = rd16(fh + 16);   /* SizeOfOptionalHeader */
    unsigned char *sect = nt + 24 + opt_size;
    for (uint16_t i = 0; i < num_sec; i++) {
        unsigned char *s = sect + (size_t)i * 40;
        if (memcmp(s, ".siud", 5) == 0) {
            uint32_t vsize = rd32(s + 0x08);
            uint32_t rva = rd32(s + 0x0C);
            *out_size = vsize;
            return base + rva;
        }
    }
    return NULL;
}

/* 容器错误无源码 span，与 siu run --bc 一致渲染为单行，退出 70。 */
static int container_error(const char *code, const char *fmt, ...)
{
    va_list ap;
    char msg[512];
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "error[%s]: %s\n", code, msg);
    return RT_EXIT_RUNTIME;
}

int main(int argc, char **argv)
{
    setup_console();

    size_t siud_size = 0;
    const unsigned char *siud = find_siud(&siud_size);
    if (!siud)
        return container_error(SIU_E9000, "镜像缺 .siud 节（非法产物）");

    /* ---- 校验 .siud 容器：长度<20→E0804、魔数→E0801、版本→E0802、CRC→E0803 ---- */
    if (siud_size < 20)
        return container_error(SIU_E0804, "载荷过短（镜像可能被截断）");
    if (memcmp(siud, "SIUD", 4) != 0)
        return container_error(SIU_E0801, "镜像载荷魔数不符（镜像可能被篡改）");
    uint32_t version = rd32(siud + 4);
    if (version != 1u)
        return container_error(SIU_E0802, "载荷版本 %u 不受支持（本程序支持 1）",
                               (unsigned)version);
    uint32_t siuc_len = rd32(siud + 8);
    uint32_t stored_crc = rd32(siud + 12);
    uint32_t src_len = rd32(siud + 16);
    if ((uint64_t)20u + siuc_len + src_len > siud_size)
        return container_error(SIU_E0804, "载荷长度字段与节大小不一致");
    const unsigned char *siuc = siud + 20;
    const unsigned char *srcpkg = siuc + siuc_len;
    uint32_t calc_crc = siu_crc32(siuc, siuc_len);
    if (calc_crc != stored_crc)
        return container_error(SIU_E0803, "字节码校验失败（CRC32 不符，文件可能损坏）");

    /* ---- 解析内嵌 .siuc ---- */
    DiagList diags;
    SourceSet *sources = ss_new();
    if (!sources)
        return container_error(SIU_E9000, "内存不足");
    dl_init(&diags);
    Program *prog = program_read_siuc_mem(siuc, siuc_len, "<embedded>", &diags, sources);
    if (!prog) {
        RenderOpts ro;
        ro.color = false; ro.json = false; ro.no_warn = false; ro.trace = false;
        ro.max_errors = 20; ro.source_root = NULL; ro.sources = sources;
        (void)diag_render_all(&diags, &ro, stderr);
        dl_free(&diags);
        ss_free(sources);
        return RT_EXIT_RUNTIME;
    }
    /* 注册内嵌源码包，供诊断渲染 file:line:col 与插入符 */
    if (src_len > 0 && pe_unpack_sources(srcpkg, src_len, sources) != 0) {
        program_free(prog);
        dl_free(&diags);
        ss_free(sources);
        return container_error(SIU_E0804, "源码包损坏");
    }

    /* ---- 跑 VM（与 siu run --bc 同路径） ---- */
    int code = RT_EXIT_OK;
    VM *vm = vm_new(prog, 0, false);
    if (!vm) {
        program_free(prog);
        dl_free(&diags);
        ss_free(sources);
        return container_error(SIU_E9000, "内存不足，无法创建虚拟机");
    }
    vm_set_sources(vm, sources);
    if (argc > 1) vm_set_argv(vm, argc - 1, argv + 1);

    Value result = v_nil();
    Status st = vm_run(vm, &result);
    value_release(result);
    if (vm_exited(vm)) {
        code = vm_exit_code(vm);
    } else if (st != SIU_OK) {
        RenderOpts ro;
        ro.color = false; ro.json = false; ro.no_warn = false; ro.trace = false;
        ro.max_errors = 20; ro.source_root = NULL; ro.sources = sources;
        diag_render_one(vm_error(vm), &ro, stderr);
        code = RT_EXIT_RUNTIME;
    }
    vm_free(vm);
    program_free(prog);
    dl_free(&diags);
    ss_free(sources);
    return code;
}
