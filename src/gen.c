/*
 * Ruby AST (Prism) -> Raicho IR.
 *
 * Milestone 1a: a statically typed subset. Values are Integer (i64), true/false and nil;
 * locals live in stack slots (the backend's mem2reg pass turns them into SSA values).
 * Everything outside the subset is rejected with a located diagnostic.
 *
 * Known gap: Integer is a plain 64-bit value. Overflow aborts the program with an error
 * instead of promoting to a bignum.
 */
#include <stdint.h>
#include <string.h>

#include "buf.h"
#include "gen.h"
#include "prism.h"

typedef enum { TY_UNKNOWN, TY_NIL, TY_INT, TY_BOOL, TY_STR, TY_ARR, TY_ANY } ty_t;

#define HAS_VALUE(t) ((t) == TY_INT || (t) == TY_BOOL || (t) == TY_STR || (t) == TY_ARR || (t) == TY_ANY)
#define IS_REF(t) ((t) == TY_STR || (t) == TY_ARR || (t) == TY_ANY)
#define MAXPARAM 8

typedef struct {
    ty_t ty;
    char name[48]; /* SSA name or immediate; empty for nil */
} val_t;

typedef struct { int kind; /* 0 value, 1 constant true, 2 constant false */ char name[48]; } cond_t;

#define MAXV 1024
#define MAXFN 256
#define MAXLOOP 32

typedef struct { char name[64]; ty_t ty; int scope; } var_t;
/* kind 1: the loop is an iterator whose block must produce a value (map/select/inject): break/next are not supported */
typedef struct { char brk[24], nxt[24]; int brk_used, nxt_used, kind; } loop_t;

#define MAXCHAIN 16
#define MAXINL 4

/* A user-defined method that takes a block is expanded at the call site (so the block can use the caller's
 * variables). While its body is compiled, this describes the call. */
typedef struct {
    const pm_block_node_t *blk;
    const pm_def_node_t *def;
    int chain_n, chain[MAXCHAIN]; /* the caller's variable scopes; the block runs in them */
    int parent;                   /* inline context active at the call (0 = none) */
    char exit[24];
    ty_t ret;
    int ret_set;
} inl_t;

typedef struct {
    char name[64];
    char ir[96]; /* name usable in the IR */
    int nparams;
    const pm_def_node_t *def;
    uint32_t def_start;
} deft_t;

/* One compiled instance of a method for a given tuple of argument types. */
typedef struct fn {
    char name[64];
    char ir[160];
    deft_t *tmpl;
    ty_t argty[MAXPARAM];
    int nparams;
    const pm_def_node_t *def;
    int state; /* 0 pending, 1 compiling, 2 done */
    ty_t ret;
    int ret_assumed;
    int ret_widen; /* the results are dynamic values (the returned types differ) */
    int is_main;
    buf_t body;
    var_t vars[MAXV];
    unsigned char defd[MAXV];
    int nvars, dead, ntmp, nlbl;
    loop_t loops[MAXLOOP];
    int nloops;
    char widen[16][64]; /* variables that must be dynamic values (their type changes) */
    int nwiden;
    int chain[MAXCHAIN], nchain, nscope; /* visible variable scopes (innermost last) */
    inl_t inl[MAXINL];
    int ninl, cur_inl; /* cur_inl: 1 + index of the inline context whose method body is being compiled, 0 if none */
    int loop_floor;    /* break/next may only target loops above this index */
} fn_t;

typedef struct {
    const pm_parser_t *parser;
    const uint8_t *src;
    const char *path;
    deft_t *defs[MAXFN];
    int ndefs;
    fn_t *fns[MAXFN];
    int nfns;
    int needs_rt;
    int restart; /* the current function must be compiled again with wider variable types */
    const pm_def_node_t *ret_any_defs[16]; /* inlined methods whose results are dynamic values */
    int n_ret_any;
    fn_t *cur;
    buf_t funcs; /* finished function definitions */
    buf_t data;  /* string globals */
    int nstr;
    int failed;
} gen_t;

static val_t nil_val(void) { val_t v = { TY_NIL, "" }; return v; }

static val_t mkval(ty_t ty, const char *fmt, ...) {
    val_t v = { ty, "" };
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v.name, sizeof v.name, fmt, ap);
    va_end(ap);
    return v;
}

static void E(gen_t *g, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&g->cur->body, fmt, ap);
    va_end(ap);
}

static int tmp(gen_t *g) { return g->cur->ntmp++; }
static int lbl(gen_t *g) { return g->cur->nlbl++; }

static uint32_t line_of(const gen_t *g, uint32_t off) {
    return (uint32_t)pm_line_offset_list_line_column(pm_parser_line_offsets(g->parser), off, 1).line;
}

static val_t unsupported(gen_t *g, const pm_node_t *n, const char *what) {
    if (!g->failed)
        fprintf(stderr, "%s:%u: carm: unsupported %s (%s)\n", g->path, line_of(g, n->location.start), what, pm_node_type(n->type));
    g->failed = 1;
    return nil_val();
}

static val_t fail_at(gen_t *g, const pm_node_t *n, const char *msg) {
    if (!g->failed) fprintf(stderr, "%s:%u: carm: %s\n", g->path, line_of(g, n->location.start), msg);
    g->failed = 1;
    return nil_val();
}

static void text_of(const gen_t *g, pm_location_t loc, char *out, size_t cap) {
    size_t n = loc.length < cap - 1 ? loc.length : cap - 1;
    memcpy(out, g->src + loc.start, n);
    out[n] = 0;
}

/* ---------- value helpers ---------- */

/* Operand of type i64 for an Integer, true/false (as 0/1) or nil (0). */
static void as_i64(gen_t *g, val_t v, char *out, size_t cap) {
    if (v.ty == TY_BOOL) {
        int t = tmp(g);
        E(g, "  %%t%d = zext.i64 %s\n", t, v.name);
        snprintf(out, cap, "%%t%d", t);
    } else if (v.ty == TY_INT || IS_REF(v.ty)) {
        snprintf(out, cap, "%s", v.name);
    } else {
        snprintf(out, cap, "0");
    }
}

static void use_rt(gen_t *g) { g->needs_rt = 1; }

/* Call a runtime function; returns the SSA name of the i64 result. */
static val_t rt_call(gen_t *g, ty_t ty, const char *fn, const char *args) {
    use_rt(g);
    int t = tmp(g);
    E(g, "  %%t%d = call @%s(%s)\n", t, fn, args);
    return mkval(ty, "%%t%d", t);
}

/* A VALUE (tagged i64) for any statically typed value. */
static void to_any(gen_t *g, val_t v, char *out, size_t cap) {
    if (v.ty == TY_INT) {
        val_t b = rt_call(g, TY_ANY, "carm_rt_box", v.name);
        snprintf(out, cap, "%s", b.name);
    } else if (v.ty == TY_BOOL) {
        int z = tmp(g), t = tmp(g);
        E(g, "  %%t%d = zext.i64 %s\n  %%t%d = shl.i64 %%t%d, 4\n", z, v.name, t, z);
        snprintf(out, cap, "%%t%d", t);
    } else if (IS_REF(v.ty)) {
        snprintf(out, cap, "%s", v.name);
    } else {
        snprintf(out, cap, "8");
    }
}

static val_t bool_const(gen_t *g, int value) {
    int t = tmp(g);
    E(g, "  %%t%d = %s.i64 0, 0\n", t, value ? "eq" : "ne");
    return mkval(TY_BOOL, "%%t%d", t);
}

static cond_t to_cond(gen_t *g, val_t v) {
    cond_t c = { 0, "" };
    if (v.ty == TY_BOOL) snprintf(c.name, sizeof c.name, "%s", v.name);
    else if (v.ty == TY_INT || v.ty == TY_STR || v.ty == TY_ARR) c.kind = 1; /* always truthy */
    else if (v.ty == TY_ANY) {
        int a = tmp(g), b = tmp(g), r = tmp(g);
        E(g, "  %%t%d = ne.i64 %s, 0\n  %%t%d = ne.i64 %s, 8\n  %%t%d = and.i8 %%t%d, %%t%d\n", a, v.name, b, v.name, r, a, b);
        snprintf(c.name, sizeof c.name, "%%t%d", r);
    } else c.kind = 2; /* nil is falsy */
    return c;
}

static void branch(gen_t *g, cond_t c, const char *lt, const char *lf) {
    if (c.kind == 1) E(g, "  br %s()\n", lt);
    else if (c.kind == 2) E(g, "  br %s()\n", lf);
    else E(g, "  brif %s, %s(), %s()\n", c.name, lt, lf);
}

/* ---------- locals ---------- */

static int in_chain(const fn_t *f, int scope) {
    for (int i = 0; i < f->nchain; i++) if (f->chain[i] == scope) return 1;
    return 0;
}

static int var_find(fn_t *f, const char *name) {
    for (int i = f->nvars - 1; i >= 0; i--)
        if (in_chain(f, f->vars[i].scope) && strcmp(f->vars[i].name, name) == 0) return i;
    return -1;
}

/* resets the per-compilation state of a function (used when it is compiled again) */
static void fn_reset(fn_t *f) {
    f->nvars = f->dead = f->ntmp = f->nlbl = f->nloops = 0;
    f->chain[0] = 0;
    f->nchain = 1;
    f->nscope = 0;
    f->ninl = f->cur_inl = f->loop_floor = 0;
    memset(f->defd, 0, sizeof f->defd);
}

static int var_add(fn_t *f, const char *name, ty_t ty) {
    if (f->nvars >= MAXV) return -1;
    snprintf(f->vars[f->nvars].name, sizeof f->vars[0].name, "%s", name);
    f->vars[f->nvars].ty = ty;
    f->vars[f->nvars].scope = f->chain[f->nchain - 1];
    f->defd[f->nvars] = 0;
    return f->nvars++;
}

static void store_var(gen_t *g, int slot, val_t v) {
    char op[48];
    as_i64(g, v, op, sizeof op);
    int p = tmp(g);
    E(g, "  %%t%d = slotaddr %d\n  store.i64 %%t%d, %s\n", p, slot, p, op);
}

static val_t load_var(gen_t *g, int slot, ty_t ty) {
    int p = tmp(g), v = tmp(g);
    E(g, "  %%t%d = slotaddr %d\n  %%t%d = load.i64 %%t%d\n", p, slot, v, p);
    if (ty == TY_BOOL) {
        int b = tmp(g);
        E(g, "  %%t%d = ne.i64 %%t%d, 0\n", b, v);
        return mkval(TY_BOOL, "%%t%d", b);
    }
    return mkval(ty, "%%t%d", v);
}

/* ---------- functions ---------- */

static deft_t *def_find(gen_t *g, const char *name) {
    for (int i = 0; i < g->ndefs; i++)
        if (strcmp(g->defs[i]->name, name) == 0) return g->defs[i];
    return NULL;
}

static val_t gen_expr(gen_t *g, const pm_node_t *n, int want);
static val_t gen_stmts(gen_t *g, const pm_statements_node_t *st, int want);
static void compile_fn(gen_t *g, fn_t *f);

static val_t arith(gen_t *g, const char *fnname, val_t a, val_t b) {
    int t = tmp(g);
    E(g, "  %%t%d = call @%s(%s, %s)\n", t, fnname, a.name, b.name);
    return mkval(TY_INT, "%%t%d", t);
}

