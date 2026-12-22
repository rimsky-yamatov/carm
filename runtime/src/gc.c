/*
 * Memory manager: non-moving mark & sweep with conservative stack scanning.
 *
 * Roots are every word between the current stack pointer and the stack base given to
 * carm_rt_init (registers are spilled with setjmp). A word counts as a root only if it is
 * exactly the address of a live object, so no interior pointers are needed.
 */
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include "carm_rt.h"
#include "carm_value.h"

static void *stack_base;
static carm_hdr **objs;
static size_t nobjs, capobjs;
static size_t bytes_since_gc, gc_threshold = 8u << 20;
static int stress;

static carm_hdr **mark_stack;
static size_t nmark, capmark;

void carm_die(const char *msg) {
    size_t n = 0;
    while (msg[n]) n++;
    rt_write(2, msg, (long)n);
    rt_write(2, "\n", 1);
    rt_exit(1);
    for (;;) {}
}

static void push_mark(carm_hdr *h) {
    if (h->mark) return;
    h->mark = 1;
    if (nmark == capmark) {
        capmark = capmark ? capmark * 2 : 256;
        mark_stack = realloc(mark_stack, capmark * sizeof *mark_stack);
        if (!mark_stack) carm_die("carm: out of memory");
    }
    mark_stack[nmark++] = h;
}

static void mark_value(VALUE v) {
    if (V_IS_HEAP(v)) push_mark(V_PTR(v));
}

static void drain(void) {
    while (nmark) {
        carm_hdr *h = mark_stack[--nmark];
        if (h->type == T_ARRAY) {
            carm_arr *a = (carm_arr *)h;
            for (int64_t i = 0; i < a->len; i++) mark_value(a->p[i]);
        } else if (h->type == T_OBJECT) {
            carm_obj *o = (carm_obj *)h;
            push_mark((carm_hdr *)o->cls);
            for (int64_t i = 0; i < o->n; i++) mark_value(o->vals[i]);
        } else if (h->type == T_CLASS) {
            carm_class *c = (carm_class *)h;
            if (c->super) push_mark((carm_hdr *)c->super);
        } else if (h->type == T_HASH) {
            carm_hash *t = (carm_hash *)h;
            for (int64_t i = 0; i < t->len; i++) {
                mark_value(t->ents[i].key);
                mark_value(t->ents[i].val);
            }
            mark_value(t->def);
        }
    }
}

static void free_obj(carm_hdr *h) {
    if (h->type == T_STRING) free(((carm_str *)h)->p);
    else if (h->type == T_ARRAY) free(((carm_arr *)h)->p);
    else if (h->type == T_HASH) {
        free(((carm_hash *)h)->ents);
        free(((carm_hash *)h)->idx);
    } else if (h->type == T_OBJECT) {
        free(((carm_obj *)h)->ids);
        free(((carm_obj *)h)->vals);
    } else if (h->type == T_CLASS) {
        free(((carm_class *)h)->name);
        free(((carm_class *)h)->methods);
        free(((carm_class *)h)->smethods);
    }
    free(h);
}

static void collect(void) {
    jmp_buf regs;
    setjmp(regs); /* spill callee-saved registers onto the stack */
    volatile char here;
    uintptr_t lo = (uintptr_t)&here, hi = (uintptr_t)stack_base;
    if (lo > hi) { uintptr_t t = lo; lo = hi; hi = t; }
    lo &= ~(uintptr_t)7;

    /* open-addressing set of all live object addresses */
    size_t tcap = 16;
    while (tcap < nobjs * 2) tcap *= 2;
    uintptr_t *tab = calloc(tcap, sizeof *tab);
    if (!tab) carm_die("carm: out of memory");
    for (size_t i = 0; i < nobjs; i++) {
        size_t k = ((uintptr_t)objs[i] >> 4) * 0x9E3779B97F4A7C15ull >> 20 & (tcap - 1);
        while (tab[k]) k = (k + 1) & (tcap - 1);
        tab[k] = (uintptr_t)objs[i];
    }
#define IN_SET(w, out) do { size_t k = ((w) >> 4) * 0x9E3779B97F4A7C15ull >> 20 & (tcap - 1); (out) = 0; \
        while (tab[k]) { if (tab[k] == (w)) { (out) = 1; break; } k = (k + 1) & (tcap - 1); } } while (0)

    for (uintptr_t a = lo; a + sizeof(uintptr_t) <= hi; a += sizeof(uintptr_t)) {
        uintptr_t w = *(volatile uintptr_t *)a;
        if ((w & 7) || w < 0x1000) continue;
        int hit;
        IN_SET(w, hit);
        if (hit) push_mark((carm_hdr *)w);
    }
    {
        uintptr_t *p = (uintptr_t *)&regs;
        for (size_t i = 0; i < sizeof regs / sizeof *p; i++) {
            uintptr_t w = p[i];
            if ((w & 7) || w < 0x1000) continue;
            int hit;
            IN_SET(w, hit);
            if (hit) push_mark((carm_hdr *)w);
        }
    }
    carm_om_roots(mark_value); /* constants (classes and user constants) */
    drain();
    free(tab);

    size_t live = 0;
    for (size_t i = 0; i < nobjs; i++) {
        if (objs[i]->mark) { objs[i]->mark = 0; objs[live++] = objs[i]; }
        else free_obj(objs[i]);
    }
    nobjs = live;
    bytes_since_gc = 0;
    gc_threshold = (live * 64 > (8u << 20)) ? live * 64 : (8u << 20);
}

void carm_om_init(void);

void carm_rt_init(void *base) {
    stack_base = base;
    const char *s = getenv("CARM_GC_STRESS");
    stress = 0;
    if (s != NULL) {
        if (*s != 0) {
            if (*s != '0') stress = 1;
        }
    }
    carm_om_init();
}

void *carm_alloc_obj(int type, size_t size) {
    bytes_since_gc += size + 32;
    if (stress || bytes_since_gc > gc_threshold) collect();
    if (nobjs == capobjs) {
        capobjs = capobjs ? capobjs * 2 : 1024;
        objs = realloc(objs, capobjs * sizeof *objs);
        if (!objs) carm_die("carm: out of memory");
    }
    carm_hdr *h = calloc(1, size);
    if (!h) carm_die("carm: out of memory");
    h->type = (uint8_t)type;
    objs[nobjs++] = h;
    return h;
}
