/* nsl.c - native standard-library helpers for the Siu native PE backend
 * (freestanding, no libc).
 *
 * The functions here close the gap between the VM standard library and the
 * hand-written x64 backend: list in-place edits, list copies, and the map
 * accessors the backend never emitted. All memory, value construction and
 * errors go back into the native runtime through the NslApi table, exactly the
 * way runtime/nre/nre.c does it.
 *
 * Value record layout (nativegen's V): [0]=tag [8]=a [16]=b [24]=c
 *   INT tag 0 / BOOL tag 2 / STR tag 3 / LIST tag 4 / MAP tag 5 / NIL tag 7
 *   LIST: a = V** items, b = count, c = capacity
 *   MAP:  a = Ent* entries (Ent = {V* key; V* val}, 16 bytes), b = count, c = capacity
 */
/* Calling convention marker. The blob is copied verbatim into a generated
 * image that calls these helpers with Windows x64 registers (rcx/rdx/r8), so
 * every exported helper and every api-table slot must use that convention even
 * when the blob itself is compiled by a SysV compiler such as Linux gcc. */
#ifdef __linux__
#define NSL_FN __attribute__((ms_abi))
#else
#define NSL_FN
#endif

typedef unsigned long long u64;
typedef long long i64;
typedef unsigned char u8;

typedef struct NslApi NslApi;
struct NslApi {
    void *(* NSL_FN alloc)(u64);
    void *(* NSL_FN realloc)(void *, u64);
    void *(* NSL_FN str_new)(const char *, u64);   /* -> STR V* (tag=3) */
    void *(* NSL_FN list_new)(void);               /* -> LIST V* (tag=4) */
    void  (* NSL_FN list_push)(void *, void *);    /* (list V*, elem V*) */
    void *(* NSL_FN map_new)(void);                /* -> MAP V* (tag=5) */
    void  (* NSL_FN map_set)(void *, void *, void *); /* (map V*, key V*, val V*) */
    void *(* NSL_FN int_new)(i64);                 /* -> INT V* (tag=0) */
    void *(* NSL_FN bool_new)(i64);                /* -> BOOL V* (tag=2) */
    i64   (* NSL_FN veq)(void *, void *);          /* deep equality, 0/1 */
    void  (* NSL_FN fail)(const char *, u64);      /* write stderr, exit 70 */
    void  *nil;
    void *(* NSL_FN call)(void *closure, void *arg); /* invoke a Siu closure with one argument */
    u64   (* NSL_FN getattr)(const char *path);       /* GetFileAttributesA */
    i64   (* NSL_FN mkdir1)(const char *path, void *sec); /* CreateDirectoryA -> BOOL */
    i64   (* NSL_FN del)(const char *path);           /* DeleteFileA -> BOOL */
    i64   (* NSL_FN rmdir)(const char *path);         /* RemoveDirectoryA -> BOOL */
    i64   (* NSL_FN ren)(const char *from, const char *to); /* MoveFileA -> BOOL */
    void *(* NSL_FN findfirst)(const char *pat, void *data); /* FindFirstFileA */
    i64   (* NSL_FN findclose)(void *h);              /* FindClose */
    i64   (* NSL_FN last_error)(void);                /* GetLastError */
    /* slots 21..28: syntax-level helpers (fmt.format, test.*, diag.*, the
     * range/float/eprint globals, list.sort_by and the fs byte helpers) */
    void *(* NSL_FN to_str)(void *v);                 /* any V* -> STR V* */
    void *(* NSL_FN float_new)(double d);             /* -> FLOAT V* */
    double (* NSL_FN strtod)(const char *, char **);
    void  (* NSL_FN write_err)(const char *, u64);    /* write(2, buf, len) */
    void *(* NSL_FN call2)(void *closure, void *a, void *b);
    void *(* NSL_FN fopen)(const char *, const char *);
    u64   (* NSL_FN fwrite)(const void *, u64, u64, void *);
    i64   (* NSL_FN fclose)(void *);
};

typedef struct V { i64 tag; i64 a; i64 b; i64 c; } V;
typedef struct Ent { V *k; V *v; } Ent;

#define TAG_INT   0
#define TAG_FLOAT 1
#define TAG_BOOL 2
#define TAG_STR  3
#define TAG_LIST 4
#define TAG_MAP  5
#define TAG_NIL  7

static const char *tag_name(i64 tag)
{
    if (tag == 0) return "int";
    if (tag == 1) return "float";
    if (tag == 2) return "bool";
    if (tag == 3) return "str";
    if (tag == 4) return "list";
    if (tag == 5) return "map";
    if (tag == 6) return "fn";
    if (tag == 7) return "nil";
    return "?";
}

static i64 slen(const char *s)
{
    i64 n = 0;
    while (s[n]) n++;
    return n;
}

static void fail_msg(NslApi *api, const char *msg)
{
    api->fail(msg, (u64)slen(msg));
}

static void put_dec(char *buf, i64 *pos, i64 v)
{
    if (v < 0) { buf[(*pos)++] = '-'; v = -v; }
    char tmp[24];
    i64 n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v > 0) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0) buf[(*pos)++] = tmp[--n];
}

/* "error[SIU-E0503]: <head> <a> <mid> <b> <mid2> <c> <tail>\n" */
static void fail_three(NslApi *api, const char *head, i64 a, const char *mid,
                       i64 b, const char *mid2, i64 c, const char *tail)
{
    char buf[160];
    i64 p = 0;
    i64 i = 0;
    while (head[i]) buf[p++] = head[i++];
    put_dec(buf, &p, a);
    i = 0;
    while (mid[i]) buf[p++] = mid[i++];
    put_dec(buf, &p, b);
    i = 0;
    while (mid2[i]) buf[p++] = mid2[i++];
    put_dec(buf, &p, c);
    i = 0;
    while (tail[i]) buf[p++] = tail[i++];
    buf[p++] = '\n';
    api->fail(buf, (u64)p);
}

/* ------------------------------------------------------------------ */
/* list: pop / insert / remove_at / clear                                */
/* ------------------------------------------------------------------ */