static val_t compare(gen_t *g, const char *op, val_t a, val_t b, int swap) {
    int t = tmp(g);
    E(g, "  %%t%d = %s.i64 %s, %s\n", t, op, swap ? b.name : a.name, swap ? a.name : b.name);
    return mkval(TY_BOOL, "%%t%d", t);
}

static void snapshot(const fn_t *f, unsigned char *out) { memcpy(out, f->defd, sizeof f->defd); }

/* Condition of if/while: literal true/false/nil are folded so dead branches are never emitted. */
static cond_t gen_condition(gen_t *g, const pm_node_t *pred) {
    cond_t c = { 0, "" };
    if (pred->type == PM_TRUE_NODE) { c.kind = 1; return c; }
    if (pred->type == PM_FALSE_NODE || pred->type == PM_NIL_NODE) { c.kind = 2; return c; }
    if (pred->type == PM_CALL_NODE) {
        /* block_given? is known at compile time: the dead branch is never compiled */
        const pm_call_node_t *cn = (const pm_call_node_t *)pred;
        if (!cn->receiver && !cn->arguments && cn->message_loc.length == 12 && memcmp(g->src + cn->message_loc.start, "block_given?", 12) == 0) {
            c.kind = (g->cur->cur_inl > 0 && g->cur->inl[g->cur->cur_inl - 1].blk) ? 1 : 2;
            return c;
        }
    }
    return to_cond(g, gen_expr(g, pred, 1));
}

static int is_widened(const fn_t *f, const char *name) {
    for (int i = 0; i < f->nwiden; i++) if (strcmp(f->widen[i], name) == 0) return 1;
    return 0;
}

static val_t gen_arm(gen_t *g, const pm_node_t *arm, int want) {
    if (!arm) return nil_val();
    if (arm->type == PM_ELSE_NODE) return gen_stmts(g, ((const pm_else_node_t *)arm)->statements, want);
    if (arm->type == PM_STATEMENTS_NODE) return gen_stmts(g, (const pm_statements_node_t *)arm, want);
    return gen_expr(g, arm, want);
}

static val_t gen_if(gen_t *g, const pm_node_t *pred, const pm_node_t *then_arm, const pm_node_t *else_arm, int want) {
    fn_t *f = g->cur;
    cond_t c = gen_condition(g, pred);
    if (g->failed) return nil_val();
    if (c.kind == 1) return gen_arm(g, then_arm, want);
    if (c.kind == 2) return gen_arm(g, else_arm, want);

    int id = lbl(g);
    char lt[24], le[24], lj[24];
    snprintf(lt, sizeof lt, "Lt%d", id);
    snprintf(le, sizeof le, "Le%d", id);
    snprintf(lj, sizeof lj, "Lj%d", id);
    branch(g, c, lt, le);

    unsigned char d0[MAXV], d1[MAXV], d2[MAXV];
    snapshot(f, d0);
    ty_t joined = TY_UNKNOWN;
    int tdead, edead;

    E(g, "%s():\n", lt);
    val_t tv = gen_arm(g, then_arm, want);
    tdead = f->dead;
    snapshot(f, d1);
    if (!tdead) {
        if (want && HAS_VALUE(tv.ty)) {
            char op[48];
            as_i64(g, tv, op, sizeof op);
            E(g, "  br %s(%s)\n", lj, op);
        } else {
            E(g, "  br %s()\n", lj);
        }
        joined = tv.ty;
    }

    memcpy(f->defd, d0, sizeof d0);
    f->dead = 0;
    E(g, "%s():\n", le);
    val_t ev = gen_arm(g, else_arm, want);
    edead = f->dead;
    snapshot(f, d2);
    if (!edead) {
        if (want && joined != TY_UNKNOWN && joined != ev.ty) return fail_at(g, pred, "branches of if have different types (unsupported)");
        if (want && HAS_VALUE(ev.ty)) {
            char op[48];
            as_i64(g, ev, op, sizeof op);
            E(g, "  br %s(%s)\n", lj, op);
        } else {
            E(g, "  br %s()\n", lj);
        }
        joined = ev.ty;
    }

    if (tdead && edead) { f->dead = 1; return nil_val(); }
    f->dead = 0;
    if (tdead) memcpy(f->defd, d2, sizeof d2);
    else if (edead) memcpy(f->defd, d1, sizeof d1);
    else for (int i = 0; i < MAXV; i++) f->defd[i] = d1[i] && d2[i];

    if (want && HAS_VALUE(joined)) {
        int r = tmp(g);
        E(g, "%s(%%t%d: i64):\n", lj, r);
        if (joined == TY_BOOL) {
            int b = tmp(g);
            E(g, "  %%t%d = ne.i64 %%t%d, 0\n", b, r);
            return mkval(TY_BOOL, "%%t%d", b);
        }
        int cp = tmp(g);
        E(g, "  %%t%d = add.i64 %%t%d, 0\n", cp, r);
        return mkval(joined, "%%t%d", cp);
    }
    E(g, "%s():\n", lj);
    return nil_val();
}

static val_t gen_while(gen_t *g, const pm_node_t *pred, const pm_statements_node_t *body, int until) {
    fn_t *f = g->cur;
    if (f->nloops >= MAXLOOP) return fail_at(g, pred, "loops nested too deeply");
    int id = lbl(g);
    char lc[24], lb[24], lx[24];
    snprintf(lc, sizeof lc, "Lc%d", id);
    snprintf(lb, sizeof lb, "Lb%d", id);
    snprintf(lx, sizeof lx, "Lx%d", id);

    E(g, "  br %s()\n%s():\n", lc, lc);
    cond_t c = gen_condition(g, pred);
    if (g->failed) return nil_val();
    if (until) { if (c.kind == 1) c.kind = 2; else if (c.kind == 2) c.kind = 1; else {
        int t = tmp(g);
        E(g, "  %%t%d = eq.i8 %s, 0\n", t, c.name);
        snprintf(c.name, sizeof c.name, "%%t%d", t);
    } }
    if (c.kind == 2) { E(g, "  br %s()\n%s():\n", lx, lx); return nil_val(); }

    int exit_used = (c.kind == 0);
    branch(g, c, lb, lx);
    unsigned char d0[MAXV];
    snapshot(f, d0);
    E(g, "%s():\n", lb);
    loop_t *lp = &f->loops[f->nloops++];
    snprintf(lp->brk, sizeof lp->brk, "%s", lx);
    snprintf(lp->nxt, sizeof lp->nxt, "%s", lc);
    lp->brk_used = 0;
    gen_stmts(g, body, 0);
    f->nloops--;
    if (!f->dead) E(g, "  br %s()\n", lc);
    memcpy(f->defd, d0, sizeof d0);
    f->dead = 0;
    if (!exit_used && !lp->brk_used) { f->dead = 1; return nil_val(); }
    E(g, "%s():\n", lx);
    return nil_val();
}

static val_t gen_logic(gen_t *g, const pm_node_t *left, const pm_node_t *right, int is_and) {
    fn_t *f = g->cur;
    val_t l = gen_expr(g, left, 1);
    if (g->failed || f->dead) return nil_val();
    if (l.ty == TY_INT || l.ty == TY_STR || l.ty == TY_ARR) {
        if (is_and) return gen_expr(g, right, 1);
        return l;
    }
    if (l.ty == TY_NIL) {
        if (is_and) return nil_val();
        return gen_expr(g, right, 1);
    }
    if (l.ty != TY_BOOL) return fail_at(g, left, "&& / || on a dynamic value (unsupported)");
    int id = lbl(g);
    char lr[24], lj[24];
    snprintf(lr, sizeof lr, "Lr%d", id);
    snprintf(lj, sizeof lj, "Lj%d", id);
    char lz[48];
    as_i64(g, l, lz, sizeof lz);
    if (is_and) E(g, "  brif %s, %s(), %s(%s)\n", l.name, lr, lj, lz);
    else E(g, "  brif %s, %s(%s), %s()\n", l.name, lj, lz, lr);
    unsigned char d0[MAXV];
    snapshot(f, d0);
    E(g, "%s():\n", lr);
    val_t r = gen_expr(g, right, 1);
    if (g->failed) return nil_val();
    if (r.ty != TY_BOOL) return fail_at(g, right, "right side of && / || must be a boolean here (unsupported)");
    char rz[48];
    as_i64(g, r, rz, sizeof rz);
    E(g, "  br %s(%s)\n", lj, rz);
    memcpy(f->defd, d0, sizeof d0);
    int res = tmp(g), b = tmp(g);
    E(g, "%s(%%t%d: i64):\n  %%t%d = ne.i64 %%t%d, 0\n", lj, res, b, res);
    return mkval(TY_BOOL, "%%t%d", b);
}

/* a dynamic value for any value, nil included */
static val_t box_val(gen_t *g, val_t v) {
    if (v.ty == TY_ANY) return v;
    char op[48];
    to_any(g, v, op, sizeof op);
    return mkval(TY_ANY, "%s", op);
}

static int def_ret_any(const gen_t *g, const pm_def_node_t *d) {
    for (int i = 0; i < g->n_ret_any; i++) if (g->ret_any_defs[i] == d) return 1;
    return 0;
}

static void unify_ret(gen_t *g, fn_t *f, const pm_node_t *at, ty_t ty) {
    if (f->ret == TY_UNKNOWN) {
        ty_t assumed = f->ret_widen ? TY_ANY : TY_INT;
        if (f->ret_assumed && ty != assumed) {
            if (f->ret_widen) { fail_at(g, at, "cannot infer the result type of this recursive method"); return; }
            f->ret_widen = 1;
            g->restart = 1;
            g->failed = 1;
            return;
        }
        f->ret = ty;
    } else if (f->ret != ty) {
        if (f->ret_widen) { fail_at(g, at, "method returns values of different types (unsupported)"); return; }
        f->ret_widen = 1; /* compile again with every result as a dynamic value */
        g->restart = 1;
        g->failed = 1;
    }
}

static char ty_code(ty_t t) {
    switch (t) { case TY_INT: return 'i'; case TY_BOOL: return 'b'; case TY_STR: return 's'; case TY_ARR: return 'a'; case TY_ANY: return 'y'; default: return 'n'; }
}

/* Finds or compiles the instance of a method for these argument types. */
static fn_t *instance_get(gen_t *g, deft_t *t, const ty_t *argty) {
    for (int i = 0; i < g->nfns; i++) {
        fn_t *f = g->fns[i];
        if (f->tmpl != t) continue;
        int same = 1;
        for (int k = 0; k < t->nparams; k++) if (f->argty[k] != argty[k]) same = 0;
        if (same) return f;
    }
    if (g->nfns >= MAXFN) { fprintf(stderr, "%s: carm: too many method instances\n", g->path); g->failed = 1; return NULL; }
    fn_t *f = calloc(1, sizeof *f);
    if (!f) { fprintf(stderr, "carm: out of memory\n"); exit(1); }
    snprintf(f->name, sizeof f->name, "%s", t->name);
    f->tmpl = t;
    f->nchain = 1;
    f->def = t->def;
    f->nparams = t->nparams;
    size_t n = (size_t)snprintf(f->ir, sizeof f->ir, "%s__", t->ir);
    for (int k = 0; k < t->nparams; k++) { f->argty[k] = argty[k]; if (n + 1 < sizeof f->ir) { f->ir[n++] = ty_code(argty[k]); f->ir[n] = 0; } }
    g->fns[g->nfns++] = f;
    compile_fn(g, f);
    return f;
}

