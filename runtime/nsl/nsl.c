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
typedef unsigned long long u64;
typedef long long i64;
typedef unsigned char u8;

typedef struct NslApi NslApi;
struct NslApi {
    void *(*alloc)(u64);
    void *(*realloc)(void *, u64);
    void *(*str_new)(const char *, u64);   /* -> STR V* (tag=3) */
    void *(*list_new)(void);               /* -> LIST V* (tag=4) */
    void  (*list_push)(void *, void *);    /* (list V*, elem V*) */
    void *(*map_new)(void);                /* -> MAP V* (tag=5) */
    void  (*map_set)(void *, void *, void *); /* (map V*, key V*, val V*) */
    void *(*int_new)(i64);                 /* -> INT V* (tag=0) */
    void *(*bool_new)(i64);                /* -> BOOL V* (tag=2) */
    i64   (*veq)(void *, void *);          /* deep equality, 0/1 */
    void  (*fail)(const char *, u64);      /* write stderr, exit 70 */
    void  *nil;
    void *(*call)(void *closure, void *arg); /* invoke a Siu closure with one argument */
    u64   (*getattr)(const char *path);       /* GetFileAttributesA */
    i64   (*mkdir1)(const char *path, void *sec); /* CreateDirectoryA -> BOOL */
    i64   (*del)(const char *path);           /* DeleteFileA -> BOOL */
    i64   (*rmdir)(const char *path);         /* RemoveDirectoryA -> BOOL */
    i64   (*ren)(const char *from, const char *to); /* MoveFileA -> BOOL */
    void *(*findfirst)(const char *pat, void *data); /* FindFirstFileA */
    i64   (*findclose)(void *h);              /* FindClose */
    i64   (*last_error)(void);                /* GetLastError */
};

typedef struct V { i64 tag; i64 a; i64 b; i64 c; } V;
typedef struct Ent { V *k; V *v; } Ent;

#define TAG_INT  0
#define TAG_BOOL 2
#define TAG_STR  3
#define TAG_LIST 4
#define TAG_MAP  5
#define TAG_NIL  7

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

void *nsl_list_pop(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_insert(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_remove_at(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_clear(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_index_of(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_contains(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_slice(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_concat(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_reverse(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    V *l = (V *)argv[0];
    V **items = (V **)l->a;
    V *out = (V *)api->list_new();
    i64 i = l->b;
    while (i-- > 0) api->list_push(out, items[i]);
    return out;
}

void *nsl_list_flatten(NslApi *api, i64 argc, void **argv)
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

void *nsl_map_values(NslApi *api, i64 argc, void **argv)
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

void *nsl_map_entries(NslApi *api, i64 argc, void **argv)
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

void *nsl_map_remove(NslApi *api, i64 argc, void **argv)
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

void *nsl_map_clear(NslApi *api, i64 argc, void **argv)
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

void *nsl_fmt_bin(NslApi *api, i64 argc, void **argv) { return fmt_base(api, argc, argv, 2, "bin"); }
void *nsl_fmt_oct(NslApi *api, i64 argc, void **argv) { return fmt_base(api, argc, argv, 8, "oct"); }
void *nsl_fmt_hex(NslApi *api, i64 argc, void **argv) { return fmt_base(api, argc, argv, 16, "hex"); }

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

void *nsl_str_replace(NslApi *api, i64 argc, void **argv)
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

void *nsl_str_substring(NslApi *api, i64 argc, void **argv)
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

void *nsl_str_chars(NslApi *api, i64 argc, void **argv)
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

void *nsl_str_chr(NslApi *api, i64 argc, void **argv)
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

void *nsl_str_ord(NslApi *api, i64 argc, void **argv)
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

void *nsl_str_repeat(NslApi *api, i64 argc, void **argv)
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

void *nsl_str_pad_start(NslApi *api, i64 argc, void **argv) { return pad_impl(api, argc, argv, 1); }
void *nsl_str_pad_end(NslApi *api, i64 argc, void **argv) { return pad_impl(api, argc, argv, 0); }

static int is_space(u8 c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

void *nsl_str_parse_int(NslApi *api, i64 argc, void **argv)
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

void *nsl_list_all(NslApi *api, i64 argc, void **argv) { return list_pred(api, argc, argv, 1); }
void *nsl_list_any(NslApi *api, i64 argc, void **argv) { return list_pred(api, argc, argv, 0); }

void *nsl_list_each(NslApi *api, i64 argc, void **argv)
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

void *nsl_fs_exists(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.exists");
    return api->bool_new(attr_of(api, p) >= 0 ? 1 : 0);
}

void *nsl_fs_is_file(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.is_file");
    i64 a = attr_of(api, p);
    return api->bool_new(a >= 0 && !(a & 0x10) ? 1 : 0);
}

void *nsl_fs_is_dir(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.is_dir");
    i64 a = attr_of(api, p);
    return api->bool_new(a >= 0 && (a & 0x10) ? 1 : 0);
}

void *nsl_fs_mkdir(NslApi *api, i64 argc, void **argv)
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

void *nsl_fs_remove(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *p = (const char *)path_of(api, argv[0], "fs.remove");
    if (api->del(p)) return api->nil;
    if (api->rmdir(p)) return api->nil;
    fail_path(api, "SIU-E0604", p, "is unusable (remove failed)");
    return api->nil;
}

void *nsl_fs_rename(NslApi *api, i64 argc, void **argv)
{
    (void)argc;
    const char *from = (const char *)path_of(api, argv[0], "fs.rename");
    const char *to = (const char *)path_of(api, argv[1], "fs.rename");
    if (api->ren(from, to)) return api->nil;
    fail_path(api, "SIU-E0604", from, "is unusable (rename failed)");
    return api->nil;
}

void *nsl_fs_size(NslApi *api, i64 argc, void **argv)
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