void *NSL_FN nsl_list_pop(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: list.pop expects a list");
    if (l->b == 0) {
        fail_msg(api, "error[SIU-E0503]: list.pop cannot be called on an empty list (length 0)");
    }
    l->b -= 1;
    return ((V **)l->a)[l->b];
}

void *NSL_FN nsl_list_insert(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    V *iv = (V *)argv[1];
    i64 idx = iv->a;
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: list.insert expects a list");
    if (idx < 0 || idx > l->b) {
        fail_three(api, "error[SIU-E0503]: list.insert index ", idx,
                   " is out of range (length ", l->b, ", valid 0..", l->b,
                   ")");
    }
    if (l->b >= l->c) {
        i64 nc = l->c ? l->c * 2 : 16;
        l->a = (i64)api->realloc((void *)l->a, (u64)(nc * 8));
        l->c = nc;
    }
    V **items = (V **)l->a;
    i64 i = l->b;
    while (i > idx) { items[i] = items[i - 1]; i--; }
    items[idx] = (V *)argv[2];
    l->b += 1;
    return api->nil;
}

void *NSL_FN nsl_list_remove_at(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    V *iv = (V *)argv[1];
    i64 idx = iv->a;
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: list.remove_at expects a list");
    if (idx < 0 || idx >= l->b) {
        fail_three(api, "error[SIU-E0503]: list.remove_at index ", idx,
                   " is out of range (length ", l->b, ", valid 0..", l->b - 1,
                   ")");
    }
    V **items = (V **)l->a;
    V *out = items[idx];
    i64 i = idx;
    while (i + 1 < l->b) { items[i] = items[i + 1]; i++; }
    l->b -= 1;
    return out;
}

void *NSL_FN nsl_list_clear(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: list.clear expects a list");
    l->b = 0;
    return api->nil;
}

/* ------------------------------------------------------------------ */
/* list: index_of / contains                                            */
/* ------------------------------------------------------------------ */

void *NSL_FN nsl_list_index_of(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    V **items = (V **)l->a;
    i64 i;
    for (i = 0; i < l->b; i++) {
        if (api->veq(items[i], argv[1])) return api->int_new(i);
    }
    return api->int_new(-1);
}

void *NSL_FN nsl_list_contains(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    V **items = (V **)l->a;
    i64 i;
    for (i = 0; i < l->b; i++) {
        if (api->veq(items[i], argv[1])) return api->bool_new(1);
    }
    return api->bool_new(0);
}

/* ------------------------------------------------------------------ */
/* list: slice / concat / reverse / flatten                             */
/* ------------------------------------------------------------------ */

void *NSL_FN nsl_list_slice(NslApi *api, i64 argc, void **argv)
{
    V *l = (V *)argv[0];
    V **items = (V **)l->a;
    i64 start = ((V *)argv[1])->a;
    i64 end = (argc >= 3) ? ((V *)argv[2])->a : l->b;
    i64 len = l->b;
    if (start < 0) start = 0;
    if (start > len) start = len;
    if (end < 0) end = 0;
    if (end > len) end = len;
    V *out = (V *)api->list_new();
    i64 i;
    for (i = start; i < end; i++) api->list_push(out, items[i]);
    return out;
}

void *NSL_FN nsl_list_concat(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *a = (V *)argv[0];
    V *b = (V *)argv[1];
    V **ai = (V **)a->a;
    V **bi = (V **)b->a;
    V *out = (V *)api->list_new();
    i64 i;
    for (i = 0; i < a->b; i++) api->list_push(out, ai[i]);
    for (i = 0; i < b->b; i++) api->list_push(out, bi[i]);
    return out;
}

void *NSL_FN nsl_list_reverse(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    V **items = (V **)l->a;
    V *out = (V *)api->list_new();
    i64 i = l->b;
    while (i-- > 0) api->list_push(out, items[i]);
    return out;
}