static val_t gen_call_user(gen_t *g, const pm_call_node_t *c, const pm_node_t *n, const char *name) {
    deft_t *t = def_find(g, name);
    if (!t) {
        char msg[160];
        snprintf(msg, sizeof msg, "undefined method '%s' (NoMethodError)", name);
        return fail_at(g, n, msg);
    }
    if (g->cur->is_main && n->location.start < t->def_start) {
        char msg[160];
        snprintf(msg, sizeof msg, "method '%s' is called before it is defined (NoMethodError)", name);
        return fail_at(g, n, msg);
    }
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;
    if ((int)argc != t->nparams) {
        char msg[160];
        snprintf(msg, sizeof msg, "wrong number of arguments for '%s' (given %u, expected %d)", name, argc, t->nparams);
        return fail_at(g, n, msg);
    }
    ty_t argty[MAXPARAM] = { 0 };
    buf_t args = {0};
    for (uint32_t i = 0; i < argc; i++) {
        val_t a = gen_expr(g, c->arguments->arguments.nodes[i], 1);
        if (g->failed) { free(args.p); return nil_val(); }
        if (!HAS_VALUE(a.ty)) { free(args.p); return fail_at(g, c->arguments->arguments.nodes[i], "nil cannot be passed as a method argument yet (unsupported)"); }
        char op[48];
        as_i64(g, a, op, sizeof op);
        argty[i] = a.ty;
        buf_printf(&args, "%s%s", i ? ", " : "", op);
    }
    fn_t *callee = instance_get(g, t, argty);
    if (g->failed || !callee) { free(args.p); return nil_val(); }
    if (callee->state == 1 && callee->ret == TY_UNKNOWN) callee->ret_assumed = 1;
    int tv = tmp(g);
    E(g, "  %%t%d = call @m_%s(%s)\n", tv, callee->ir, args.p ? args.p : "");
    free(args.p);
    ty_t rt = callee->ret == TY_UNKNOWN ? (callee->ret_widen ? TY_ANY : TY_INT) : callee->ret;
    if (rt == TY_BOOL) {
        int b = tmp(g);
        E(g, "  %%t%d = ne.i64 %%t%d, 0\n", b, tv);
        return mkval(TY_BOOL, "%%t%d", b);
    }
    if (rt == TY_NIL) return nil_val();
    return mkval(rt, "%%t%d", tv);
}

/* Defines a read-only global with the given bytes; returns its index, or -1 for no bytes. */
static int str_global(gen_t *g, const uint8_t *s, size_t len, int add_nl) {
    size_t total = len + (add_nl ? 1 : 0);
    if (total == 0) return -1;
    int id = g->nstr++;
    buf_printf(&g->data, "global @s%d: [%zu x i8] const align=1 = bytes(\"", id, total);
    for (size_t i = 0; i < len; i++) buf_printf(&g->data, "%02x", s[i]);
    if (add_nl) buf_printf(&g->data, "0a");
    buf_printf(&g->data, "\")\n");
    return id;
}

static void emit_string(gen_t *g, const uint8_t *s, size_t len, int add_nl) {
    int id = str_global(g, s, len, add_nl);
    if (id < 0) return;
    size_t total = len + (add_nl ? 1 : 0);
    int t = tmp(g), u = tmp(g);
    E(g, "  %%t%d = globaladdr @s%d\n  %%t%d = call @rt_write(1, %%t%d, %zu)\n", t, id, u, t, total);
}

/* A new String object holding the given bytes. */
static val_t str_value(gen_t *g, const uint8_t *s, size_t len) {
    int id = str_global(g, s, len, 0);
    int p = tmp(g);
    if (id >= 0) E(g, "  %%t%d = globaladdr @s%d\n", p, id);
    else E(g, "  %%t%d = globaladdr @nl\n", p);
    char args[96];
    snprintf(args, sizeof args, "%%t%d, %zu", p, len);
    return rt_call(g, TY_STR, "carm_rt_str_new", args);
}

static val_t gen_print(gen_t *g, const pm_call_node_t *c, int newline) {
    const pm_arguments_node_t *args = c->arguments;
    if (!args || args->arguments.size == 0) {
        if (newline) E(g, "  %%t%d = call @print_nl()\n", tmp(g));
        return nil_val();
    }
    for (uint32_t i = 0; i < args->arguments.size && !g->failed; i++) {
        const pm_node_t *a = args->arguments.nodes[i];
        if (a->type == PM_STRING_NODE) {
            const pm_string_node_t *s = (const pm_string_node_t *)a;
            const uint8_t *bytes = pm_string_source(&s->unescaped);
            size_t len = pm_string_length(&s->unescaped);
            int nl = newline && !(len > 0 && bytes[len - 1] == '\n');
            emit_string(g, bytes, len, nl);
            if (newline && len == 0) E(g, "  %%t%d = call @print_nl()\n", tmp(g));
            continue;
        }
        val_t v = gen_expr(g, a, 1);
        if (g->failed) break;
        if (v.ty == TY_INT) {
            E(g, "  %%t%d = call @print_i64(%s)\n", tmp(g), v.name);
            if (newline) E(g, "  %%t%d = call @print_nl()\n", tmp(g));
            continue;
        }
        char op[48];
        to_any(g, v, op, sizeof op);
        rt_call(g, TY_NIL, newline ? "carm_rt_puts" : "carm_rt_print", op);
    }
    return nil_val();
}

/* ---------- blocks ----------
 * Blocks are expanded in place: an iterator such as each / map / times becomes a loop in the enclosing
 * function and the block body runs inside it, so the block sees (and can change) the surrounding variables
 * exactly like a closure would. A user method that yields is expanded at the call site the same way. */

static val_t fail_msg(gen_t *g, const char *msg) {
    if (!g->failed) fprintf(stderr, "%s: carm: %s\n", g->path, msg);
    g->failed = 1;
    return nil_val();
}

static void scope_enter(gen_t *g) {
    fn_t *f = g->cur;
    if (f->nchain >= MAXCHAIN) { fail_msg(g, "blocks nested too deeply (unsupported)"); return; }
    f->chain[f->nchain++] = ++f->nscope;
}

static const pm_range_node_t *as_range(const pm_node_t *n) {
    if (n->type == PM_RANGE_NODE) return (const pm_range_node_t *)n;
    if (n->type == PM_PARENTHESES_NODE) {
        const pm_node_t *b = ((const pm_parentheses_node_t *)n)->body;
        if (b && b->type == PM_STATEMENTS_NODE) {
            const pm_statements_node_t *st = (const pm_statements_node_t *)b;
            if (st->body.size == 1) return as_range(st->body.nodes[0]);
        }
    }
    return NULL;
}

/* new variable in the innermost scope (shadows an outer one of the same name) */
static int bind_var(gen_t *g, const char *name, val_t v) {
    fn_t *f = g->cur;
    int widened = is_widened(f, name);
    int slot = var_add(f, name, widened ? TY_ANY : v.ty);
    if (slot < 0) { fail_msg(g, "too many local variables"); return -1; }
    if (widened && v.ty != TY_ANY) {
        char op[48];
        to_any(g, v, op, sizeof op);
        v = mkval(TY_ANY, "%s", op);
    }
    store_var(g, slot, v);
    f->defd[slot] = 1;
    return slot;
}

/* assignment to an existing variable whose type may have to be widened */
static void assign_typed(gen_t *g, const pm_node_t *at, int slot, const char *name, val_t v) {
    fn_t *f = g->cur;
    ty_t vt = f->vars[slot].ty;
    if (vt != v.ty) {
        if (vt == TY_ANY) {
            char op[48];
            to_any(g, v, op, sizeof op);
            v = mkval(TY_ANY, "%s", op);
        } else if (f->nwiden < 16) {
            snprintf(f->widen[f->nwiden++], sizeof f->widen[0], "%s", name);
            g->restart = 1;
            g->failed = 1;
            return;
        } else {
            fail_at(g, at, "variable changes type (unsupported)");
            return;
        }
    }
    store_var(g, slot, v);
    f->defd[slot] = 1;
}

static int blk_params(gen_t *g, const pm_block_node_t *blk, char names[][64], int max) {
    if (!blk->parameters) return 0;
    if (blk->parameters->type != PM_BLOCK_PARAMETERS_NODE) { unsupported(g, blk->parameters, "block parameters (numbered parameters / it)"); return -1; }
    const pm_parameters_node_t *ps = ((const pm_block_parameters_node_t *)blk->parameters)->parameters;
    if (!ps) return 0;
    if (ps->optionals.size || ps->rest || ps->posts.size || ps->keywords.size || ps->keyword_rest || ps->block) { unsupported(g, (const pm_node_t *)ps, "block parameter kind (only plain parameters)"); return -1; }
    if ((int)ps->requireds.size > max) { unsupported(g, (const pm_node_t *)ps, "too many block parameters"); return -1; }
    for (uint32_t k = 0; k < ps->requireds.size; k++) {
        const pm_node_t *p = ps->requireds.nodes[k];
        if (p->type != PM_REQUIRED_PARAMETER_NODE) { unsupported(g, p, "destructuring block parameter"); return -1; }
        text_of(g, p->location, names[k], 64);
    }
    return (int)ps->requireds.size;
}

/* Compiles a block body in a new scope with its parameters bound to args. */
static val_t run_block(gen_t *g, const pm_block_node_t *blk, const val_t *args, int nargs, int want) {
    fn_t *f = g->cur;
    char names[4][64];
    int np = blk_params(g, blk, names, 4);
    if (np < 0 || g->failed) return nil_val();
    if (np > nargs) return fail_at(g, (const pm_node_t *)blk, "the block takes more parameters than are given to it (unsupported)");
    int chain_before = f->nchain;
    scope_enter(g);
    if (g->failed) return nil_val();
    for (int i = 0; i < np && !g->failed; i++) bind_var(g, names[i], args[i]);
    val_t v = nil_val();
    if (!g->failed && blk->body) {
        if (blk->body->type == PM_BEGIN_NODE) unsupported(g, blk->body, "begin/rescue in a block");
        else v = gen_arm(g, blk->body, want);
    }
    f->nchain = chain_before;
    return v;
}

enum { IT_EACH, IT_EACH_IDX, IT_MAP, IT_SELECT, IT_REJECT, IT_INJECT };

typedef struct {
    int is_arr;    /* array: index loop over carm_rt_index; otherwise counted integers */
    val_t recv;    /* the array, or the receiver integer */
    val_t lo, count;
    int down;
    int range_lit; /* receiver was a range literal (there is no value to return) */
} src_t;

