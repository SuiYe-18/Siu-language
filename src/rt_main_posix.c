/* POSIX embedded runtime for --pc=elf.
 *
 * The artifact is the normal siu-rt ELF with a SIUD payload appended. This
 * program reads its own image via /proc/self/exe, validates the footer and
 * payload, then runs the same VM path as `siu run --bc`.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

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
#define FOOTER_SIZE     20

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int container_error(const char *code, const char *fmt, ...) {
    va_list ap;
    char msg[512];
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "error[%s]: %s\n", code, msg);
    return RT_EXIT_RUNTIME;
}

/* Returns heap payload, or NULL with *why set. */
static unsigned char *read_payload(size_t *out_len, const char **why) {
    char path[4096];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n <= 0) { *why = "cannot resolve /proc/self/exe"; return NULL; }
    path[n] = '\0';

    int fd = open(path, O_RDONLY);
    if (fd < 0) { *why = "cannot open own executable"; return NULL; }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)FOOTER_SIZE) {
        close(fd);
        *why = "artifact is too short";
        return NULL;
    }
    unsigned char footer[FOOTER_SIZE];
    if (pread(fd, footer, sizeof footer, st.st_size - (off_t)FOOTER_SIZE) != (ssize_t)sizeof footer) {
        close(fd);
        *why = "cannot read artifact footer";
        return NULL;
    }
    if (memcmp(footer, "SIUE", 4) != 0 || rd32(footer + 4) != 1) {
        close(fd);
        *why = "artifact footer is missing or invalid";
        return NULL;
    }
    uint32_t payload_len = rd32(footer + 8);
    if ((uint64_t)payload_len + FOOTER_SIZE > (uint64_t)st.st_size) {
        close(fd);
        *why = "artifact payload length is invalid";
        return NULL;
    }
    off_t off = st.st_size - (off_t)FOOTER_SIZE - (off_t)payload_len;
    unsigned char *payload = (unsigned char *)malloc(payload_len ? payload_len : 1);
    if (!payload) {
        close(fd);
        *why = "out of memory";
        return NULL;
    }
    if (payload_len && pread(fd, payload, payload_len, off) != (ssize_t)payload_len) {
        free(payload);
        close(fd);
        *why = "cannot read artifact payload";
        return NULL;
    }
    close(fd);
    *out_len = payload_len;
    return payload;
}

static int run_embedded(int argc, char **argv) {
    size_t payload_len = 0;
    const char *why = NULL;
    unsigned char *payload = read_payload(&payload_len, &why);
    if (!payload) return container_error(SIU_E9000, "%s", why);

    if (payload_len < 20) {
        free(payload);
        return container_error(SIU_E0804, "payload too short (artifact may be truncated)");
    }
    if (memcmp(payload, "SIUD", 4) != 0) {
        free(payload);
        return container_error(SIU_E0801, "payload magic mismatch (artifact may be tampered with)");
    }
    uint32_t version = rd32(payload + 4);
    uint32_t siuc_len = rd32(payload + 8);
    uint32_t stored_crc = rd32(payload + 12);
    uint32_t src_len = rd32(payload + 16);
    if (version != 1u) {
        free(payload);
        return container_error(SIU_E0802, "payload version %u is unsupported (this program supports 1)",
                              (unsigned)version);
    }
    if ((uint64_t)20u + siuc_len + src_len > payload_len) {
        free(payload);
        return container_error(SIU_E0804, "payload length fields do not match the artifact");
    }
    const unsigned char *siuc = payload + 20;
    const unsigned char *srcpkg = siuc + siuc_len;
    if (siu_crc32(siuc, siuc_len) != stored_crc) {
        free(payload);
        return container_error(SIU_E0803, "bytecode checksum failed (CRC32 mismatch; file may be corrupt)");
    }

    DiagList diags;
    SourceSet *sources = ss_new();
    if (!sources) {
        free(payload);
        return container_error(SIU_E9000, "out of memory");
    }
    dl_init(&diags);
    Program *prog = program_read_siuc_mem(siuc, siuc_len, "<embedded>", &diags, sources);
    if (!prog) {
        RenderOpts ro;
        ro.color = false; ro.json = false; ro.no_warn = false; ro.trace = false;
        ro.max_errors = 20; ro.source_root = NULL; ro.sources = sources;
        (void)diag_render_all(&diags, &ro, stderr);
        dl_free(&diags);
        ss_free(sources);
        free(payload);
        return RT_EXIT_RUNTIME;
    }
    if (src_len > 0 && pe_unpack_sources(srcpkg, src_len, sources) != 0) {
        program_free(prog);
        dl_free(&diags);
        ss_free(sources);
        free(payload);
        return container_error(SIU_E0804, "source package corrupt");
    }

    int code = RT_EXIT_OK;
    VM *vm = vm_new(prog, 0, false);
    if (!vm) {
        program_free(prog);
        dl_free(&diags);
        ss_free(sources);
        free(payload);
        return container_error(SIU_E9000, "out of memory: cannot create the virtual machine");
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
    free(payload);
    return code;
}

int main(int argc, char **argv) {
    return run_embedded(argc, argv);
}
