/* Siu str->value ordered map (docs/07 sec 7).
 * Insertion-order array + FNV-1a 64-bit open addressing index (linear probing + tombstones).
 * Keys are compared byte-exact.
 */
#include "value.h"
#include "common.h"

#include <stdlib.h>
#include <string.h>

#define SLOT_EMPTY   (-1)
#define SLOT_TOMB    (-2)

typedef struct {
    char   *key;     /* owned; non-NULL when alive */
    Value   v;
    bool    alive;
} MEntry;

struct Map {
    int      rc;
    MEntry  *entries;
    size_t   len;      /* number of alive entries */
    size_t   used_e;   /* occupied slots in entries[] (including dead); new entries are appended here */
    size_t   cap;      /* allocated capacity of entries[] */
    int     *index;    /* slot: SLOT_EMPTY / SLOT_TOMB / >=0 is an entries index */
    size_t   slots;    /* power of two */
    size_t   used;     /* live + tombstone, used to trigger rehashing */
};

static uint64_t fnv1a(const char *s) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (; *s; s++) {
        h ^= (uint64_t)(unsigned char)*s;
        h *= UINT64_C(1099511628211);
    }
    return h;
}

/* Look up key in the index. On hit return the entries index; on miss return -1.
 * If tomb_out is non-NULL, write the first tombstone slot on the probe path there ((size_t)-1 if none). */
static int map_probe(const Map *m, const char *key, size_t *tomb_out) {
    size_t mask = m->slots - 1;
    size_t h = (size_t)(fnv1a(key) & mask);
    size_t tomb = (size_t)-1;
    for (;;) {
        int s = m->index[h];
        if (s == SLOT_EMPTY) {
            break;
        }
        if (s == SLOT_TOMB) {
            if (tomb == (size_t)-1) {
                tomb = h;
            }
        } else {
            const MEntry *e = &m->entries[s];
            if (e->alive && strcmp(e->key, key) == 0) {
                if (tomb_out) *tomb_out = (size_t)-1;
                return s;
            }
        }
        h = (h + 1) & mask;
    }
    if (tomb_out) *tomb_out = tomb;
    return -1;
}

/* Rehash: grow the index and rebuild (entries compacted to alive only). */
static bool map_rehash(Map *m, size_t new_slots) {
    int *ni = (int *)siu_calloc(new_slots, sizeof(int));
    if (ni == NULL) {
        return false;
    }
    for (size_t i = 0; i < new_slots; i++) {
        ni[i] = SLOT_EMPTY;
    }
    size_t mask = new_slots - 1;
    size_t w = 0;
    for (size_t i = 0; i < m->used_e; i++) {
        MEntry *e = &m->entries[i];
        if (!e->alive) {
            continue;
        }
        if (w != i) {
            m->entries[w] = *e;
        }
        size_t h = (size_t)(fnv1a(e->key) & mask);
        while (ni[h] != SLOT_EMPTY) {
            h = (h + 1) & mask;
        }
        ni[h] = (int)w;
        w++;
    }
    for (size_t i = w; i < m->used_e; i++) {
        m->entries[i].key = NULL;
        m->entries[i].alive = false;
    }
    siu_free(m->index);
    m->index = ni;
    m->slots = new_slots;
    m->len = w;
    m->used_e = w;
    m->used = w;
    return true;
}

Map *map_new(void) {
    Map *m = (Map *)siu_malloc(sizeof(Map));
    if (m == NULL) {
        return NULL;
    }
    m->rc = 1;
    m->entries = NULL;
    m->len = 0;
    m->used_e = 0;
    m->cap = 0;
    m->slots = 8;
    m->used = 0;
    m->index = (int *)siu_calloc(m->slots, sizeof(int));
    if (m->index == NULL) {
        siu_free(m);
        return NULL;
    }
    for (size_t i = 0; i < m->slots; i++) {
        m->index[i] = SLOT_EMPTY;
    }
    return m;
}

void map_retain(Map *m) {
    if (m != NULL) {
        m->rc++;
    }
}

void map_release(Map *m) {
    if (m == NULL) {
        return;
    }
    m->rc--;
    if (m->rc > 0) {
        return;
    }
    for (size_t i = 0; i < m->used_e; i++) {
        MEntry *e = &m->entries[i];
        if (e->alive) {
            siu_free(e->key);
            value_release(e->v);
        }
    }
    siu_free(m->entries);
    siu_free(m->index);
    siu_free(m);
}

size_t map_len(const Map *m) {
    return m ? m->len : 0;
}

bool map_get(Map *m, const char *key, Value *out) {
    if (m == NULL || key == NULL) {
        return false;
    }
    size_t tomb;
    int idx = map_probe(m, key, &tomb);
    if (idx < 0) {
        return false;
    }
    value_retain(m->entries[idx].v);
    *out = m->entries[idx].v;
    return true;
}