static val_t gen_iter(gen_t *g, const pm_node_t *at, const pm_block_node_t *blk, int kind, const src_t *src, const pm_node_t *init_node) {
    fn_t *f = g->cur;
    if (f->nloops >= MAXLOOP) return fail_at(g, at, "loops nested too deeply");
    int id = lbl(g);
    char lc[24], lb[24], li[24], lx[24], lp[24];
    snprintf(lc, sizeof lc, "Ic%d", id);
    snprintf(lb, sizeof lb, "Ib%d", id);
    snprintf(li, sizeof li, "Ii%d", id);
    snprintf(lx, sizeof lx, "Ix%d", id);
    snprintf(lp, sizeof lp, "Ip%d", id);

    val_t res = nil_val();
    int acc_slot = -1;
    char accname[32];
    if (kind == IT_MAP || kind == IT_SELECT || kind == IT_REJECT) res = rt_call(g, TY_ARR, "carm_rt_arr_new", "0");
    if (kind == IT_INJECT) {
        val_t init = gen_expr(g, init_node, 1);
        if (g->failed) return init;
        if (!HAS_VALUE(init.ty)) return fail_at(g, init_node, "the initial value of inject must not be nil (unsupported)");
        snprintf(accname, sizeof accname, ".acc%d", id);
        acc_slot = bind_var(g, accname, init);
    }
    char cname[32];
    snprintf(cname, sizeof cname, ".i%d", id);
    int cslot = bind_var(g, cname, mkval(TY_INT, "0"));
    if (g->failed) return nil_val();

    E(g, "  br %s()\n%s():\n", lc, lc);
    val_t i = load_var(g, cslot, TY_INT);
    int cm = tmp(g);
    if (src->is_arr) {
        val_t len = rt_call(g, TY_INT, "carm_rt_len", src->recv.name);
        E(g, "  %%t%d = slt.i64 %s, %s\n", cm, i.name, len.name);
    } else {
        E(g, "  %%t%d = slt.i64 %s, %s\n", cm, i.name, src->count.name);
    }
    E(g, "  brif %%t%d, %s(), %s()\n%s():\n", cm, lb, lx, lb);

    val_t elem;
    if (src->is_arr) {
        int s1 = tmp(g), s2 = tmp(g);
        E(g, "  %%t%d = shl.i64 %s, 1\n  %%t%d = or.i64 %%t%d, 1\n", s1, i.name, s2, s1);
        char args[110];
        snprintf(args, sizeof args, "%s, %%t%d", src->recv.name, s2);
        elem = rt_call(g, TY_ANY, "carm_rt_index", args);
    } else {
        int t = tmp(g);
        E(g, "  %%t%d = %s.i64 %s, %s\n", t, src->down ? "sub" : "add", src->lo.name, i.name);
        elem = mkval(TY_INT, "%%t%d", t);
    }

    val_t bargs[2];
    int nb = 1;
    bargs[0] = elem;
    if (kind == IT_EACH_IDX) { bargs[1] = i; nb = 2; }
    if (kind == IT_INJECT) {
        bargs[0] = load_var(g, acc_slot, f->vars[acc_slot].ty);
        bargs[1] = elem;
        nb = 2;
    }

    unsigned char d0[MAXV];
    snapshot(f, d0);
    loop_t *lpp = &f->loops[f->nloops++];
    snprintf(lpp->brk, sizeof lpp->brk, "%s", lx);
    snprintf(lpp->nxt, sizeof lpp->nxt, "%s", li);
    lpp->brk_used = lpp->nxt_used = 0;
    lpp->kind = kind >= IT_MAP ? 1 : 0;
    int floor_saved = f->loop_floor;
    val_t v = run_block(g, blk, bargs, nb, kind >= IT_MAP);
    f->loop_floor = floor_saved;
    f->nloops--;
    int nxt_used = lpp->nxt_used;
    if (g->failed) return nil_val();

    int reach_li = 0;
    if (!f->dead) {
        reach_li = 1;
        if (kind == IT_MAP) {
            char op[48], args[110];
            to_any(g, v, op, sizeof op);
            snprintf(args, sizeof args, "%s, %s", res.name, op);
            rt_call(g, TY_ARR, "carm_rt_arr_push", args);
            E(g, "  br %s()\n", li);
        } else if (kind == IT_SELECT || kind == IT_REJECT) {
            cond_t c = to_cond(g, v);
            int sel = kind == IT_SELECT;
            int always = (sel && c.kind == 1) || (!sel && c.kind == 2);
            int never = (sel && c.kind == 2) || (!sel && c.kind == 1);
            if (never) {
                E(g, "  br %s()\n", li);
            } else {
                if (!always) {
                    if (sel) branch(g, c, lp, li); else branch(g, c, li, lp);
                    E(g, "%s():\n", lp);
                }
                char op[48], args[110];
                to_any(g, elem, op, sizeof op);
                snprintf(args, sizeof args, "%s, %s", res.name, op);
                rt_call(g, TY_ARR, "carm_rt_arr_push", args);
                E(g, "  br %s()\n", li);
            }
        } else if (kind == IT_INJECT) {
            if (!HAS_VALUE(v.ty)) return fail_at(g, at, "the block of inject must return a value (unsupported)");
            assign_typed(g, at, acc_slot, accname, v);
            if (g->failed) return nil_val();
            E(g, "  br %s()\n", li);
        } else {
            E(g, "  br %s()\n", li);
        }
    }
    f->dead = 0;
    if (reach_li || nxt_used) {
        E(g, "%s():\n", li);
        val_t i2 = load_var(g, cslot, TY_INT);
        int t = tmp(g);
        E(g, "  %%t%d = add.i64 %s, 1\n", t, i2.name);
        store_var(g, cslot, mkval(TY_INT, "%%t%d", t));
        E(g, "  br %s()\n", lc);
    }
    memcpy(f->defd, d0, sizeof d0);
    E(g, "%s():\n", lx);

    switch (kind) {
    case IT_EACH:
    case IT_EACH_IDX: return src->range_lit ? nil_val() : src->recv;
    case IT_INJECT: return load_var(g, acc_slot, f->vars[acc_slot].ty);
    default: return res;
    }
}

static val_t gen_loop(gen_t *g, const pm_block_node_t *blk) {
    fn_t *f = g->cur;
    if (f->nloops >= MAXLOOP) return fail_msg(g, "loops nested too deeply");
    int id = lbl(g);
    char lc[24], lx[24];
    snprintf(lc, sizeof lc, "Ic%d", id);
    snprintf(lx, sizeof lx, "Ix%d", id);
    E(g, "  br %s()\n%s():\n", lc, lc);
    unsigned char d0[MAXV];
    snapshot(f, d0);
    loop_t *lpp = &f->loops[f->nloops++];
    snprintf(lpp->brk, sizeof lpp->brk, "%s", lx);
    snprintf(lpp->nxt, sizeof lpp->nxt, "%s", lc);
    lpp->brk_used = lpp->nxt_used = lpp->kind = 0;
    run_block(g, blk, NULL, 0, 0);
    f->nloops--;
    int brk = lpp->brk_used;
    if (g->failed) return nil_val();
    if (!f->dead) E(g, "  br %s()\n", lc);
    memcpy(f->defd, d0, sizeof d0);
    if (!brk) { f->dead = 1; return nil_val(); }
    f->dead = 0;
    E(g, "%s():\n", lx);
    return nil_val();
}

/* A call of a user-defined method with a block: the method body is compiled right here. */
static val_t gen_inline_call(gen_t *g, const pm_call_node_t *c, const pm_node_t *n, const pm_block_node_t *blk, const char *name) {
    fn_t *f = g->cur;
    deft_t *t = def_find(g, name);
    if (!t) {
        char msg[160];
        snprintf(msg, sizeof msg, "undefined method '%s' (NoMethodError)", name);
        return fail_at(g, n, msg);
    }
    if (f->is_main && f->cur_inl == 0 && n->location.start < t->def_start) {
        char msg[160];
        snprintf(msg, sizeof msg, "method '%s' is called before it is defined (NoMethodError)", name);
        return fail_at(g, n, msg);
    }
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;
    if ((int)argc != t->nparams) {
        char msg[160];
        snprintf(msg, sizeof msg, "wrong number of arguments for '%s' (given %u, expected %d)", name, argc, t->nparams);
        return fail_at(g, n, msg);
    }
    if (f->ninl >= MAXINL) return fail_at(g, n, "methods with blocks nested too deeply (unsupported)");
    for (int k = f->cur_inl; k > 0; k = f->inl[k - 1].parent)
        if (f->inl[k - 1].def == t->def) return fail_at(g, n, "recursive method that takes a block (unsupported)");

    val_t args[MAXPARAM];
    for (uint32_t i = 0; i < argc; i++) {
        args[i] = gen_expr(g, c->arguments->arguments.nodes[i], 1);
        if (g->failed) return nil_val();
        if (!HAS_VALUE(args[i].ty)) return fail_at(g, c->arguments->arguments.nodes[i], "nil cannot be passed as a method argument yet (unsupported)");
    }

    unsigned char d0[MAXV];
    snapshot(f, d0);
    int id = lbl(g);
    inl_t *ctx = &f->inl[f->ninl++];
    memset(ctx, 0, sizeof *ctx);
    ctx->blk = blk;
    ctx->def = t->def;
    ctx->chain_n = f->nchain;
    memcpy(ctx->chain, f->chain, sizeof f->chain);
    ctx->parent = f->cur_inl;
    snprintf(ctx->exit, sizeof ctx->exit, "Ex%d", id);
    ctx->ret = TY_UNKNOWN;
    f->cur_inl = f->ninl;
    int floor_saved = f->loop_floor;
    f->loop_floor = f->nloops;

    /* the method body sees only its own variables */
    f->nchain = 1;
    f->chain[0] = ++f->nscope;
    const pm_parameters_node_t *ps = t->def->parameters;
    for (uint32_t i = 0; i < argc && !g->failed; i++) {
        char pname[64];
        text_of(g, ps->requireds.nodes[i]->location, pname, sizeof pname);
        bind_var(g, pname, args[i]);
    }
    const pm_node_t *body = t->def->body;
    if (!g->failed && body && body->type != PM_STATEMENTS_NODE) {
        unsupported(g, body, "method body (begin/rescue/ensure)");
    } else if (!g->failed) {
        val_t v = gen_stmts(g, (const pm_statements_node_t *)body, 1);
        if (!g->failed && !f->dead) {
            if (def_ret_any(g, t->def)) v = box_val(g, v);
            if (!ctx->ret_set) { ctx->ret = v.ty; ctx->ret_set = 1; }
            else if (ctx->ret != v.ty) {
                if (def_ret_any(g, t->def) || g->n_ret_any >= 16) fail_at(g, n, "method returns values of different types (unsupported)");
                else { g->ret_any_defs[g->n_ret_any++] = t->def; g->restart = 1; g->failed = 1; }
            }
            if (!g->failed) {
                if (HAS_VALUE(v.ty)) {
                    char op[48];
                    as_i64(g, v, op, sizeof op);
                    E(g, "  br %s(%s)\n", ctx->exit, op);
                } else {
                    E(g, "  br %s()\n", ctx->exit);
                }
            }
        }
    }
    /* back in the caller */
    f->nchain = ctx->chain_n;
    memcpy(f->chain, ctx->chain, sizeof f->chain);
    f->cur_inl = ctx->parent;
    f->loop_floor = floor_saved;
    f->ninl--;
    ty_t rty = ctx->ret;
    int ret_set = ctx->ret_set;
    char ex[24];
    snprintf(ex, sizeof ex, "%s", ctx->exit);
    if (g->failed) return nil_val();
    memcpy(f->defd, d0, sizeof d0);
    f->dead = 0;
    if (!ret_set) { f->dead = 1; return nil_val(); }
    if (HAS_VALUE(rty)) {
        int r = tmp(g), cp = tmp(g);
        E(g, "%s(%%t%d: i64):\n  %%t%d = add.i64 %%t%d, 0\n", ex, r, cp, r);
        if (rty == TY_BOOL) {
            int b = tmp(g);
            E(g, "  %%t%d = ne.i64 %%t%d, 0\n", b, cp);
            return mkval(TY_BOOL, "%%t%d", b);
        }
        return mkval(rty, "%%t%d", cp);
    }
    E(g, "%s():\n", ex);
    return nil_val();
}

