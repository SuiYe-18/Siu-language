/* Siu io module (docs/04 §7, doc_row 81..84)
 *   81 io.write(...values) -> nil     same as global print: space-separated, strings unquoted, writes to stdout
 *   82 io.writeln(...values) -> nil   same as global println: same as above plus a newline
 *   83 io.read_line() -> str|nil      read one line from stdin (strip newline); EOF returns nil (contract sentinel, not a failure)
 *   84 io.read_all() -> str           read all of stdin; does not return an empty string on read failure
 * Failure codes: E0602 (stdin read failed, message includes the raw system error).
 */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

/* Same as do_print in stdlib.c: value_to_str handles str() rules (strings unquoted) */
static Status io_write_values(NativeCall *c, bool newline) {
    for (int i = 0; i < c->argc; i++) {
        char *s = value_to_str(&c->argv[i]);
        if (i > 0) fputc(' ', stdout);
        fputs(s ? s : "", stdout);
        free(s);
    }
    if (newline) fputc('\n', stdout);
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_io_write(NativeCall *c) {
    if (nat_check_arity(c, 0, -1) != SIU_OK) return SIU_ERR;
    return io_write_values(c, false);
}

static Status fn_io_writeln(NativeCall *c) {
    if (nat_check_arity(c, 0, -1) != SIU_OK) return SIU_ERR;
    return io_write_values(c, true);
}

static Status fn_io_read_line(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;

    StrBuf sb;
    sb_init(&sb);
    int ch = EOF;
    for (;;) {
        ch = fgetc(stdin);
        if (ch == EOF || ch == '\n') break;
        if (!sb_appendc(&sb, (char)(unsigned char)ch)) {
            sb_free(&sb);
            return nat_raise(c, SIU_E9000, "out of memory");
        }
    }

    if (ch == EOF && ferror(stdin)) {
        sb_free(&sb);
        return nat_raise(c, SIU_E0602, "failed to read stdin: %s", strerror(errno));
    }

    /* Strip a trailing '\r' left from a Windows-style line ending */
    if (sb.len > 0 && sb.data && sb.data[sb.len - 1] == '\r') {
        sb.len--;
        sb.data[sb.len] = '\0';
    }

    /* EOF and not a single byte read -> contract sentinel nil (not a failure) */
    if (ch == EOF && sb.len == 0) {
        sb_free(&sb);
        nat_return_nil(c);
        return SIU_OK;
    }

    Value r = v_str(sb_cstr(&sb));
    sb_free(&sb);
    if (r.type == V_NIL) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, r);
    return SIU_OK;
}

static Status fn_io_read_all(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;

    StrBuf sb;
    sb_init(&sb);
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, stdin)) > 0) {
        if (!sb_append_len(&sb, buf, n)) {
            sb_free(&sb);
            return nat_raise(c, SIU_E9000, "out of memory");
        }
    }
    if (ferror(stdin)) {
        sb_free(&sb);
        return nat_raise(c, SIU_E0602, "failed to read stdin: %s", strerror(errno));
    }

    Value r = v_str(sb_cstr(&sb));
    sb_free(&sb);
    if (r.type == V_NIL) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, r);
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "io", "write",     fn_io_write,     0, -1, true,  "write(...values) -> nil",    "nil",     "none",            false, 81 },
    { "io", "writeln",   fn_io_writeln,   0, -1, true,  "writeln(...values) -> nil",  "nil",     "none",            false, 82 },
    { "io", "read_line", fn_io_read_line, 0,  0, false, "read_line() -> str|nil",     "str|nil", "raise:SIU-E0602", false, 83 },
    { "io", "read_all",  fn_io_read_all,  0,  0, false, "read_all() -> str",          "str",     "raise:SIU-E0602", false, 84 },
};

size_t mod_io_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof entries / sizeof entries[0];
}