bool map_set(Map *m, const char *key, Value v) {
    if (m == NULL || key == NULL) {
        value_release(v);
        return false;
    }
    size_t tomb = (size_t)-1;
    int idx = map_probe(m, key, &tomb);
    if (idx >= 0) {
        /* Overwrite: release the old value, take over the new value */
        value_release(m->entries[idx].v);
        m->entries[idx].v = v;
        return true;
    }
    /* New key */
    char *dup = siu_strdup(key);
    if (dup == NULL) {
        value_release(v);
        return false;
    }
    if (m->used_e == m->cap) {
        size_t ncap = m->cap == 0 ? 4 : m->cap * 2;
        if (ncap < m->cap) {
            siu_free(dup);
            value_release(v);
            return false;
        }
        MEntry *ne = (MEntry *)siu_realloc(m->entries, ncap * sizeof(MEntry));
        if (ne == NULL) {
            siu_free(dup);
            value_release(v);
            return false;
        }
        for (size_t i = m->cap; i < ncap; i++) {
            ne[i].key = NULL;
            ne[i].alive = false;
        }
        m->entries = ne;
        m->cap = ncap;
    }
    size_t pos = m->used_e;
    m->entries[pos].key = dup;
    m->entries[pos].v = v;
    m->entries[pos].alive = true;
    m->used_e++;
    m->len++;

    /* Whether rehash is needed (after rebuild the index already includes the new entry, no second insertion) */
    if ((m->used + 1) * 10 >= m->slots * 7) {
        if (!map_rehash(m, m->slots * 2)) {
            m->used_e--;
            m->len--;
            siu_free(m->entries[pos].key);
            value_release(m->entries[pos].v);
            m->entries[pos].alive = false;
            return false;
        }
        return true;
    }

    size_t h;
    if (tomb != (size_t)-1) {
        h = tomb; /* reuse tombstone; used stays unchanged */
    } else {
        h = (size_t)(fnv1a(key) & (m->slots - 1));
        while (m->index[h] != SLOT_EMPTY) {
            h = (h + 1) & (m->slots - 1);
        }
        m->used++;
    }
    m->index[h] = (int)pos;
    return true;
}

bool map_remove(Map *m, const char *key) {
    if (m == NULL || key == NULL) {
        return false;
    }
    size_t tomb;
    int idx = map_probe(m, key, &tomb);
    if (idx < 0) {
        return false;
    }
    MEntry *e = &m->entries[idx];
    value_release(e->v);
    siu_free(e->key);
    e->key = NULL;
    e->alive = false;
    m->len--;
    /* Locate this entry's slot in the index and mark it as a tombstone */
    size_t h = (size_t)(fnv1a(key) & (m->slots - 1));
    while (m->index[h] != idx) {
        h = (h + 1) & (m->slots - 1);
    }
    m->index[h] = SLOT_TOMB;
    return true;
}

const char *map_key_at(const Map *m, size_t index) {
    if (m == NULL) {
        return NULL;
    }
    size_t seen = 0;
    for (size_t i = 0; i < m->used_e; i++) {
        if (!m->entries[i].alive) {
            continue;
        }
        if (seen == index) {
            return m->entries[i].key;
        }
        seen++;
    }
    return NULL;
}

Value *map_val_at(Map *m, size_t index) {
    if (m == NULL) {
        return NULL;
    }
    size_t seen = 0;
    for (size_t i = 0; i < m->used_e; i++) {
        if (!m->entries[i].alive) {
            continue;
        }
        if (seen == index) {
            return &m->entries[i].v;
        }
        seen++;
    }
    return NULL;
}

/* Edit distance (Levenshtein); exit early once maxd is exceeded. */
static size_t edit_dist(const char *a, const char *b, size_t maxd) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la > lb) {
        size_t t = la; la = lb; lb = t;
        const char *ts = a; a = b; b = ts;
    }
    if (lb - la > maxd) {
        return maxd + 1;
    }
    size_t prev[256];
    size_t cur[256];
    if (la + 1 > 256) {
        return maxd + 1;
    }
    for (size_t i = 0; i <= la; i++) {
        prev[i] = i;
    }
    for (size_t j = 1; j <= lb; j++) {
        cur[0] = j;
        size_t rowmin = cur[0];
        for (size_t i = 1; i <= la; i++) {
            size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            size_t del = prev[i] + 1;
            size_t ins = cur[i - 1] + 1;
            size_t sub = prev[i - 1] + cost;
            size_t best = del;
            if (ins < best) best = ins;
            if (sub < best) best = sub;
            cur[i] = best;
            if (best < rowmin) rowmin = best;
        }
        if (rowmin > maxd) {
            return maxd + 1;
        }
        for (size_t i = 0; i <= la; i++) {
            prev[i] = cur[i];
        }
    }
    return prev[la];
}

const char *map_nearest_key(const Map *m, const char *key) {
    if (m == NULL || key == NULL) {
        return NULL;
    }
    const char *best = NULL;
    size_t bestd = 3; /* accept <=2 only */
    for (size_t i = 0; i < m->used_e; i++) {
        if (!m->entries[i].alive) {
            continue;
        }
        size_t d = edit_dist(m->entries[i].key, key, 2);
        if (d < bestd) {
            bestd = d;
            best = m->entries[i].key;
            if (d == 0) {
                break;
            }
        }
    }
    return bestd <= 2 ? best : NULL;
}