static val_t gen_block_call(gen_t *g, const pm_node_t *n) {
    const pm_call_node_t *c = (const pm_call_node_t *)n;
    if (c->block->type != PM_BLOCK_NODE) return unsupported(g, n, "block argument (&blk)");
    const pm_block_node_t *blk = (const pm_block_node_t *)c->block;
    char name[64];
    text_of(g, c->message_loc, name, sizeof name);
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;

    if (!c->receiver) {
        if (strcmp(name, "loop") == 0 && argc == 0) return gen_loop(g, blk);
        if (strcmp(name, "puts") == 0 || strcmp(name, "print") == 0 || strcmp(name, "p") == 0) return unsupported(g, n, "block passed to puts/print/p");
        return gen_inline_call(g, c, n, blk, name);
    }

    src_t src;
    memset(&src, 0, sizeof src);
    int kind = -1;
    if (strcmp(name, "each") == 0) kind = IT_EACH;
    else if (strcmp(name, "each_with_index") == 0) kind = IT_EACH_IDX;
    else if (strcmp(name, "map") == 0 || strcmp(name, "collect") == 0) kind = IT_MAP;
    else if (strcmp(name, "select") == 0 || strcmp(name, "filter") == 0) kind = IT_SELECT;
    else if (strcmp(name, "reject") == 0) kind = IT_REJECT;
    else if (strcmp(name, "inject") == 0 || strcmp(name, "reduce") == 0) kind = IT_INJECT;

    const pm_node_t *init = NULL;
    if (kind == IT_INJECT) {
        if (argc != 1) return unsupported(g, n, "inject without exactly one initial value");
        init = c->arguments->arguments.nodes[0];
    } else if (kind >= 0 && argc != 0) {
        return unsupported(g, n, "iterator with arguments");
    }

    if (strcmp(name, "times") == 0 && argc == 0) {
        val_t r = gen_expr(g, c->receiver, 1);
        if (g->failed) return r;
        if (r.ty != TY_INT) return fail_at(g, n, "times needs an Integer receiver (unsupported)");
        src.recv = r;
        src.lo = mkval(TY_INT, "0");
        src.count = r;
        return gen_iter(g, n, blk, IT_EACH, &src, NULL);
    }
    if ((strcmp(name, "upto") == 0 || strcmp(name, "downto") == 0) && argc == 1) {
        int down = name[0] == 'd';
        val_t r = gen_expr(g, c->receiver, 1);
        if (g->failed) return r;
        val_t b = gen_expr(g, c->arguments->arguments.nodes[0], 1);
        if (g->failed) return b;
        if (r.ty != TY_INT || b.ty != TY_INT) return fail_at(g, n, "upto/downto need Integers (unsupported)");
        int d = tmp(g), cnt = tmp(g);
        E(g, "  %%t%d = sub.i64 %s, %s\n  %%t%d = add.i64 %%t%d, 1\n", d, down ? r.name : b.name, down ? b.name : r.name, cnt, d);
        src.recv = r;
        src.lo = r;
        src.count = mkval(TY_INT, "%%t%d", cnt);
        src.down = down;
        return gen_iter(g, n, blk, IT_EACH, &src, NULL);
    }
    if (kind < 0) return unsupported(g, n, "method call with a block");

    const pm_range_node_t *rg = as_range(c->receiver);
    if (rg) {
        if (!rg->left || !rg->right) return unsupported(g, n, "endless / beginless range");
        val_t lo = gen_expr(g, rg->left, 1);
        if (g->failed) return lo;
        val_t hi = gen_expr(g, rg->right, 1);
        if (g->failed) return hi;
        if (lo.ty != TY_INT || hi.ty != TY_INT) return fail_at(g, n, "only ranges of Integers are supported");
        int d = tmp(g);
        E(g, "  %%t%d = sub.i64 %s, %s\n", d, hi.name, lo.name);
        if (rg->base.flags & PM_RANGE_FLAGS_EXCLUDE_END) {
            src.count = mkval(TY_INT, "%%t%d", d);
        } else {
            int cnt = tmp(g);
            E(g, "  %%t%d = add.i64 %%t%d, 1\n", cnt, d);
            src.count = mkval(TY_INT, "%%t%d", cnt);
        }
        src.lo = lo;
        src.recv = lo;
        src.range_lit = 1;
        return gen_iter(g, n, blk, kind, &src, init);
    }
    val_t r = gen_expr(g, c->receiver, 1);
    if (g->failed) return r;
    if (r.ty != TY_ARR && r.ty != TY_ANY) return fail_at(g, n, "this iterator needs an Array or a range of Integers (unsupported)");
    src.is_arr = 1;
    src.recv = r;
    return gen_iter(g, n, blk, kind, &src, init);
}

static const char *OPS[] = { "+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", NULL };
static const char *DYN_OP[] = { "carm_rt_add", "carm_rt_sub", "carm_rt_mul", "carm_rt_div", "carm_rt_mod", "carm_rt_eq",
                                "carm_rt_ne", "carm_rt_lt", "carm_rt_le", "carm_rt_gt", "carm_rt_ge" };

static val_t bool_of_value(gen_t *g, val_t v) {
    int b = tmp(g);
    E(g, "  %%t%d = ne.i64 %s, 0\n", b, v.name);
    return mkval(TY_BOOL, "%%t%d", b);
}

static val_t gen_binop(gen_t *g, const pm_node_t *n, int k, val_t a, val_t b) {
    int eq = (k == 5 || k == 6);
    if (a.ty == TY_INT && b.ty == TY_INT) {
        switch (k) {
        case 0: return arith(g, "carm_add", a, b);
        case 1: return arith(g, "carm_sub", a, b);
        case 2: return arith(g, "carm_mul", a, b);
        case 3: return arith(g, "carm_div", a, b);
        case 4: return arith(g, "carm_mod", a, b);
        case 5: return compare(g, "eq", a, b, 0);
        case 6: return compare(g, "ne", a, b, 0);
        case 7: return compare(g, "slt", a, b, 0);
        case 8: return compare(g, "sle", a, b, 0);
        case 9: return compare(g, "slt", a, b, 1);
        default: return compare(g, "sle", a, b, 1);
        }
    }
    if (eq && a.ty == TY_BOOL && b.ty == TY_BOOL) {
        char x[48], y[48];
        as_i64(g, a, x, sizeof x);
        as_i64(g, b, y, sizeof y);
        return compare(g, k == 5 ? "eq" : "ne", mkval(TY_INT, "%s", x), mkval(TY_INT, "%s", y), 0);
    }
    int ok_a = HAS_VALUE(a.ty) || (eq && a.ty == TY_NIL), ok_b = HAS_VALUE(b.ty) || (eq && b.ty == TY_NIL);
    if (!ok_a || !ok_b) return fail_at(g, n, "operand types are not supported for this operator (unsupported)");
    char x[48], y[48], args[110];
    to_any(g, a, x, sizeof x);
    to_any(g, b, y, sizeof y);
    snprintf(args, sizeof args, "%s, %s", x, y);
    ty_t rty = TY_ANY;
    if (k == 0 && a.ty == TY_STR && b.ty == TY_STR) rty = TY_STR;
    if (k == 0 && a.ty == TY_ARR && b.ty == TY_ARR) rty = TY_ARR;
    if (k == 2 && a.ty == TY_STR && b.ty == TY_INT) rty = TY_STR;
    val_t r = rt_call(g, rty, DYN_OP[k], args);
    return k >= 5 ? bool_of_value(g, r) : r;
}

static int ref_receiver(ty_t t) { return t == TY_STR || t == TY_ARR || t == TY_ANY; }

static val_t gen_call(gen_t *g, const pm_node_t *n) {
    const pm_call_node_t *c = (const pm_call_node_t *)n;
    char name[64];
    text_of(g, c->message_loc, name, sizeof name);
    /* for indexing, the message location covers "[...]" rather than the method name */
    if (name[0] == '[') snprintf(name, sizeof name, "%s", (n->flags & PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE) ? "[]=" : "[]");
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;
    if (c->block) return gen_block_call(g, n);

    if (!c->receiver) {
        if (strcmp(name, "puts") == 0) return gen_print(g, c, 1);
        if (strcmp(name, "print") == 0) return gen_print(g, c, 0);
        if (strcmp(name, "block_given?") == 0 && argc == 0) {
            fn_t *cf = g->cur;
            return bool_const(g, cf->cur_inl > 0 && cf->inl[cf->cur_inl - 1].blk != NULL);
        }
        if (strcmp(name, "p") == 0 && argc == 1) {
            val_t v = gen_expr(g, c->arguments->arguments.nodes[0], 1);
            if (g->failed) return v;
            char op[48];
            to_any(g, v, op, sizeof op);
            rt_call(g, TY_ANY, "carm_rt_p", op);
            return v;
        }
        if ((n->flags & PM_CALL_NODE_FLAGS_VARIABLE_CALL) && !def_find(g, name)) {
            char msg[160];
            snprintf(msg, sizeof msg, "undefined local variable or method '%s' (NameError)", name);
            return fail_at(g, n, msg);
        }
        return gen_call_user(g, c, n, name);
    }

    val_t r = gen_expr(g, c->receiver, 1);
    if (g->failed) return r;

    if (argc == 0) {
        if (strcmp(name, "-") == 0 || strcmp(name, "-@") == 0) {
            if (r.ty != TY_INT) return fail_at(g, n, "unary minus needs an Integer (unsupported)");
            return arith(g, "carm_sub", mkval(TY_INT, "0"), r);
        }
        if (strcmp(name, "!") == 0) {
            if (r.ty == TY_BOOL) { int t = tmp(g); E(g, "  %%t%d = eq.i8 %s, 0\n", t, r.name); return mkval(TY_BOOL, "%%t%d", t); }
            if (r.ty == TY_ANY) {
                cond_t cd = to_cond(g, r);
                int t = tmp(g);
                E(g, "  %%t%d = eq.i8 %s, 0\n", t, cd.name);
                return mkval(TY_BOOL, "%%t%d", t);
            }
            return bool_const(g, r.ty == TY_NIL);
        }
        if (strcmp(name, "length") == 0 || strcmp(name, "size") == 0) {
            if (!ref_receiver(r.ty)) return fail_at(g, n, "length needs a String or Array (unsupported)");
            return rt_call(g, TY_INT, "carm_rt_len", r.name);
        }
        if (strcmp(name, "empty?") == 0) {
            if (!ref_receiver(r.ty)) return fail_at(g, n, "empty? needs a String or Array (unsupported)");
            return bool_of_value(g, rt_call(g, TY_ANY, "carm_rt_empty_p", r.name));
        }
        if (strcmp(name, "to_s") == 0 || strcmp(name, "inspect") == 0) {
            char op[48];
            to_any(g, r, op, sizeof op);
            return rt_call(g, TY_STR, name[0] == 't' ? "carm_rt_to_s" : "carm_rt_inspect", op);
        }
        if ((strcmp(name, "first") == 0 || strcmp(name, "last") == 0) && ref_receiver(r.ty)) {
            char args[110];
            snprintf(args, sizeof args, "%s, %s", r.name, name[0] == 'f' ? "1" : "-1"); /* tagged 0 and -1 */
            return rt_call(g, TY_ANY, "carm_rt_index", args);
        }
        return unsupported(g, n, "method call");
    }

    if (argc == 2 && strcmp(name, "[]=") == 0) {
        if (!ref_receiver(r.ty)) return fail_at(g, n, "[]= needs an Array (unsupported)");
        val_t i = gen_expr(g, c->arguments->arguments.nodes[0], 1);
        if (g->failed) return i;
        val_t v = gen_expr(g, c->arguments->arguments.nodes[1], 1);
        if (g->failed) return v;
        if (i.ty != TY_INT) return fail_at(g, n, "array index must be an Integer (unsupported)");
        char bi[48], bv[48], args[170];
        to_any(g, i, bi, sizeof bi);
        to_any(g, v, bv, sizeof bv);
        snprintf(args, sizeof args, "%s, %s, %s", r.name, bi, bv);
        return rt_call(g, TY_ANY, "carm_rt_index_set", args);
    }
    if (argc != 1) return unsupported(g, n, "method call");

    int k = -1;
    for (int i = 0; OPS[i]; i++) if (strcmp(name, OPS[i]) == 0) { k = i; break; }
    const pm_node_t *arg = c->arguments->arguments.nodes[0];
    if (k >= 0) {
        val_t b = gen_expr(g, arg, 1);
        if (g->failed) return b;
        return gen_binop(g, n, k, r, b);
    }
    if (strcmp(name, "<<") == 0 || strcmp(name, "[]") == 0) {
        if (!ref_receiver(r.ty)) return fail_at(g, n, "this method needs a String or Array receiver (unsupported)");
        val_t b = gen_expr(g, arg, 1);
        if (g->failed) return b;
        char bv[48], args[110];
        if (name[0] == '[') {
            if (b.ty != TY_INT) return fail_at(g, n, "index must be an Integer (unsupported)");
        }
        to_any(g, b, bv, sizeof bv);
        snprintf(args, sizeof args, "%s, %s", r.name, bv);
        if (name[0] == '[') return rt_call(g, TY_ANY, "carm_rt_index", args);
        return rt_call(g, r.ty, "carm_rt_push", args);
    }
    return unsupported(g, n, "method call (operator or method not supported yet)");
}