void *NSL_FN nsl_list_flatten(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    V **items = (V **)l->a;
    V *out = (V *)api->list_new();
    i64 i;
    for (i = 0; i < l->b; i++) {
        V *e = items[i];
        if (e->tag == TAG_LIST) {
            V **sub = (V **)e->a;
            i64 k;
            for (k = 0; k < e->b; k++) api->list_push(out, sub[k]);
        } else {
            api->list_push(out, e);
        }
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* map: values / entries / remove / clear                               */
/* ------------------------------------------------------------------ */

void *NSL_FN nsl_map_values(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *m = (V *)argv[0];
    Ent *e = (Ent *)m->a;
    V *out = (V *)api->list_new();
    i64 i;
    if (m->tag != TAG_MAP) fail_msg(api, "error[SIU-E0515]: map.values expects a map");
    for (i = 0; i < m->b; i++) api->list_push(out, e[i].v);
    return out;
}

void *NSL_FN nsl_map_entries(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *m = (V *)argv[0];
    Ent *e = (Ent *)m->a;
    V *out = (V *)api->list_new();
    i64 i;
    if (m->tag != TAG_MAP) fail_msg(api, "error[SIU-E0515]: map.entries expects a map");
    for (i = 0; i < m->b; i++) {
        V *pair = (V *)api->map_new();
        api->map_set(pair, api->str_new("key", 3), e[i].k);
        api->map_set(pair, api->str_new("value", 5), e[i].v);
        api->list_push(out, pair);
    }
    return out;
}

void *NSL_FN nsl_map_remove(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *m = (V *)argv[0];
    V *key = (V *)argv[1];
    Ent *e = (Ent *)m->a;
    i64 i;
    if (m->tag != TAG_MAP) fail_msg(api, "error[SIU-E0515]: map.remove expects a map");
    for (i = 0; i < m->b; i++) {
        V *k = e[i].k;
        if (k && k->tag == TAG_STR && key->tag == TAG_STR &&
            k->b == key->b && api->veq(k, key)) {
            i64 j = i;
            while (j + 1 < m->b) { e[j].k = e[j + 1].k; e[j].v = e[j + 1].v; j++; }
            m->b -= 1;
            return api->bool_new(1);
        }
    }
    return api->bool_new(0);
}

void *NSL_FN nsl_map_clear(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *m = (V *)argv[0];
    if (m->tag != TAG_MAP) fail_msg(api, "error[SIU-E0515]: map.clear expects a map");
    m->b = 0;
    return api->nil;
}

/* ------------------------------------------------------------------ */
/* shared UTF-8 helpers                                                */
/* ------------------------------------------------------------------ */

static i64 u8_width(u8 c)
{
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

static i64 u8_count(const char *s, i64 n)
{
    i64 i = 0, c = 0;
    while (i < n) {
        i64 w = u8_width((u8)s[i]);
        if (i + w > n) break;
        i += w;
        c++;
    }
    return c;
}

static i64 u8_offset(const char *s, i64 n, i64 cp)
{
    i64 i = 0, k = 0;
    while (i < n && k < cp) {
        i += u8_width((u8)s[i]);
        k++;
    }
    return (i <= n && k == cp) ? i : -1;
}

static i64 u8_decode(const char *s, i64 n, i64 at, u64 *out)
{
    u8 c = (u8)s[at];
    if (c < 0x80) { *out = c; return at + 1; }
    i64 w = u8_width(c);
    if (at + w > n) { *out = c; return at + 1; }
    u64 v;
    if (w == 2) v = (u64)(c & 0x1F);
    else if (w == 3) v = (u64)(c & 0x0F);
    else v = (u64)(c & 0x07);
    i64 k;
    for (k = 1; k < w; k++) {
        u8 cc = (u8)s[at + k];
        if ((cc & 0xC0) != 0x80) { *out = c; return at + 1; }
        v = (v << 6) | (u64)(cc & 0x3F);
    }
    *out = v;
    return at + w;
}

static i64 u8_write(char *out, u64 cp)
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static i64 put_str(char *buf, i64 p, const char *s)
{
    while (*s) buf[p++] = *s++;
    return p;
}

static i64 put_neg_dec(char *buf, i64 p, i64 v)
{
    put_dec(buf, &p, v);
    return p;
}

/* ------------------------------------------------------------------ */
/* fmt.bin / fmt.oct / fmt.hex                                          */
/* ------------------------------------------------------------------ */

static void *fmt_base(NslApi *api, i64 argc, void **argv, i64 base, const char *name)
{
    (void)argc;
    V *v = (V *)argv[0];
    if (v->tag != TAG_INT)
        fail_msg(api, "error[SIU-E0515]: fmt expects an integer");
    i64 n = v->a;
    if (n < 0) {
        char b[256];
        i64 p = 0;
        p = put_str(b, p, "error[SIU-E0515]: fmt.");
        p = put_str(b, p, name);
        p = put_str(b, p, " accepts only non-negative integers, got ");
        p = put_neg_dec(b, p, n);
        p = put_str(b, p, " (consider hash.hex or fmt.format)\n");
        api->fail(b, (u64)p);
    }
    char tmp[80];
    i64 p = 80;
    if (n == 0) tmp[--p] = '0';
    while (n > 0) {
        i64 d = n % base;
        tmp[--p] = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
        n /= base;
    }
    return api->str_new(tmp + p, (u64)(80 - p));
}

void *NSL_FN nsl_fmt_bin(NslApi *api, i64 argc, void **argv) { return fmt_base(api, argc, argv, 2, "bin"); }
void *NSL_FN nsl_fmt_oct(NslApi *api, i64 argc, void **argv) { return fmt_base(api, argc, argv, 8, "oct"); }
void *NSL_FN nsl_fmt_hex(NslApi *api, i64 argc, void **argv) { return fmt_base(api, argc, argv, 16, "hex"); }

/* ------------------------------------------------------------------ */
/* str: replace / substring / chars / chr / ord / repeat / pad / parse  */
/* ------------------------------------------------------------------ */

static i64 bytes_find(const char *s, i64 n, const char *sub, i64 m, i64 from)
{
    i64 i;
    if (m == 0) return from <= n ? from : -1;
    for (i = from; i + m <= n; i++) {
        i64 k = 0;
        while (k < m && s[i + k] == sub[k]) k++;
        if (k == m) return i;
    }
    return -1;
}

void *NSL_FN nsl_str_replace(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *sv = (V *)argv[0], *ov = (V *)argv[1], *nv = (V *)argv[2];
    if (sv->tag != TAG_STR || ov->tag != TAG_STR || nv->tag != TAG_STR)
        fail_msg(api, "error[SIU-E0515]: str.replace expects strings");
    if (ov->b == 0)
        fail_msg(api, "error[SIU-E0515]: str.replace old must not be an empty string");
    const char *s = (const char *)sv->a;
    const char *old = (const char *)ov->a;
    const char *nw = (const char *)nv->a;
    i64 sl = sv->b, ol = ov->b, nl = nv->b;
    i64 count = 0, at = 0, i;
    while ((i = bytes_find(s, sl, old, ol, at)) != -1) { count++; at = i + ol; }
    i64 outlen = sl + count * (nl - ol);
    char *out = (char *)api->alloc((u64)(outlen + 1));
    i64 p = 0, start = 0;
    while ((i = bytes_find(s, sl, old, ol, start)) != -1) {
        i64 k;
        for (k = start; k < i; k++) out[p++] = s[k];
        for (k = 0; k < nl; k++) out[p++] = nw[k];
        start = i + ol;
    }
    for (i = start; i < sl; i++) out[p++] = s[i];
    return api->str_new(out, (u64)p);
}

void *NSL_FN nsl_str_substring(NslApi *api, i64 argc, void **argv)
{
    V *sv = (V *)argv[0];
    if (sv->tag != TAG_STR) fail_msg(api, "error[SIU-E0515]: str.substring expects a string");
    const char *s = (const char *)sv->a;
    i64 sl = sv->b;
    i64 cp = u8_count(s, sl);
    i64 start = ((V *)argv[1])->a;
    i64 end = (argc >= 3) ? ((V *)argv[2])->a : cp;
    if (start < 0) start = 0;
    if (start > cp) start = cp;
    if (end < 0) end = 0;
    if (end > cp) end = cp;
    if (start > end) return api->str_new("", 0);
    i64 b1 = u8_offset(s, sl, start);
    i64 b2 = u8_offset(s, sl, end);
    if (b1 < 0 || b2 < 0) return api->str_new("", 0);
    return api->str_new(s + b1, (u64)(b2 - b1));
}

void *NSL_FN nsl_str_chars(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *sv = (V *)argv[0];
    if (sv->tag != TAG_STR) fail_msg(api, "error[SIU-E0515]: str.chars expects a string");
    const char *s = (const char *)sv->a;
    i64 sl = sv->b, at = 0;
    V *out = (V *)api->list_new();
    while (at < sl) {
        i64 next = at + u8_width((u8)s[at]);
        if (next > sl) break;
        api->list_push(out, api->str_new(s + at, (u64)(next - at)));
        at = next;
    }
    return out;
}

void *NSL_FN nsl_str_chr(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *v = (V *)argv[0];
    if (v->tag != TAG_INT)
        fail_msg(api, "error[SIU-E0314]: Code point must be an int in 0..0x10FFFF");
    i64 n = v->a;
    if (n < 0 || n > 0x10FFFF) {
        char b[160];
        i64 p = 0;
        p = put_str(b, p, "error[SIU-E0314]: Code point must be in 0..0x10FFFF; actual = ");
        p = put_neg_dec(b, p, n);
        p = put_str(b, p, "\n");
        api->fail(b, (u64)p);
    }
    if (n >= 0xD800 && n <= 0xDFFF) {
        char b[200];
        i64 p = 0;
        p = put_str(b, p, "error[SIU-E0314]: Code point ");
        p = put_neg_dec(b, p, n);
        p = put_str(b, p, " falls in the Unicode surrogate range (0xD800..0xDFFF), not a valid character\n");
        api->fail(b, (u64)p);
    }
    char enc[5];
    i64 w = u8_write(enc, (u64)n);
    return api->str_new(enc, (u64)w);
}

void *NSL_FN nsl_str_ord(NslApi *api, i64 argc, void **argv)
{
    V *sv = (V *)argv[0];
    if (sv->tag != TAG_STR) fail_msg(api, "error[SIU-E0515]: str.ord expects a string");
    const char *s = (const char *)sv->a;
    i64 sl = sv->b;
    i64 cp = u8_count(s, sl);
    i64 idx = (argc >= 2) ? ((V *)argv[1])->a : 0;
    if (idx < 0 || idx >= cp) {
        char b[200];
        i64 p = 0;
        p = put_str(b, p, "error[SIU-E0503]: str.ord: index ");
        p = put_neg_dec(b, p, idx);
        p = put_str(b, p, " is out of range (length ");
        p = put_neg_dec(b, p, cp);
        p = put_str(b, p, ", valid 0..");
        p = put_neg_dec(b, p, cp == 0 ? 0 : cp - 1);
        p = put_str(b, p, ")\n");
        api->fail(b, (u64)p);
    }
    i64 off = u8_offset(s, sl, idx);
    u64 out = 0;
    u8_decode(s, sl, off, &out);
    return api->int_new((i64)out);
}

void *NSL_FN nsl_str_repeat(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *sv = (V *)argv[0];
    if (sv->tag != TAG_STR) fail_msg(api, "error[SIU-E0515]: str.repeat expects a string");
    i64 n = ((V *)argv[1])->a;
    if (n < 0) {
        char b[200];
        i64 p = 0;
        p = put_str(b, p, "error[SIU-E0515]: str.repeat count must not be negative; actual ");
        p = put_neg_dec(b, p, n);
        p = put_str(b, p, "\n");
        api->fail(b, (u64)p);
    }
    const char *s = (const char *)sv->a;
    i64 sl = sv->b;
    i64 total = sl * n;
    char *out = (char *)api->alloc((u64)(total + 1));
    i64 p = 0, k;
    for (k = 0; k < n; k++) {
        i64 j;
        for (j = 0; j < sl; j++) out[p++] = s[j];
    }
    return api->str_new(out, (u64)p);
}

static void *pad_impl(NslApi *api, i64 argc, void **argv, i64 at_start)
{
    V *sv = (V *)argv[0];
    if (sv->tag != TAG_STR) fail_msg(api, "error[SIU-E0515]: str.pad expects a string");
    const char *s = (const char *)sv->a;
    i64 sl = sv->b;
    i64 cp = u8_count(s, sl);
    i64 width = ((V *)argv[1])->a;
    const char *pad = " ";
    i64 pl = 1, pcp = 1;
    if (argc >= 3) {
        V *pv = (V *)argv[2];
        if (pv->tag != TAG_STR) fail_msg(api, "error[SIU-E0515]: str.pad expects a string");
        pad = (const char *)pv->a;
        pl = pv->b;
        pcp = u8_count(pad, pl);
    }
    if (pcp != 1) {
        char b[160];
        i64 p = 0;
        p = put_str(b, p, "error[SIU-E0515]: str.");
        p = put_str(b, p, at_start ? "pad_start" : "pad_end");
        p = put_str(b, p, " pad must be a single code point; actual ");
        p = put_neg_dec(b, p, pcp);
        p = put_str(b, p, "\n");
        api->fail(b, (u64)p);
    }
    if (width <= cp) return api->str_new(s, (u64)sl);
    i64 extra = width - cp;
    i64 total = sl + extra * pl;
    char *out = (char *)api->alloc((u64)(total + 1));
    i64 p = 0, k;
    if (at_start) {
        for (k = 0; k < extra; k++) { i64 j; for (j = 0; j < pl; j++) out[p++] = pad[j]; }
        for (k = 0; k < sl; k++) out[p++] = s[k];
    } else {
        for (k = 0; k < sl; k++) out[p++] = s[k];
        for (k = 0; k < extra; k++) { i64 j; for (j = 0; j < pl; j++) out[p++] = pad[j]; }
    }
    return api->str_new(out, (u64)p);
}

void *NSL_FN nsl_str_pad_start(NslApi *api, i64 argc, void **argv) { return pad_impl(api, argc, argv, 1); }
void *NSL_FN nsl_str_pad_end(NslApi *api, i64 argc, void **argv) { return pad_impl(api, argc, argv, 0); }

static int is_space(u8 c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

void *NSL_FN nsl_str_parse_int(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *sv = (V *)argv[0];
    if (sv->tag != TAG_STR) fail_msg(api, "error[SIU-E0515]: str.parse_int expects a string");
    const char *s = (const char *)sv->a;
    i64 i = 0, neg = 0;
    while (is_space((u8)s[i])) i++;
    if (s[i] == '+' || s[i] == '-') { neg = (s[i] == '-'); i++; }
    if (s[i] < '0' || s[i] > '9') goto bad;
    {
        u64 acc = 0;
        u64 limit = neg ? 9223372036854775807ULL + 1ULL : 9223372036854775807ULL;
        while (s[i] >= '0' && s[i] <= '9') {
            u64 d = (u64)(s[i] - '0');
            if (acc > (limit - d) / 10) {
                char b[320];
                i64 p = 0;
                p = put_str(b, p, "error[SIU-E0511]: str.parse_int overflow: \"");
                p = put_str(b, p, s);
                p = put_str(b, p, "\" is out of int64 range\n");
                api->fail(b, (u64)p);
            }
            acc = acc * 10 + d;
            i++;
        }
        while (is_space((u8)s[i])) i++;
        if (s[i] != '\0') goto bad;
        i64 v = (i64)acc;
        if (neg) v = -v;
        return api->int_new(v);
    }
bad:
    {
        char b[320];
        i64 p = 0;
        p = put_str(b, p, "error[SIU-E0515]: str.parse_int cannot parse \"");
        p = put_str(b, p, s);
        p = put_str(b, p, "\"\n");
        api->fail(b, (u64)p);
    }
    return api->nil;
}

/* ------------------------------------------------------------------ */
/* list: all / any / each                                               */
/* ------------------------------------------------------------------ */

static void *list_pred(NslApi *api, i64 argc, void **argv, i64 mode)
{
    (void)argc;
    V *l = (V *)argv[0];
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: list predicate expects a list");
    V **items = (V **)l->a;
    i64 i;
    for (i = 0; i < l->b; i++) {
        V *r = (V *)api->call(argv[1], items[i]);
        if (r->tag != TAG_BOOL) {
            char b[160];
            i64 p = 0;
            p = put_str(b, p, "error[SIU-E0510]: ");
            p = put_str(b, p, mode ? "all" : "any");
            p = put_str(b, p, " predicate must return bool");
            api->fail(b, (u64)p);
        }
        if (mode && !r->a) return api->bool_new(0);
        if (!mode && r->a) return api->bool_new(1);
    }
    return api->bool_new(mode ? 1 : 0);
}

void *NSL_FN nsl_list_all(NslApi *api, i64 argc, void **argv) { return list_pred(api, argc, argv, 1); }
void *NSL_FN nsl_list_any(NslApi *api, i64 argc, void **argv) { return list_pred(api, argc, argv, 0); }

void *NSL_FN nsl_list_each(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: list.each expects a list");
    V **items = (V **)l->a;
    i64 i;
    for (i = 0; i < l->b; i++) (void)api->call(argv[1], items[i]);
    return api->nil;
}

/* ------------------------------------------------------------------ */
/* fs: exists / is_file / is_dir / mkdir / remove / rename / size      */
/* ------------------------------------------------------------------ */

static void *path_of(NslApi *api, void *v, const char *who)
{
    V *s = (V *)v;
    if (s->tag != TAG_STR) {
        (void)who;
        fail_msg(api, "error[SIU-E0515]: fs expects a string path");
    }
    return (void *)s->a;
}

static void fail_path(NslApi *api, const char *code, const char *path, const char *what)
{
    char b[400];
    i64 p = 0;
    p = put_str(b, p, "error[");
    p = put_str(b, p, code);
    p = put_str(b, p, "]: path '");
    p = put_str(b, p, path);
    p = put_str(b, p, "' ");
    p = put_str(b, p, what);
    p = put_str(b, p, "\n");
    api->fail(b, (u64)p);
}

static i64 attr_of(NslApi *api, const char *path)
{
    u64 a = api->getattr(path);
    if (a == 0xFFFFFFFFULL) {
        i64 e = api->last_error();
        if (e == 2) return -1;          /* ERROR_FILE_NOT_FOUND */
        if (e == 3) return -1;          /* ERROR_PATH_NOT_FOUND */
    }
    return (i64)a;
}

void *NSL_FN nsl_fs_exists(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.exists");
    return api->bool_new(attr_of(api, p) >= 0 ? 1 : 0);
}

void *NSL_FN nsl_fs_is_file(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.is_file");
    i64 a = attr_of(api, p);
    return api->bool_new(a >= 0 && !(a & 0x10) ? 1 : 0);
}

void *NSL_FN nsl_fs_is_dir(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.is_dir");
    i64 a = attr_of(api, p);
    return api->bool_new(a >= 0 && (a & 0x10) ? 1 : 0);
}

void *NSL_FN nsl_fs_mkdir(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.mkdir");
    i64 n = ((V *)argv[0])->b;
    char *tmp = (char *)api->alloc((u64)(n + 1));
    i64 i;
    for (i = 0; i <= n; i++) tmp[i] = p[i];
    i64 start = 0;
    if (n >= 2 && tmp[0] && tmp[1] == ':') start = 2;
    if (start < n && (tmp[start] == '\\' || tmp[start] == '/')) start++;
    for (i = start; i <= n; i++) {
        if (tmp[i] == '\\' || tmp[i] == '/' || tmp[i] == 0) {
            char sep = tmp[i];
            i64 e;
            tmp[i] = 0;
            if (i > 0 && api->mkdir1(tmp, (void *)0) == 0) {
                e = api->last_error();
                if (e != 183) {
                    char b[420];
                    i64 q = 0;
                    q = put_str(b, q, "error[SIU-E0604]: path '");
                    q = put_str(b, q, tmp);
                    q = put_str(b, q, "' is unusable (mkdir failed, code ");
                    q = put_neg_dec(b, q, e);
                    q = put_str(b, q, ")\n");
                    api->fail(b, (u64)q);
                }
            }
            if (sep == 0) break;
            tmp[i] = sep;
        }
    }
    return api->nil;
}

void *NSL_FN nsl_fs_remove(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.remove");
    if (api->del(p)) return api->nil;
    if (api->rmdir(p)) return api->nil;
    fail_path(api, "SIU-E0604", p, "is unusable (remove failed)");
    return api->nil;
}

void *NSL_FN nsl_fs_rename(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *from = (const char *)path_of(api, argv[0], "fs.rename");
    const char *to = (const char *)path_of(api, argv[1], "fs.rename");
    if (api->ren(from, to)) return api->nil;
    fail_path(api, "SIU-E0604", from, "is unusable (rename failed)");
    return api->nil;
}

void *NSL_FN nsl_fs_size(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.size");
    i64 a = attr_of(api, p);
    if (a >= 0 && (a & 0x10)) fail_path(api, "SIU-E0604", p, "is unusable (size wants a file)");
    char data[320];
    i64 k;
    for (k = 0; k < 320; k++) data[k] = 0;
    void *h = api->findfirst(p, data);
    if (h == (void *)-1) fail_path(api, "SIU-E0604", p, "is unusable (size failed)");
    u64 high = *(u64 *)(data + 28);
    u64 low = *(u64 *)(data + 32);
    api->findclose(h);
    (void)high;
    (void)low;
    return api->int_new((i64)((high & 0xFFFFFFFFULL) << 32 | (low & 0xFFFFFFFFULL)));
}

/* ====================================================================== */
/* Syntax-level helpers: the globals and small module functions the native
 * backend used to reject with SIU-E0405. Kept here rather than in the emitter
 * because they are string/loop heavy and read far better as C. */
/* ====================================================================== */

static const char *vstr(V *v) { return (const char *)v->a; }
static i64 vstrlen(V *v) { return v->b; }

static i64 put_lit(char *buf, i64 p, const char *s)
{
    while (*s) buf[p++] = *s++;
    return p;
}

/* "error[...]: <head><s><tail>\n" straight into api->fail */
static void fail_with_str(NslApi *api, const char *head, const char *s, i64 n,
                          const char *tail)
{
    i64 cap = 160 + n;
    char *buf = (char *)api->alloc((u64)cap);
    i64 p = 0;
    p = put_lit(buf, p, head);
    for (i64 i = 0; i < n; i++) buf[p++] = s[i];
    p = put_lit(buf, p, tail);
    api->fail(buf, (u64)p);
}

/* "error[...]: <head><a><mid><b><tail>" */
static void fail_pair(NslApi *api, const char *head, i64 a, const char *mid,
                      i64 b, const char *tail)
{
    char buf[224];
    i64 p = 0;
    p = put_lit(buf, p, head);
    put_dec(buf, &p, a);
    p = put_lit(buf, p, mid);
    put_dec(buf, &p, b);
    p = put_lit(buf, p, tail);
    api->fail(buf, (u64)p);
}

void *NSL_FN nsl_global_range(NslApi *api, i64 argc, void **argv)
{
    i64 a = 0, b = 0, step = 1;
    if (argc == 1) {
        b = ((V *)argv[0])->a;
    } else if (argc == 2) {
        a = ((V *)argv[0])->a;
        b = ((V *)argv[1])->a;
    } else {
        a = ((V *)argv[0])->a;
        b = ((V *)argv[1])->a;
        step = ((V *)argv[2])->a;
    }
    if (step == 0) {
        fail_msg(api, "error[SIU-E0515]: range: step (argument 3) cannot be 0\n");
    }
    V *l = (V *)api->list_new();
    if (step > 0) {
        for (i64 i = a; i < b; i += step) api->list_push(l, api->int_new(i));
    } else {
        for (i64 i = a; i > b; i += step) api->list_push(l, api->int_new(i));
    }
    return l;
}

void *NSL_FN nsl_global_float(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *v = (V *)argv[0];
    if (v->tag == TAG_INT || v->tag == TAG_BOOL) {
        return api->float_new((double)v->a);
    }
    if (v->tag == 1) return v;                        /* already a FLOAT */
    if (v->tag == TAG_STR) {
        const char *t = vstr(v);
        char *end = (char *)0;
        double r = api->strtod(t, &end);
        const char *q = end;
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (end == t || *q != 0) {
            i64 n = vstrlen(v);
            if (n > 200) n = 200;
            fail_with_str(api, "error[SIU-E0515]: str \"", t, n,
                          "\" cannot be parsed as a float");
        }
        return api->float_new(r);
    }
    fail_msg(api, "error[SIU-E0515]: float() expects int, float, bool or str\n");
    return api->nil;
}

void *NSL_FN nsl_global_assert(NslApi *api, i64 argc, void **argv)
{
    V *cond = (V *)argv[0];
    if (cond->tag != TAG_BOOL) {
        fail_with_str(api, "error[SIU-E0510]: condition must be bool, got ",
                      tag_name(cond->tag), slen(tag_name(cond->tag)), "");
    }
    if (cond->a != 0) return api->nil;
    if (argc >= 2) {
        V *m = (V *)argv[1];
        if (m->tag != TAG_STR) {
            fail_with_str(api, "error[SIU-E0515]: message must be str, got ",
                          tag_name(m->tag), slen(tag_name(m->tag)), "");
        }
        fail_with_str(api, "error[SIU-E0508]: assertion failed: condition expression: ",
                      vstr(m), vstrlen(m), "");
    }
    fail_msg(api, "error[SIU-E0508]: assertion failed: condition expression");
    return api->nil;
}

void *NSL_FN nsl_global_error(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *m = (V *)argv[0];
    if (m->tag != TAG_STR) {
        fail_msg(api, "error[SIU-E0515]: error() message must be str\n");
    }
    fail_with_str(api, "error[SIU-E0509]: program raised an error: ", vstr(m),
                  vstrlen(m), "");
    return api->nil;
}

static void write_all(NslApi *api, i64 argc, void **argv, i64 newline)
{
    for (i64 i = 0; i < argc; i++) {
        if (i > 0) api->write_err(" ", 1);
        V *s = (V *)api->to_str(argv[i]);
        api->write_err(vstr(s), (u64)vstrlen(s));
    }
    if (newline) api->write_err("\n", 1);
}

void *NSL_FN nsl_global_eprint(NslApi *api, i64 argc, void **argv)
{
    write_all(api, argc, argv, 0);
    return api->nil;
}

void *NSL_FN nsl_global_eprintln(NslApi *api, i64 argc, void **argv)
{
    write_all(api, argc, argv, 1);
    return api->nil;
}

void *NSL_FN nsl_test_assert_eq(NslApi *api, i64 argc, void **argv)
{
    V *act = (V *)argv[0];
    V *exp = (V *)argv[1];
    if (api->veq(act, exp)) return api->nil;
    V *as = (V *)api->to_str(act);
    V *es = (V *)api->to_str(exp);
    i64 cap = 160 + vstrlen(as) + vstrlen(es) + (argc >= 3 ? vstrlen((V *)argv[2]) : 0);
    char *buf = (char *)api->alloc((u64)cap);
    i64 p = 0;
    p = put_lit(buf, p, "error[SIU-E0508]: assertion failed: expected ");
    for (i64 i = 0; i < vstrlen(es); i++) buf[p++] = vstr(es)[i];
    p = put_lit(buf, p, ", got ");
    for (i64 i = 0; i < vstrlen(as); i++) buf[p++] = vstr(as)[i];
    if (argc >= 3) {
        V *m = (V *)argv[2];
        p = put_lit(buf, p, ": ");
        for (i64 i = 0; i < vstrlen(m); i++) buf[p++] = vstr(m)[i];
    }
    p = put_lit(buf, p, "\n");
    api->fail(buf, (u64)p);
    return api->nil;
}

void *NSL_FN nsl_test_assert_true(NslApi *api, i64 argc, void **argv)
{
    V *cond = (V *)argv[0];
    if (cond->tag != TAG_BOOL) {
        fail_with_str(api, "error[SIU-E0510]: condition must be a bool, got ",
                      tag_name(cond->tag), slen(tag_name(cond->tag)), "");
    }
    if (cond->a != 0) return api->nil;
    if (argc >= 2) {
        V *m = (V *)argv[1];
        fail_with_str(api, "error[SIU-E0508]: assertion failed: ", vstr(m),
                      vstrlen(m), "");
    }
    fail_msg(api, "error[SIU-E0508]: assertion failed: condition is false");
    return api->nil;
}

void *NSL_FN nsl_test_fail(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *m = (V *)argv[0];
    fail_with_str(api, "error[SIU-E0509]: program raised an error: ", vstr(m),
                  vstrlen(m), "");
    return api->nil;
}

void *NSL_FN nsl_diag_warn(NslApi *api, i64 argc, void **argv)
{
    V *m = (V *)argv[0];
    V *s = (V *)api->to_str(m);
    i64 n = vstrlen(s);
    /* argv[1..3], when present, are the call-site file/line/col the VM prints
     * as the "  --> file:line:col" trail */
    i64 flen = (argc >= 4) ? vstrlen((V *)argv[1]) : 0;
    char *buf = (char *)api->alloc((u64)(n + flen + 64));
    i64 p = 0;
    p = put_lit(buf, p, "warning[SIU-W0901]: ");
    for (i64 i = 0; i < n; i++) buf[p++] = vstr(s)[i];
    p = put_lit(buf, p, "\n");
    if (argc >= 4 && flen > 0) {
        p = put_lit(buf, p, "  --> ");
        for (i64 i = 0; i < flen; i++) buf[p++] = vstr((V *)argv[1])[i];
        buf[p++] = ':';
        put_dec(buf, &p, ((V *)argv[2])->a);
        buf[p++] = ':';
        put_dec(buf, &p, ((V *)argv[3])->a);
        p = put_lit(buf, p, "\n");
    }
    api->write_err(buf, (u64)p);
    return api->nil;
}

void *NSL_FN nsl_diag_info(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *m = (V *)argv[0];
    V *s = (V *)api->to_str(m);
    i64 n = vstrlen(s);
    char *buf = (char *)api->alloc((u64)(n + 16));
    i64 p = 0;
    p = put_lit(buf, p, "siu: ");
    for (i64 i = 0; i < n; i++) buf[p++] = vstr(s)[i];
    p = put_lit(buf, p, "\n");
    api->write_err(buf, (u64)p);
    return api->nil;
}

/* fmt.format(template, ...): positional {} placeholders, {{ and }} escapes. */
void *NSL_FN nsl_fmt_format(NslApi *api, i64 argc, void **argv)
{
    V *tpl = (V *)argv[0];
    const char *t = vstr(tpl);
    i64 tn = vstrlen(tpl);
    i64 nargs = argc - 1;

    i64 expected = 0;
    for (i64 i = 0; i < tn; i++) {
        if (t[i] == '{') {
            if (i + 1 < tn && t[i + 1] == '{') { i++; continue; }
            if (i + 1 < tn && t[i + 1] == '}') { expected++; i++; continue; }
            fail_pair(api, "error[SIU-E0515]: fmt.format: character ", i + 1,
                      " in the template is a lone '{'", 0,
                      " (write {{ or {} instead)");
        }
        if (t[i] == '}') {
            if (i + 1 < tn && t[i + 1] == '}') { i++; continue; }
            fail_pair(api, "error[SIU-E0515]: fmt.format: character ", i + 1,
                      " in the template is a lone '}'", 0, " (write }} instead)");
        }
    }
    if (expected != nargs) {
        char buf[192];
        i64 p = 0;
        p = put_lit(buf, p, "error[SIU-E0506]: function \"fmt.format\" expects ");
        put_dec(buf, &p, expected);
        p = put_lit(buf, p, " placeholder arguments, the template has ");
        put_dec(buf, &p, expected);
        p = put_lit(buf, p, " {}, but ");
        put_dec(buf, &p, nargs);
        p = put_lit(buf, p, " were passed\n");
        api->fail(buf, (u64)p);
    }

    V **ps = (V **)api->alloc((u64)((nargs ? nargs : 1) * 8));
    i64 total = tn + 1;
    for (i64 k = 0; k < nargs; k++) {
        V *s = (V *)api->to_str(argv[1 + k]);
        ps[k] = s;
        total += vstrlen(s);
    }
    char *out = (char *)api->alloc((u64)total);
    i64 p = 0;
    i64 ai = 0;
    for (i64 i = 0; i < tn; i++) {
        if (t[i] == '{' && i + 1 < tn && t[i + 1] == '{') { out[p++] = '{'; i++; continue; }
        if (t[i] == '}' && i + 1 < tn && t[i + 1] == '}') { out[p++] = '}'; i++; continue; }
        if (t[i] == '{' && i + 1 < tn && t[i + 1] == '}') {
            V *s = ps[ai++];
            for (i64 j = 0; j < vstrlen(s); j++) out[p++] = vstr(s)[j];
            i++;
            continue;
        }
        out[p++] = t[i];
    }
    return api->str_new(out, (u64)p);
}

/* list.sort_by(list, fn): stable bottom-up merge sort with a comparator that
 * returns int/float, exactly like mod_list.c. */
static i64 sort_cmp(NslApi *api, void *fn, V *a, V *b)
{
    V *r = (V *)api->call2(fn, a, b);
    if (r == 0) return 0;
    if (r->tag == TAG_INT) return r->a;
    if (r->tag == 1) {
        double d;
        i64 bits = r->a;
        /* FLOAT payload is the raw IEEE-754 double in a */
        for (i64 k = 0; k < 8; k++) ((unsigned char *)&d)[k] = (unsigned char)((bits >> (8 * k)) & 0xFF);
        return (i64)d;
    }
    fail_msg(api, "error[SIU-E0515]: list.sort_by comparator must return int/float\n");
    return 0;
}

void *NSL_FN nsl_list_sort_by(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    void *fn = argv[1];
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: list.sort_by expects a list");
    i64 n = l->b;
    V **src = (V **)api->alloc((u64)((n ? n : 1) * 8));
    V **tmp = (V **)api->alloc((u64)((n ? n : 1) * 8));
    for (i64 i = 0; i < n; i++) src[i] = ((V **)l->a)[i];
    for (i64 width = 1; width < n; width *= 2) {
        for (i64 lo = 0; lo < n; lo += 2 * width) {
            i64 mid = lo + width < n ? lo + width : n;
            i64 hi = lo + 2 * width < n ? lo + 2 * width : n;
            i64 i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (sort_cmp(api, fn, src[i], src[j]) <= 0) tmp[k++] = src[i++];
                else tmp[k++] = src[j++];
            }
            while (i < mid) tmp[k++] = src[i++];
            while (j < hi) tmp[k++] = src[j++];
        }
        for (i64 i = 0; i < n; i++) src[i] = tmp[i];
    }
    V *out = (V *)api->list_new();
    for (i64 i = 0; i < n; i++) api->list_push(out, src[i]);
    return out;
}

void *NSL_FN nsl_fs_append_text(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *pv = (V *)argv[0];
    V *tv = (V *)argv[1];
    void *f = api->fopen(vstr(pv), "ab");
    if (f) {
        i64 n = vstrlen(tv);
        if (n > 0) api->fwrite(vstr(tv), 1, (u64)n, f);
        api->fclose(f);
    }
    return api->nil;
}

void *NSL_FN nsl_fs_write_bytes(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *pv = (V *)argv[0];
    V *l = (V *)argv[1];
    if (l->tag != TAG_LIST) fail_msg(api, "error[SIU-E0515]: fs.write_bytes expects a list");
    i64 n = l->b;
    V **items = (V **)l->a;
    unsigned char *buf = (unsigned char *)api->alloc((u64)(n ? n : 1));
    for (i64 i = 0; i < n; i++) {
        V *e = items[i];
        if (e->tag != TAG_INT) {
            char buf2[192];
            i64 p2 = 0;
            p2 = put_lit(buf2, p2, "error[SIU-E0313]: byte values must be ints in 0..255 (element ");
            put_dec(buf2, &p2, i);
            p2 = put_lit(buf2, p2, " = 0, actual type ");
            const char *tn = tag_name(e->tag);
            p2 = put_lit(buf2, p2, tn);
            p2 = put_lit(buf2, p2, ")");
            api->fail(buf2, (u64)p2);
        }
        if (e->a < 0 || e->a > 255) {
            fail_pair(api, "error[SIU-E0313]: byte values must be ints in 0..255 (element ",
                      i, " = ", e->a, ")");
        }
        buf[i] = (unsigned char)e->a;
    }
    void *f = api->fopen(vstr(pv), "wb");
    if (f) {
        if (n > 0) api->fwrite(buf, 1, (u64)n, f);
        api->fclose(f);
    }
    return api->nil;
}

/* net.url_encode: the one net function that is pure computation, so the native
 * backend can emit it. Same rule as the VM: A-Z a-z 0-9 - _ . ~ survive,
 * everything else becomes %XX with upper-case hex. */
void *NSL_FN nsl_net_url_encode(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *sv = (V *)argv[0];
    if (sv->tag != TAG_STR) {
        const char *tn = tag_name(sv->tag);
        fail_with_str(api, "error[SIU-E0515]: net.url_encode argument 1 must be str, got ",
                      tn, slen(tn), "");
    }
    const char *s = vstr(sv);
    i64 n = vstrlen(sv);
    char *out = (char *)api->alloc((u64)(n * 3 + 1));
    static const char hex[] = "0123456789ABCDEF";
    i64 p = 0;
    for (i64 i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out[p++] = (char)ch;
        } else {
            out[p++] = '%';
            out[p++] = hex[ch >> 4];
            out[p++] = hex[ch & 15];
        }
    }
    return api->str_new(out, (u64)p);
}
