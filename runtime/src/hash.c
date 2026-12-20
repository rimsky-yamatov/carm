/* Symbols and insertion-ordered hashes. */
#include <stdlib.h>
#include <string.h>

#include "carm_rt.h"
#include "carm_rt_api.h"

/* ---- symbol table ---- */

static char **sym_names;
static int64_t *sym_lens;
static int64_t nsyms, capsyms;
static int64_t *sym_index; /* open addressing: symbol id or -1 */
static int64_t sym_icap;

static uint64_t fnv(const char *p, int64_t len) {
    uint64_t h = 1469598103934665603ull;
    for (int64_t i = 0; i < len; i++) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void sym_rebuild(void) {
    int64_t cap = sym_icap ? sym_icap * 2 : 256;
    free(sym_index);
    sym_index = malloc((size_t)cap * sizeof *sym_index);
    if (!sym_index) carm_die("carm: out of memory");
    sym_icap = cap;
    for (int64_t i = 0; i < cap; i++) sym_index[i] = -1;
    for (int64_t id = 0; id < nsyms; id++) {
        uint64_t k = fnv(sym_names[id], sym_lens[id]) & (uint64_t)(cap - 1);
        while (sym_index[k] >= 0) k = (k + 1) & (uint64_t)(cap - 1);
        sym_index[k] = id;
    }
}

VALUE carm_rt_sym(const char *p, int64_t len) {
    if (nsyms * 2 >= sym_icap) sym_rebuild();
    uint64_t m = (uint64_t)(sym_icap - 1);
    uint64_t k = fnv(p, len) & m;
    while (sym_index[k] >= 0) {
        int64_t id = sym_index[k];
        if (sym_lens[id] == len) {
            if (memcmp(sym_names[id], p, (size_t)len) == 0) return V_MKSYM(id);
        }
        k = (k + 1) & m;
    }
    if (nsyms == capsyms) {
        capsyms = capsyms ? capsyms * 2 : 256;
        sym_names = realloc(sym_names, (size_t)capsyms * sizeof *sym_names);
        sym_lens = realloc(sym_lens, (size_t)capsyms * sizeof *sym_lens);
        if (!sym_names) carm_die("carm: out of memory");
        if (!sym_lens) carm_die("carm: out of memory");
    }
    char *copy = malloc((size_t)len + 1);
    if (!copy) carm_die("carm: out of memory");
    if (len) memcpy(copy, p, (size_t)len);
    copy[len] = 0;
    int64_t id = nsyms++;
    sym_names[id] = copy;
    sym_lens[id] = len;
    sym_index[k] = id;
    return V_MKSYM(id);
}

const char *carm_sym_name(VALUE sym, int64_t *len) {
    int64_t id = V_SYM_ID(sym);
    if (len) *len = sym_lens[id];
    return sym_names[id];
}

/* ---- hashing ---- */

uint64_t carm_val_hash(VALUE v) {
    carm_str *s = carm_str_of(v);
    if (s) return fnv(s->p, s->len) ^ 0x5bd1e995u;
    carm_arr *a = carm_arr_of(v);
    if (a) {
        uint64_t h = 0x9ae16a3b2f90404full;
        for (int64_t i = 0; i < a->len; i++) h = (h ^ carm_val_hash(a->p[i])) * 1099511628211ull;
        return h;
    }
    uint64_t x = (uint64_t)v * 0x9E3779B97F4A7C15ull;
    return x ^ (x >> 29);
}

/* ---- hash table ---- */

static carm_hash *need_hash(VALUE v) {
    carm_hash *h = carm_hash_of(v);
    if (!h) carm_die("TypeError: Hash expected");
    return h;
}

static void rebuild_index(carm_hash *h) {
    int64_t icap = 8;
    while (icap < h->cap * 2) icap *= 2;
    free(h->idx);
    h->idx = malloc((size_t)icap * sizeof *h->idx);
    if (!h->idx) carm_die("carm: out of memory");
    h->icap = icap;
    for (int64_t i = 0; i < icap; i++) h->idx[i] = -1;
    uint64_t m = (uint64_t)(icap - 1);
    for (int64_t e = 0; e < h->len; e++) {
        uint64_t k = h->ents[e].hash & m;
        while (h->idx[k] >= 0) k = (k + 1) & m;
        h->idx[k] = e;
    }
}

VALUE carm_rt_hash_new_default(VALUE def) {
    carm_hash *h = carm_alloc_obj(T_HASH, sizeof *h);
    h->def = def;
    h->cap = 8;
    h->ents = calloc((size_t)h->cap, sizeof *h->ents);
    if (!h->ents) carm_die("carm: out of memory");
    rebuild_index(h);
    return (VALUE)(uintptr_t)h;
}

VALUE carm_rt_hash_new(void) { return carm_rt_hash_new_default(V_NIL); }

static int64_t find_entry(carm_hash *h, VALUE k, uint64_t hv) {
    uint64_t m = (uint64_t)(h->icap - 1);
    uint64_t i = hv & m;
    for (;;) {
        int64_t e = h->idx[i];
        if (e < 0) return -1;
        if (h->ents[e].hash == hv) {
            if (carm_val_eq(h->ents[e].key, k)) return e;
        }
        i = (i + 1) & m;
    }
}

VALUE carm_rt_hash_set(VALUE hv, VALUE k, VALUE v) {
    carm_hash *h = need_hash(hv);
    uint64_t hh = carm_val_hash(k);
    int64_t e = find_entry(h, k, hh);
    if (e >= 0) {
        h->ents[e].val = v;
        return v;
    }
    if (h->len == h->cap) {
        h->cap *= 2;
        h->ents = realloc(h->ents, (size_t)h->cap * sizeof *h->ents);
        if (!h->ents) carm_die("carm: out of memory");
        rebuild_index(h);
    }
    int64_t n = h->len++;
    h->ents[n].key = k;
    h->ents[n].val = v;
    h->ents[n].hash = hh;
    uint64_t m = (uint64_t)(h->icap - 1);
    uint64_t i = hh & m;
    while (h->idx[i] >= 0) i = (i + 1) & m;
    h->idx[i] = n;
    return v;
}

VALUE carm_rt_hash_get(VALUE hv, VALUE k) {
    carm_hash *h = need_hash(hv);
    int64_t e = find_entry(h, k, carm_val_hash(k));
    if (e < 0) return h->def;
    return h->ents[e].val;
}

VALUE carm_rt_hash_has_key(VALUE hv, VALUE k) {
    carm_hash *h = need_hash(hv);
    return V_BOOL(find_entry(h, k, carm_val_hash(k)) >= 0);
}

VALUE carm_rt_hash_delete(VALUE hv, VALUE k) {
    carm_hash *h = need_hash(hv);
    int64_t e = find_entry(h, k, carm_val_hash(k));
    if (e < 0) return V_NIL;
    VALUE old = h->ents[e].val;
    for (int64_t i = e + 1; i < h->len; i++) h->ents[i - 1] = h->ents[i];
    h->len--;
    rebuild_index(h);
    return old;
}

VALUE carm_rt_hash_key_at(VALUE hv, int64_t i) {
    carm_hash *h = need_hash(hv);
    if (i < 0) return V_NIL;
    if (i >= h->len) return V_NIL;
    return h->ents[i].key;
}

VALUE carm_rt_hash_value_at(VALUE hv, int64_t i) {
    carm_hash *h = need_hash(hv);
    if (i < 0) return V_NIL;
    if (i >= h->len) return V_NIL;
    return h->ents[i].val;
}

VALUE carm_rt_hash_pair_at(VALUE hv, int64_t i) {
    VALUE k = carm_rt_hash_key_at(hv, i);
    VALUE v = carm_rt_hash_value_at(hv, i);
    VALUE p = carm_rt_arr_new(2);
    carm_rt_arr_push(p, k);
    carm_rt_arr_push(p, v);
    return p;
}

VALUE carm_rt_keys(VALUE hv) {
    carm_hash *h = need_hash(hv);
    VALUE a = carm_rt_arr_new(h->len);
    for (int64_t i = 0; i < h->len; i++) carm_rt_arr_push(a, h->ents[i].key);
    return a;
}

VALUE carm_rt_values(VALUE hv) {
    carm_hash *h = need_hash(hv);
    VALUE a = carm_rt_arr_new(h->len);
    for (int64_t i = 0; i < h->len; i++) carm_rt_arr_push(a, h->ents[i].val);
    return a;
}

/* ---- generic iteration over arrays and hashes ---- */

int64_t carm_rt_iter_len(VALUE r) {
    carm_hash *h = carm_hash_of(r);
    if (h) return h->len;
    carm_arr *a = carm_arr_of(r);
    if (a) return a->len;
    carm_die("NoMethodError: undefined method 'each' (Array or Hash expected)");
}

VALUE carm_rt_iter_at(VALUE r, int64_t i) {
    if (carm_hash_of(r)) return carm_rt_hash_pair_at(r, i);
    carm_arr *a = carm_arr_of(r);
    if (i >= a->len) return V_NIL;
    return a->p[i];
}

/* block parameter destructuring: |a, b| over an element that is an array */
VALUE carm_rt_splat(VALUE e, int64_t idx) {
    carm_arr *a = carm_arr_of(e);
    if (a) {
        if (idx < a->len) return a->p[idx];
        return V_NIL;
    }
    if (idx == 0) return e;
    return V_NIL;
}

VALUE carm_rt_new_like(VALUE r) {
    if (carm_hash_of(r)) return carm_rt_hash_new();
    return carm_rt_arr_new(0);
}

VALUE carm_rt_collect(VALUE res, VALUE e) {
    if (carm_hash_of(res)) {
        carm_rt_hash_set(res, carm_rt_splat(e, 0), carm_rt_splat(e, 1));
        return res;
    }
    return carm_rt_arr_push(res, e);
}