static val_t gen_assign(gen_t *g, const pm_node_t *n, pm_location_t name_loc, const pm_node_t *value, const char *binop) {
    fn_t *f = g->cur;
    char name[64];
    text_of(g, name_loc, name, sizeof name);
    int slot = var_find(f, name);
    val_t v;
    if (binop) {
        if (slot < 0 || !f->defd[slot]) return fail_at(g, n, "variable may be nil here (not definitely assigned; unsupported)");
        val_t cur = load_var(g, slot, f->vars[slot].ty);
        val_t rhs = gen_expr(g, value, 1);
        if (g->failed) return rhs;
        int k = -1;
        for (int i = 0; i < 5; i++) if (strcmp(binop, OPS[i]) == 0) k = i;
        if (k < 0) return unsupported(g, n, "compound assignment operator");
        v = gen_binop(g, n, k, cur, rhs);
        if (g->failed) return v;
    } else {
        v = gen_expr(g, value, 1);
        if (g->failed) return v;
    }
    if (!HAS_VALUE(v.ty)) return fail_at(g, n, "nil cannot be stored in a variable yet (unsupported)");
    if (slot < 0) {
        slot = var_add(f, name, is_widened(f, name) ? TY_ANY : v.ty);
        if (slot < 0) return fail_at(g, n, "too many local variables");
    }
    ty_t vt = f->vars[slot].ty;
    if (vt != v.ty) {
        if (vt == TY_ANY) {
            char op[48];
            to_any(g, v, op, sizeof op);
            v = mkval(TY_ANY, "%s", op);
        } else if (f->nwiden < 16) {
            /* the variable holds different types: make it a dynamic value and compile again */
            snprintf(f->widen[f->nwiden++], sizeof f->widen[0], "%s", name);
            g->restart = 1;
            g->failed = 1;
            return nil_val();
        } else {
            return fail_at(g, n, "variable changes type (unsupported)");
        }
    }
    store_var(g, slot, v);
    f->defd[slot] = 1;
    return v;
}

static val_t gen_expr(gen_t *g, const pm_node_t *n, int want) {
    fn_t *f = g->cur;
    if (g->failed || f->dead) return nil_val();
    switch (n->type) {
    case PM_INTEGER_NODE: {
        const pm_integer_t *v = &((const pm_integer_node_t *)n)->value;
        if (v->length > 2) return fail_at(g, n, "integer literal larger than 64 bits (unsupported)");
        uint64_t mag = (uint64_t)v->words.value[0] | ((uint64_t)v->words.value[1] << 32);
        if (v->negative ? mag > (uint64_t)INT64_MAX + 1 : mag > (uint64_t)INT64_MAX) return fail_at(g, n, "integer literal does not fit in 64 bits (unsupported)");
        if (v->negative) return mkval(TY_INT, "-%llu", (unsigned long long)mag);
        return mkval(TY_INT, "%llu", (unsigned long long)mag);
    }
    case PM_TRUE_NODE: return bool_const(g, 1);
    case PM_FALSE_NODE: return bool_const(g, 0);
    case PM_NIL_NODE: return nil_val();
    case PM_LOCAL_VARIABLE_READ_NODE: {
        char name[64];
        text_of(g, n->location, name, sizeof name);
        int slot = var_find(f, name);
        if (slot < 0 || !f->defd[slot]) return fail_at(g, n, "variable may be nil here (not definitely assigned; unsupported)");
        return load_var(g, slot, f->vars[slot].ty);
    }
    case PM_LOCAL_VARIABLE_WRITE_NODE: {
        const pm_local_variable_write_node_t *w = (const pm_local_variable_write_node_t *)n;
        return gen_assign(g, n, w->name_loc, w->value, NULL);
    }
    case PM_LOCAL_VARIABLE_OPERATOR_WRITE_NODE: {
        const pm_local_variable_operator_write_node_t *w = (const pm_local_variable_operator_write_node_t *)n;
        char op[16];
        text_of(g, w->binary_operator_loc, op, sizeof op);
        size_t l = strlen(op);
        if (l > 0 && op[l - 1] == '=') op[l - 1] = 0;
        return gen_assign(g, n, w->name_loc, w->value, op);
    }
    case PM_CALL_NODE: return gen_call(g, n);
    case PM_AND_NODE: return gen_logic(g, ((const pm_and_node_t *)n)->left, ((const pm_and_node_t *)n)->right, 1);
    case PM_OR_NODE: return gen_logic(g, ((const pm_or_node_t *)n)->left, ((const pm_or_node_t *)n)->right, 0);
    case PM_IF_NODE: {
        const pm_if_node_t *i = (const pm_if_node_t *)n;
        return gen_if(g, i->predicate, (const pm_node_t *)i->statements, i->subsequent, want);
    }
    case PM_UNLESS_NODE: {
        const pm_unless_node_t *u = (const pm_unless_node_t *)n;
        return gen_if(g, u->predicate, (const pm_node_t *)u->else_clause, (const pm_node_t *)u->statements, want);
    }
    case PM_WHILE_NODE: {
        const pm_while_node_t *w = (const pm_while_node_t *)n;
        if (n->flags & PM_LOOP_FLAGS_BEGIN_MODIFIER) return unsupported(g, n, "begin...end while");
        return gen_while(g, w->predicate, w->statements, 0);
    }
    case PM_UNTIL_NODE: {
        const pm_until_node_t *w = (const pm_until_node_t *)n;
        if (n->flags & PM_LOOP_FLAGS_BEGIN_MODIFIER) return unsupported(g, n, "begin...end until");
        return gen_while(g, w->predicate, w->statements, 1);
    }
    case PM_PARENTHESES_NODE: {
        const pm_node_t *body = ((const pm_parentheses_node_t *)n)->body;
        if (!body) return nil_val();
        return gen_arm(g, body, want);
    }
    case PM_STATEMENTS_NODE: return gen_stmts(g, (const pm_statements_node_t *)n, want);
    case PM_BREAK_NODE:
    case PM_NEXT_NODE: {
        const pm_arguments_node_t *a = n->type == PM_BREAK_NODE ? ((const pm_break_node_t *)n)->arguments : ((const pm_next_node_t *)n)->arguments;
        if (a) return unsupported(g, n, "break/next with a value");
        if (f->nloops <= f->loop_floor) return unsupported(g, n, "break/next outside a loop (or directly in the block of a yielding method)");
        loop_t *lp = &f->loops[f->nloops - 1];
        if (lp->kind == 1) return unsupported(g, n, "break/next in the block of map/select/reject/inject");
        if (n->type == PM_BREAK_NODE) { lp->brk_used = 1; E(g, "  br %s()\n", lp->brk); }
        else { lp->nxt_used = 1; E(g, "  br %s()\n", lp->nxt); }
        f->dead = 1;
        return nil_val();
    }
    case PM_RETURN_NODE: {
        if (f->is_main && f->cur_inl == 0) return unsupported(g, n, "return at top level");
        const pm_arguments_node_t *a = ((const pm_return_node_t *)n)->arguments;
        val_t v = nil_val();
        if (a) {
            if (a->arguments.size != 1) return unsupported(g, n, "return with several values");
            v = gen_expr(g, a->arguments.nodes[0], 1);
            if (g->failed) return v;
        }
        if (f->cur_inl > 0) {
            /* return from a method that is expanded at its call site: leave through its exit block */
            inl_t *ctx = &f->inl[f->cur_inl - 1];
            if (def_ret_any(g, ctx->def)) v = box_val(g, v);
            if (!ctx->ret_set) { ctx->ret = v.ty; ctx->ret_set = 1; }
            else if (ctx->ret != v.ty) {
                if (def_ret_any(g, ctx->def) || g->n_ret_any >= 16) return fail_at(g, n, "method returns values of different types (unsupported)");
                g->ret_any_defs[g->n_ret_any++] = ctx->def;
                g->restart = 1;
                g->failed = 1;
                return nil_val();
            }
            if (HAS_VALUE(v.ty)) {
                char op[48];
                as_i64(g, v, op, sizeof op);
                E(g, "  br %s(%s)\n", ctx->exit, op);
            } else {
                E(g, "  br %s()\n", ctx->exit);
            }
            f->dead = 1;
            return nil_val();
        }
        if (f->ret_widen) v = box_val(g, v);
        unify_ret(g, f, n, v.ty);
        if (g->failed) return nil_val();
        char op[48];
        as_i64(g, v, op, sizeof op);
        E(g, "  ret %s\n", op);
        f->dead = 1;
        return nil_val();
    }
    case PM_YIELD_NODE: {
        if (f->cur_inl == 0) return fail_at(g, n, "yield in a method that is not called with a block here (unsupported)");
        inl_t *ctx = &f->inl[f->cur_inl - 1];
        if (!ctx->blk) return fail_at(g, n, "no block given (yield)");
        const pm_arguments_node_t *ya = ((const pm_yield_node_t *)n)->arguments;
        val_t vals[4];
        int nv = ya ? (int)ya->arguments.size : 0;
        if (nv > 4) return unsupported(g, n, "yield with more than 4 values");
        for (int i = 0; i < nv; i++) {
            vals[i] = gen_expr(g, ya->arguments.nodes[i], 1);
            if (g->failed) return vals[i];
            if (!HAS_VALUE(vals[i].ty)) return fail_at(g, ya->arguments.nodes[i], "nil cannot be yielded yet (unsupported)");
        }
        /* the block runs in the scopes of the code that called the method */
        int saved_n = f->nchain, saved_cur = f->cur_inl, saved_floor = f->loop_floor;
        int saved_chain[MAXCHAIN];
        memcpy(saved_chain, f->chain, sizeof saved_chain);
        f->nchain = ctx->chain_n;
        memcpy(f->chain, ctx->chain, sizeof f->chain);
        f->cur_inl = ctx->parent;
        f->loop_floor = f->nloops;
        val_t yv = run_block(g, ctx->blk, vals, nv, 1);
        f->nchain = saved_n;
        memcpy(f->chain, saved_chain, sizeof saved_chain);
        f->cur_inl = saved_cur;
        f->loop_floor = saved_floor;
        return yv;
    }
    case PM_DEF_NODE: {
        if (!f->is_main) return unsupported(g, n, "nested method definition");
        return nil_val();
    }
    case PM_STRING_NODE: {
        const pm_string_node_t *sn = (const pm_string_node_t *)n;
        return str_value(g, pm_string_source(&sn->unescaped), pm_string_length(&sn->unescaped));
    }
    case PM_INTERPOLATED_STRING_NODE: {
        const pm_interpolated_string_node_t *in = (const pm_interpolated_string_node_t *)n;
        val_t sv = str_value(g, (const uint8_t *)"", 0);
        for (uint32_t i = 0; i < in->parts.size && !g->failed; i++) {
            const pm_node_t *part = in->parts.nodes[i];
            if (part->type == PM_STRING_NODE) {
                const pm_string_node_t *sn = (const pm_string_node_t *)part;
                size_t len = pm_string_length(&sn->unescaped);
                int id = str_global(g, pm_string_source(&sn->unescaped), len, 0);
                if (id < 0) continue;
                int p = tmp(g);
                E(g, "  %%t%d = globaladdr @s%d\n", p, id);
                char args[128];
                snprintf(args, sizeof args, "%s, %%t%d, %zu", sv.name, p, len);
                rt_call(g, TY_STR, "carm_rt_str_cat_bytes", args);
            } else if (part->type == PM_EMBEDDED_STATEMENTS_NODE) {
                const pm_embedded_statements_node_t *es = (const pm_embedded_statements_node_t *)part;
                val_t v = gen_stmts(g, es->statements, 1);
                if (g->failed) break;
                char op[48], args[128];
                to_any(g, v, op, sizeof op);
                snprintf(args, sizeof args, "%s, %s", sv.name, op);
                rt_call(g, TY_STR, "carm_rt_str_cat_value", args);
            } else {
                return unsupported(g, part, "string interpolation part");
            }
        }
        return sv;
    }
    case PM_ARRAY_NODE: {
        const pm_array_node_t *an = (const pm_array_node_t *)n;
        char cap[32];
        snprintf(cap, sizeof cap, "%u", an->elements.size);
        val_t av = rt_call(g, TY_ARR, "carm_rt_arr_new", cap);
        for (uint32_t i = 0; i < an->elements.size && !g->failed; i++) {
            val_t e = gen_expr(g, an->elements.nodes[i], 1);
            if (g->failed) break;
            if (!HAS_VALUE(e.ty) && e.ty != TY_NIL) return fail_at(g, an->elements.nodes[i], "unsupported array element");
            char op[48], args[110];
            to_any(g, e, op, sizeof op);
            snprintf(args, sizeof args, "%s, %s", av.name, op);
            rt_call(g, TY_ARR, "carm_rt_arr_push", args);
        }
        return av;
    }
    default:
        return unsupported(g, n, "syntax");
    }
    (void)want;
}

static val_t gen_stmts(gen_t *g, const pm_statements_node_t *st, int want) {
    val_t last = nil_val();
    if (!st) return last;
    for (uint32_t i = 0; i < st->body.size; i++) {
        int is_last = i + 1 == st->body.size;
        last = gen_expr(g, st->body.nodes[i], is_last && want);
        if (g->failed || g->cur->dead) return nil_val();
    }
    return last;
}

static int ident_ok(const char *s) {
    if (!*s) return 0;
    size_t l = strlen(s);
    if (s[l - 1] == '?' || s[l - 1] == '!') l--;
    if (l == 0) return 0;
    for (size_t i = 0; i < l; i++, s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_')) return 0;
    return 1;
}

static void compile_fn_once(gen_t *g, fn_t *f) {
    fn_t *saved = g->cur;
    g->cur = f;
    f->state = 1;
    const pm_def_node_t *d = f->def;

    const pm_parameters_node_t *ps = d->parameters;
    for (int i = 0; i < f->nparams; i++) {
        const pm_node_t *p = ps->requireds.nodes[i];
        char pname[64];
        text_of(g, p->location, pname, sizeof pname);
        int widened = is_widened(f, pname);
        int slot = var_add(f, pname, widened ? TY_ANY : f->argty[i]);
        if (slot < 0) { fail_at(g, p, "too many parameters"); break; }
        f->defd[slot] = 1;
        char incoming[48];
        snprintf(incoming, sizeof incoming, "%%a%d", i);
        if (widened) to_any(g, mkval(f->argty[i], "%s", incoming), incoming, sizeof incoming);
        int t = tmp(g);
        E(g, "  %%t%d = slotaddr %d\n  store.i64 %%t%d, %s\n", t, slot, t, incoming);
    }
    const pm_node_t *body = d->body;
    if (!g->failed && body && body->type != PM_STATEMENTS_NODE) {
        unsupported(g, body, "method body (begin/rescue/ensure)");
    } else if (!g->failed) {
        val_t v = gen_stmts(g, (const pm_statements_node_t *)body, 1);
        if (!g->failed && !f->dead) {
            if (f->ret_widen) v = box_val(g, v);
            unify_ret(g, f, (const pm_node_t *)d, v.ty);
            if (g->failed) { f->state = 2; g->cur = saved; return; }
            char op[48];
            as_i64(g, v, op, sizeof op);
            E(g, "  ret %s\n", op);
        }
    }
    if (f->ret == TY_UNKNOWN) f->ret = f->ret_assumed ? (f->ret_widen ? TY_ANY : TY_INT) : TY_NIL;
    f->state = 2;
    g->cur = saved;
}

static void compile_fn(gen_t *g, fn_t *f) {
    for (int attempt = 0; attempt < 24; attempt++) {
        g->restart = 0;
        compile_fn_once(g, f);
        if (!g->restart) return;
        g->failed = 0;
        free(f->body.p);
        memset(&f->body, 0, sizeof f->body);
        fn_reset(f);
        f->ret = TY_UNKNOWN;
        f->ret_assumed = 0;
    }
    if (!g->failed) fprintf(stderr, "%s: carm: cannot infer variable types in method '%s'\n", g->path, f->name);
    g->failed = 1;
}

static void assemble_fn(gen_t *g, fn_t *f) {
    if (f->is_main) {
        if (g->needs_rt) buf_printf(&g->funcs, "func @main(i32, ptr) -> i32 cc=c {\n");
        else buf_printf(&g->funcs, "func @main() -> i32 cc=c {\n");
    } else {
        buf_printf(&g->funcs, "func @m_%s(", f->ir);
        for (int i = 0; i < f->nparams; i++) buf_printf(&g->funcs, "%si64", i ? ", " : "");
        buf_printf(&g->funcs, ") -> i64 cc=c {\n");
    }
    for (int i = 0; i < f->nvars; i++) buf_printf(&g->funcs, "  slot %d: size=8 align=8\n", i);
    if (f->is_main && g->needs_rt) {
        buf_printf(&g->funcs, "entry(%%argc: i32, %%argv: ptr):\n  %%rtinit = call @carm_rt_init(%%argv)\n");
    } else {
        buf_printf(&g->funcs, "entry(");
        for (int i = 0; i < f->nparams; i++) buf_printf(&g->funcs, "%s%%a%d: i64", i ? ", " : "", i);
        buf_printf(&g->funcs, "):\n");
    }
    if (f->body.p) buf_printf(&g->funcs, "%s", f->body.p);
    if (f->is_main && !f->dead) buf_printf(&g->funcs, "  ret 0\n");
    buf_printf(&g->funcs, "}\n\n");
}

/* ---------- prelude ---------- */

static void hex_global(buf_t *b, const char *name, const char *text) {
    size_t n = strlen(text);
    buf_printf(b, "global @%s: [%zu x i8] const align=1 = bytes(\"", name, n);
    for (size_t i = 0; i < n; i++) buf_printf(b, "%02x", (unsigned char)text[i]);
    buf_printf(b, "\")\n");
}

static void emit_prelude(buf_t *out) {
    static const char MSG_OVF[] = "carm: Integer overflow (arbitrary-precision Integer is not implemented yet)\n";
    static const char MSG_ZERO[] = "divided by 0 (ZeroDivisionError)\n";
    buf_printf(out, "func @rt_write(i64, ptr, i64) -> i64 cc=c link=extern_decl\n");
    buf_printf(out, "func @rt_exit(i64) -> i64 cc=c link=extern_decl\n");
    hex_global(out, "nl", "\n");
    hex_global(out, "minus", "-");
    hex_global(out, "msg_ovf", MSG_OVF);
    hex_global(out, "msg_zero", MSG_ZERO);
    buf_printf(out,
        "\n"
        "func @print_nl() -> i64 cc=c {\nentry():\n  %%p = globaladdr @nl\n  %%r = call @rt_write(1, %%p, 1)\n  ret %%r\n}\n\n"
        "func @print_u64(i64) -> i64 cc=c {\n"
        "  slot 0: size=32 align=8\n"
        "entry(%%v: i64):\n"
        "  %%b = slotaddr 0\n"
        "  br dig(%%v, 32, %%b)\n"
        "dig(%%x: i64, %%pos: i64, %%base: ptr):\n"
        "  %%pos2 = sub.i64 %%pos, 1\n"
        "  %%d = urem.i64 %%x, 10\n"
        "  %%c = add.i64 %%d, 48\n"
        "  %%c8 = trunc.i8 %%c\n"
        "  %%p = ptradd %%base, %%pos2\n"
        "  store.i8 %%p, %%c8\n"
        "  %%x2 = udiv.i64 %%x, 10\n"
        "  %%z = ne.i64 %%x2, 0\n"
        "  brif %%z, dig(%%x2, %%pos2, %%base), out(%%pos2, %%base)\n"
        "out(%%q: i64, %%bb: ptr):\n"
        "  %%pp = ptradd %%bb, %%q\n"
        "  %%len = sub.i64 32, %%q\n"
        "  %%r = call @rt_write(1, %%pp, %%len)\n"
        "  ret %%r\n"
        "}\n\n"
        "func @print_i64(i64) -> i64 cc=c {\n"
        "entry(%%v: i64):\n"
        "  %%v1 = add.i64 %%v, 0\n"
        "  %%n = slt.i64 %%v1, 0\n"
        "  brif %%n, neg(), pos()\n"
        "neg():\n"
        "  %%p = globaladdr @minus\n"
        "  %%w = call @rt_write(1, %%p, 1)\n"
        "  %%m = sub.i64 0, %%v1\n"
        "  %%r = call @print_u64(%%m)\n"
        "  ret %%r\n"
        "pos():\n"
        "  %%r2 = call @print_u64(%%v1)\n"
        "  ret %%r2\n"
        "}\n\n"
        "func @carm_overflow() -> i64 cc=c {\nentry():\n  %%p = globaladdr @msg_ovf\n  %%n = call @rt_write(2, %%p, %zu)\n  %%x = call @rt_exit(1)\n  unreachable\n}\n\n"
        "func @carm_zerodiv() -> i64 cc=c {\nentry():\n  %%p = globaladdr @msg_zero\n  %%n = call @rt_write(2, %%p, %zu)\n  %%x = call @rt_exit(1)\n  unreachable\n}\n\n",
        strlen(MSG_OVF), strlen(MSG_ZERO));
    static const char *ovf_ops[][2] = { { "add", "sadd_ovf" }, { "sub", "ssub_ovf" }, { "mul", "smul_ovf" } };
    for (int i = 0; i < 3; i++)
        buf_printf(out,
            "func @carm_%s(i64, i64) -> i64 cc=c {\n"
            "entry(%%a: i64, %%b: i64):\n"
            "  %%a1 = add.i64 %%a, 0\n"
            "  %%b1 = add.i64 %%b, 0\n"
            "  %%f = %s.i64 %%a, %%b\n"
            "  brif %%f, ovf(), ok()\n"
            "ovf():\n"
            "  %%x = call @carm_overflow()\n"
            "  unreachable\n"
            "ok():\n"
            "  %%r = %s.i64 %%a1, %%b1\n"
            "  ret %%r\n"
            "}\n\n",
            ovf_ops[i][0], ovf_ops[i][1], ovf_ops[i][0]);
    /* Ruby semantics: floor division, modulo takes the sign of the divisor */
    buf_printf(out,
        "func @carm_div(i64, i64) -> i64 cc=c {\n"
        "entry(%%a: i64, %%b: i64):\n"
        "  %%a1 = add.i64 %%a, 0\n"
        "  %%b1 = add.i64 %%b, 0\n"
        "  %%z = eq.i64 %%b, 0\n"
        "  brif %%z, zd(), chk()\n"
        "zd():\n"
        "  %%x = call @carm_zerodiv()\n"
        "  unreachable\n"
        "chk():\n"
        "  %%m1 = eq.i64 %%b1, -1\n"
        "  brif %%m1, neg1(), norm()\n"
        "neg1():\n"
        "  %%r0 = call @carm_sub(0, %%a1)\n"
        "  ret %%r0\n"
        "norm():\n"
        "  %%q = sdiv.i64 %%a1, %%b1\n"
        "  %%r = srem.i64 %%a1, %%b1\n"
        "  %%nz = ne.i64 %%r, 0\n"
        "  %%xr = xor.i64 %%r, %%b1\n"
        "  %%ng = slt.i64 %%xr, 0\n"
        "  %%fix = and.i8 %%nz, %%ng\n"
        "  brif %%fix, down(), done()\n"
        "down():\n"
        "  %%q2 = sub.i64 %%q, 1\n"
        "  ret %%q2\n"
        "done():\n"
        "  ret %%q\n"
        "}\n\n"
        "func @carm_mod(i64, i64) -> i64 cc=c {\n"
        "entry(%%a: i64, %%b: i64):\n"
        "  %%a1 = add.i64 %%a, 0\n"
        "  %%b1 = add.i64 %%b, 0\n"
        "  %%z = eq.i64 %%b, 0\n"
        "  brif %%z, zd(), chk()\n"
        "zd():\n"
        "  %%x = call @carm_zerodiv()\n"
        "  unreachable\n"
        "chk():\n"
        "  %%m1 = eq.i64 %%b1, -1\n"
        "  brif %%m1, zero(), norm()\n"
        "zero():\n"
        "  ret 0\n"
        "norm():\n"
        "  %%r = srem.i64 %%a1, %%b1\n"
        "  %%nz = ne.i64 %%r, 0\n"
        "  %%xr = xor.i64 %%r, %%b1\n"
        "  %%ng = slt.i64 %%xr, 0\n"
        "  %%fix = and.i8 %%nz, %%ng\n"
        "  brif %%fix, adj(), done()\n"
        "adj():\n"
        "  %%r2 = add.i64 %%r, %%b1\n"
        "  ret %%r2\n"
        "done():\n"
        "  ret %%r\n"
        "}\n\n");
}

static void emit_rt_decls(buf_t *out) {
    static const char *DECLS[] = {
        "carm_rt_init(ptr)", "carm_rt_box(i64)", "carm_rt_unbox(i64)", "carm_rt_str_new(ptr, i64)",
        "carm_rt_str_cat_bytes(i64, ptr, i64)", "carm_rt_str_cat_value(i64, i64)", "carm_rt_arr_new(i64)",
        "carm_rt_arr_push(i64, i64)", "carm_rt_len(i64)", "carm_rt_empty_p(i64)", "carm_rt_index(i64, i64)",
        "carm_rt_index_set(i64, i64, i64)", "carm_rt_push(i64, i64)", "carm_rt_add(i64, i64)", "carm_rt_sub(i64, i64)",
        "carm_rt_mul(i64, i64)", "carm_rt_div(i64, i64)", "carm_rt_mod(i64, i64)", "carm_rt_eq(i64, i64)",
        "carm_rt_ne(i64, i64)", "carm_rt_lt(i64, i64)", "carm_rt_le(i64, i64)", "carm_rt_gt(i64, i64)",
        "carm_rt_ge(i64, i64)", "carm_rt_puts(i64)", "carm_rt_print(i64)", "carm_rt_p(i64)", "carm_rt_to_s(i64)",
        "carm_rt_inspect(i64)", NULL
    };
    for (int i = 0; DECLS[i]; i++) {
        const char *d = DECLS[i];
        const char *paren = strchr(d, '(');
        buf_printf(out, "func @%.*s%s -> i64 cc=c link=extern_decl\n", (int)(paren - d), d, paren);
    }
    buf_printf(out, "\n");
}

/* ---------- entry point ---------- */

static void free_gen(gen_t *g) {
    for (int i = 0; i < g->nfns; i++) { free(g->fns[i]->body.p); free(g->fns[i]); }
    for (int i = 0; i < g->ndefs; i++) free(g->defs[i]);
    free(g->funcs.p);
    free(g->data.p);
}

static fn_t *new_fn(gen_t *g) {
    fn_t *f = calloc(1, sizeof *f);
    if (!f) { fprintf(stderr, "carm: out of memory\n"); exit(1); }
    (void)g;
    f->nchain = 1;
    return f;
}

char *carm_compile(const char *path, const uint8_t *source, size_t len, int *needs_runtime) {
    if (needs_runtime) *needs_runtime = 0;
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, source, len, NULL);
    pm_node_t *root = pm_parse(parser);
    char *result = NULL;

    gen_t g = {0};
    g.parser = parser;
    g.src = source;
    g.path = path;

    int nerr = 0;
    for (const pm_diagnostic_t *d = pm_parser_errors_first(parser); d; d = pm_diagnostic_next(d)) {
        pm_line_column_t lc = pm_line_offset_list_line_column(pm_parser_line_offsets(parser), pm_diagnostic_location(d).start, 1);
        fprintf(stderr, "%s:%u: syntax error: %s\n", path, (unsigned)lc.line, pm_diagnostic_message(d));
        nerr++;
    }
    if (nerr == 0 && root->type == PM_PROGRAM_NODE) {
        const pm_statements_node_t *st = ((const pm_program_node_t *)root)->statements;

        /* register all top-level method definitions first so bodies can call each other */
        if (st) {
            for (uint32_t i = 0; i < st->body.size && !g.failed; i++) {
                const pm_node_t *s = st->body.nodes[i];
                if (s->type != PM_DEF_NODE) continue;
                const pm_def_node_t *d = (const pm_def_node_t *)s;
                char name[64];
                text_of(&g, d->name_loc, name, sizeof name);
                if (d->receiver) { unsupported(&g, s, "singleton method definition"); break; }
                if (!ident_ok(name)) { unsupported(&g, s, "method name"); break; }
                if (def_find(&g, name)) { fail_at(&g, s, "method defined twice (unsupported)"); break; }
                const pm_parameters_node_t *ps = d->parameters;
                if (ps && (ps->optionals.size || ps->rest || ps->posts.size || ps->keywords.size || ps->keyword_rest || ps->block)) { unsupported(&g, s, "parameter kind (only plain required parameters)"); break; }
                for (uint32_t k = 0; ps && k < ps->requireds.size; k++)
                    if (ps->requireds.nodes[k]->type != PM_REQUIRED_PARAMETER_NODE) { unsupported(&g, s, "parameter pattern"); break; }
                if (g.failed) break;
                if (g.ndefs >= MAXFN) { fail_at(&g, s, "too many methods"); break; }
                if (ps && ps->requireds.size > MAXPARAM) { fail_at(&g, s, "too many parameters"); break; }
                deft_t *t = calloc(1, sizeof *t);
                if (!t) { fprintf(stderr, "carm: out of memory\n"); exit(1); }
                snprintf(t->name, sizeof t->name, "%s", name);
                {
                    size_t nl = strlen(name);
                    snprintf(t->ir, sizeof t->ir, "%s", name);
                    if (name[nl - 1] == '?') snprintf(t->ir + nl - 1, sizeof t->ir - nl + 1, "__q");
                    else if (name[nl - 1] == '!') snprintf(t->ir + nl - 1, sizeof t->ir - nl + 1, "__x");
                }
                t->def = d;
                t->def_start = s->location.start;
                t->nparams = ps ? (int)ps->requireds.size : 0;
                g.defs[g.ndefs++] = t;
            }
        }

        fn_t *main_fn = new_fn(&g);
        main_fn->is_main = 1;
        main_fn->state = 1;
        g.cur = main_fn;
        for (int attempt = 0; attempt < 24 && !g.failed; attempt++) {
            g.restart = 0;
            gen_stmts(&g, st, 0);
            if (!g.restart) break;
            /* a variable changed type: compile the top level again with it widened */
            g.failed = 0;
            free(main_fn->body.p);
            memset(&main_fn->body, 0, sizeof main_fn->body);
            fn_reset(main_fn);
        }

        if (!g.failed) {
            for (int i = 0; i < g.nfns; i++) assemble_fn(&g, g.fns[i]);
            assemble_fn(&g, main_fn);
            buf_t out = {0};
            buf_printf(&out, "; generated by carm %s from %s\n", CARM_VERSION, path);
            emit_prelude(&out);
            if (g.needs_rt) emit_rt_decls(&out);
            if (needs_runtime) *needs_runtime = g.needs_rt;
            if (g.data.p) buf_printf(&out, "%s\n", g.data.p);
            buf_printf(&out, "%s", g.funcs.p ? g.funcs.p : "");
            result = out.p;
        }
        free(main_fn->body.p);
        free(main_fn);
    }
    free_gen(&g);
    pm_parser_free(parser);
    pm_arena_free(arena);
    return result;
}
