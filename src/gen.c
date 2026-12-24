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

typedef enum { TY_UNKNOWN, TY_NIL, TY_INT, TY_BOOL, TY_STR, TY_ARR, TY_ANY, TY_SYM, TY_HASH } ty_t;

#define IS_REF(t) ((t) == TY_STR || (t) == TY_ARR || (t) == TY_ANY || (t) == TY_SYM || (t) == TY_HASH)
#define HAS_VALUE(t) ((t) == TY_INT || (t) == TY_BOOL || IS_REF(t))
#define MAXPARAM 8

typedef struct {
    ty_t ty;
    char name[48]; /* SSA name or immediate; empty for nil */
} val_t;

typedef struct { int kind; /* 0 value, 1 constant true, 2 constant false */ char name[48]; } cond_t;

#define MAXV 1024
#define MAXFN 1024
#define MAXLOOP 32

typedef struct { char name[64]; ty_t ty; int scope; int size; } var_t;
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
    char ir[240];
    deft_t *tmpl;
    ty_t argty[MAXPARAM];
    int nparams;
    const pm_def_node_t *def;
    int state; /* 0 pending, 1 compiling, 2 done */
    ty_t ret;
    int ret_assumed;
    int ret_widen; /* the results are dynamic values (the returned types differ) */
    int is_main;
    int has_self;  /* a method of a user-defined class: (self, args...) as dynamic values */
    int singleton; /* a class-level method (def self.x) */
    char owner[64];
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
    char handler[24];  /* where a pending exception goes ("" = leave the function) */
    char retry[24], rescued[48]; /* inside a rescue clause */
    int ensure_depth, ncheck;
} fn_t;

/* user-defined classes (known before code generation so that calls can be resolved) */
typedef struct {
    char name[64];
    char super[64];
    char meths[96][64]; int nmeths;   /* instance methods, attribute readers and writers */
    char smeths[32][64]; int nsmeths; /* class-level methods */
    char consts[16][64]; int nconsts;
    char inc[8][64]; int ninc;  /* included modules */
} cls_t;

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
    const pm_node_t *case_any[16]; /* case expressions whose branches have different types: results are dynamic values */
    int n_case_any;
    cls_t *classes[32];
    int nclasses;
    char ivars[256][64];
    int nivars;
    fn_t *mfns[512]; /* compiled methods of user-defined classes */
    int nmfns;
    fn_t *cur;
    int exc; /* the program raises or rescues: check for a pending exception after calls */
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

static const char *handler_of(const fn_t *f) { return f->handler[0] ? f->handler : "Lunw"; }

static void E(gen_t *g, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    size_t start = g->cur->body.n;
    buf_vprintf(&g->cur->body, fmt, ap);
    va_end(ap);
    if (!g->exc) return;
    char *s = strdup(g->cur->body.p + start);
    if (!s) return;
    g->cur->body.n = start;
    g->cur->body.p[start] = 0;
    for (char *line = s; *line;) {
        char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line) + 1 : strlen(line);
        buf_printf(&g->cur->body, "%.*s", (int)n, line);
        char *call = strstr(line, "= call @");
        if (call && call < line + n && strncmp(call + 8, "carm_rt_exc_", 12) != 0) {
            int k = g->cur->ncheck++;
            buf_printf(&g->cur->body, "  %%pd%d = call @carm_rt_pending()\n  %%pz%d = ne.i64 %%pd%d, 0\n  brif %%pz%d, %s(), Ck%d()\nCk%d():\n",
                       k, k, k, k, handler_of(g->cur), k, k);
        }
        line += n;
    }
    free(s);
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
    else if (v.ty == TY_INT || v.ty == TY_STR || v.ty == TY_ARR || v.ty == TY_SYM || v.ty == TY_HASH) c.kind = 1; /* always truthy */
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
    f->vars[f->nvars].size = 8;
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

static cls_t *cls_find(gen_t *g, const char *name) {
    for (int i = 0; i < g->nclasses; i++) if (strcmp(g->classes[i]->name, name) == 0) return g->classes[i];
    return NULL;
}

static cls_t *cls_get(gen_t *g, const char *name) {
    cls_t *c = cls_find(g, name);
    if (c) return c;
    if (g->nclasses >= 32) return NULL;
    c = calloc(1, sizeof *c);
    if (!c) { fprintf(stderr, "carm: out of memory\n"); exit(1); }
    snprintf(c->name, sizeof c->name, "%s", name);
    g->classes[g->nclasses++] = c;
    return c;
}

static int name_in(char (*list)[64], int n, const char *name) {
    for (int i = 0; i < n; i++) if (strcmp(list[i], name) == 0) return 1;
    return 0;
}

static void cls_add_method(cls_t *c, const char *name, int singleton) {
    if (singleton) {
        if (!name_in(c->smeths, c->nsmeths, name) && c->nsmeths < 32) snprintf(c->smeths[c->nsmeths++], 64, "%s", name);
    } else {
        if (!name_in(c->meths, c->nmeths, name) && c->nmeths < 96) snprintf(c->meths[c->nmeths++], 64, "%s", name);
    }
}

/* is the method defined in the class or one of its ancestors? */
static int cls_has_method(gen_t *g, const char *cname, const char *mname, int singleton) {
    for (int depth = 0; depth < 16 && cname[0]; depth++) {
        cls_t *c = cls_find(g, cname);
        if (!c) return 0;
        if (singleton ? name_in(c->smeths, c->nsmeths, mname) : name_in(c->meths, c->nmeths, mname)) return 1;
        for (int i = 0; !singleton && i < c->ninc; i++)
            if (cls_has_method(g, c->inc[i], mname, 0)) return 1;
        cname = c->super;
    }
    return 0;
}

/* the class that defines a constant, looked up from a class outwards through its ancestors */
static cls_t *cls_const_owner(gen_t *g, const char *cname, const char *constant) {
    for (int depth = 0; depth < 16 && cname[0]; depth++) {
        cls_t *c = cls_find(g, cname);
        if (!c) return NULL;
        if (name_in(c->consts, c->nconsts, constant)) return c;
        cname = c->super;
    }
    return NULL;
}

static int ivar_id(gen_t *g, const char *name) {
    for (int i = 0; i < g->nivars; i++) if (strcmp(g->ivars[i], name) == 0) return i;
    if (g->nivars >= 256) return 255;
    snprintf(g->ivars[g->nivars], 64, "%s", name);
    return g->nivars++;
}

static void mangle(const char *in, char *out, size_t cap) {
    size_t n = 0;
    for (; *in && n + 5 < cap; in++) {
        unsigned char ch = (unsigned char)*in;
        int ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (ok) out[n++] = (char)ch;
        else n += (size_t)snprintf(out + n, cap - n, "_x%02x", ch);
    }
    out[n] = 0;
}

static val_t gen_expr(gen_t *g, const pm_node_t *n, int want);
static val_t gen_class_def(gen_t *g, const pm_node_t *n);
static val_t gen_index_write(gen_t *g, const pm_node_t *n);
static val_t gen_case(gen_t *g, const pm_node_t *n, int want);
static val_t gen_stmts(gen_t *g, const pm_statements_node_t *st, int want);
static val_t gen_begin(gen_t *g, const pm_node_t *n);
static val_t gen_raise(gen_t *g, const pm_call_node_t *c, const pm_node_t *n);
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
    lp->brk_used = lp->nxt_used = lp->kind = 0;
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
    if (l.ty == TY_INT || l.ty == TY_STR || l.ty == TY_ARR || l.ty == TY_SYM || l.ty == TY_HASH) {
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
    switch (t) { case TY_INT: return 'i'; case TY_BOOL: return 'b'; case TY_STR: return 's'; case TY_ARR: return 'a'; case TY_ANY: return 'y'; case TY_SYM: return 'm'; case TY_HASH: return 'h'; default: return 'n'; }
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
        if (a.ty == TY_NIL) a = mkval(TY_ANY, "8");
        if (!HAS_VALUE(a.ty)) { free(args.p); return fail_at(g, c->arguments->arguments.nodes[i], "unsupported method argument"); }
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

/* A Symbol for the given name. */
static val_t sym_value(gen_t *g, const char *name, size_t len) {
    int id = str_global(g, (const uint8_t *)name, len, 0);
    int p = tmp(g);
    if (id >= 0) E(g, "  %%t%d = globaladdr @s%d\n", p, id);
    else E(g, "  %%t%d = globaladdr @nl\n", p);
    char args[96];
    snprintf(args, sizeof args, "%%t%d, %zu", p, len);
    return rt_call(g, TY_SYM, "carm_rt_sym", args);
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

enum { IT_EACH, IT_EACH_IDX, IT_EACH_OBJ, IT_MAP, IT_SELECT, IT_REJECT, IT_INJECT, IT_SORT_BY, IT_MIN_BY, IT_MAX_BY,
       IT_GROUP_BY, IT_SUM, IT_COUNT, IT_ANY, IT_ALL, IT_FIND };

/* kinds whose block must produce a value: break / next are not supported inside them */
static int kind_is_value(int kind) { return kind != IT_EACH && kind != IT_EACH_IDX && kind != IT_EACH_OBJ; }

typedef struct {
    int is_arr;    /* Array: index loop over carm_rt_len / carm_rt_index */
    int generic;   /* Hash or dynamic value: carm_rt_iter_len / carm_rt_iter_at (array or hash decided at run time) */
    ty_t ty;       /* static type of the receiver */
    val_t recv;    /* the collection, or the receiver integer */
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

    src_t prepared = *src;
    if (src->generic && src->ty == TY_ANY) {
        val_t a = rt_call(g, TY_ANY, "carm_rt_iter_prep", src->recv.name);
        prepared.recv = a;
        src = &prepared;
    }

    char pn[4][64];
    int np = blk_params(g, blk, pn, 4);
    if (np < 0 || g->failed) return nil_val();

    val_t res = nil_val(), res2 = nil_val(), memo = nil_val();
    int acc_slot = -1, rslot = -1;
    char accname[32], rname[32];
    int keyed = kind == IT_SORT_BY || kind == IT_MIN_BY || kind == IT_MAX_BY || kind == IT_GROUP_BY;
    if (kind == IT_MAP || kind == IT_SUM || keyed) res = rt_call(g, TY_ARR, "carm_rt_arr_new", "0");
    if (keyed) res2 = rt_call(g, TY_ARR, "carm_rt_arr_new", "0");
    if (kind == IT_SELECT || kind == IT_REJECT || kind == IT_COUNT) {
        if (src->generic && kind != IT_COUNT) res = rt_call(g, src->ty == TY_HASH ? TY_HASH : TY_ANY, "carm_rt_new_like", src->recv.name);
        else res = rt_call(g, TY_ARR, "carm_rt_arr_new", "0");
    }
    if (kind == IT_INJECT) {
        val_t init = gen_expr(g, init_node, 1);
        if (g->failed) return init;
        if (init.ty == TY_NIL) init = mkval(TY_ANY, "8");
        if (!HAS_VALUE(init.ty)) return fail_at(g, init_node, "unsupported initial value of inject");
        snprintf(accname, sizeof accname, ".acc%d", id);
        acc_slot = bind_var(g, accname, init);
    }
    if (kind == IT_EACH_OBJ) {
        memo = gen_expr(g, init_node, 1);
        if (g->failed) return memo;
        if (memo.ty == TY_NIL) memo = mkval(TY_ANY, "8");
        if (!HAS_VALUE(memo.ty)) return fail_at(g, init_node, "unsupported object for each_with_object");
    }
    if (kind == IT_ANY || kind == IT_ALL || kind == IT_FIND) {
        snprintf(rname, sizeof rname, ".r%d", id);
        if (kind == IT_FIND) rslot = bind_var(g, rname, mkval(TY_ANY, "8"));
        else rslot = bind_var(g, rname, bool_const(g, kind == IT_ALL));
    }
    char cname[32];
    snprintf(cname, sizeof cname, ".i%d", id);
    int cslot = bind_var(g, cname, mkval(TY_INT, "0"));
    if (g->failed) return nil_val();

    E(g, "  br %s()\n%s():\n", lc, lc);
    val_t i = load_var(g, cslot, TY_INT);
    int cm = tmp(g);
    if (src->is_arr || src->generic) {
        val_t len = rt_call(g, TY_INT, src->generic ? "carm_rt_iter_len" : "carm_rt_len", src->recv.name);
        E(g, "  %%t%d = slt.i64 %s, %s\n", cm, i.name, len.name);
    } else {
        E(g, "  %%t%d = slt.i64 %s, %s\n", cm, i.name, src->count.name);
    }
    E(g, "  brif %%t%d, %s(), %s()\n%s():\n", cm, lb, lx, lb);

    val_t elem;
    if (src->generic) {
        char args[110];
        snprintf(args, sizeof args, "%s, %s", src->recv.name, i.name);
        elem = rt_call(g, TY_ANY, "carm_rt_iter_at", args);
    } else if (src->is_arr) {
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

    val_t bargs[4];
    int nb = 1;
    bargs[0] = elem;
    if (kind == IT_EACH_IDX) { bargs[1] = i; nb = 2; }
    else if (kind == IT_INJECT) {
        bargs[0] = load_var(g, acc_slot, f->vars[acc_slot].ty);
        bargs[1] = elem;
        nb = 2;
    } else if (kind == IT_EACH_OBJ) {
        bargs[1] = memo;
        nb = 2;
    } else if (np >= 2 && elem.ty == TY_ANY) {
        /* |a, b| over an element that is an array (or a hash pair) takes it apart */
        nb = np;
        for (int j = 0; j < np; j++) {
            char sargs[110];
            snprintf(sargs, sizeof sargs, "%s, %d", elem.name, j);
            bargs[j] = rt_call(g, TY_ANY, "carm_rt_splat", sargs);
        }
    }

    unsigned char d0[MAXV];
    snapshot(f, d0);
    loop_t *lpp = &f->loops[f->nloops++];
    snprintf(lpp->brk, sizeof lpp->brk, "%s", lx);
    snprintf(lpp->nxt, sizeof lpp->nxt, "%s", li);
    lpp->brk_used = lpp->nxt_used = 0;
    lpp->kind = kind_is_value(kind);
    int floor_saved = f->loop_floor;
    val_t v = run_block(g, blk, bargs, nb, kind_is_value(kind));
    f->loop_floor = floor_saved;
    f->nloops--;
    int nxt_used = lpp->nxt_used;
    if (g->failed) return nil_val();

    int reach_li = 0;
    if (!f->dead) {
        reach_li = 1;
        char op[48], args[110];
        if (kind == IT_MAP || kind == IT_SUM || keyed) {
            to_any(g, v, op, sizeof op);
            snprintf(args, sizeof args, "%s, %s", res.name, op);
            rt_call(g, TY_ARR, "carm_rt_arr_push", args);
            if (keyed) {
                to_any(g, elem, op, sizeof op);
                snprintf(args, sizeof args, "%s, %s", res2.name, op);
                rt_call(g, TY_ARR, "carm_rt_arr_push", args);
            }
            E(g, "  br %s()\n", li);
        } else if (kind == IT_SELECT || kind == IT_REJECT || kind == IT_COUNT || kind == IT_ANY || kind == IT_ALL || kind == IT_FIND) {
            cond_t c = to_cond(g, v);
            int truthy_acts = kind != IT_REJECT && kind != IT_ALL; /* the action happens when the block value is truthy */
            int always = truthy_acts ? c.kind == 1 : c.kind == 2;
            int never = truthy_acts ? c.kind == 2 : c.kind == 1;
            if (never) {
                E(g, "  br %s()\n", li);
            } else {
                if (!always) {
                    if (truthy_acts) branch(g, c, lp, li); else branch(g, c, li, lp);
                    E(g, "%s():\n", lp);
                }
                if (kind == IT_SELECT || kind == IT_REJECT || kind == IT_COUNT) {
                    to_any(g, elem, op, sizeof op);
                    snprintf(args, sizeof args, "%s, %s", res.name, op);
                    rt_call(g, TY_ANY, "carm_rt_collect", args);
                    E(g, "  br %s()\n", li);
                } else {
                    val_t nv;
                    if (kind == IT_ANY) nv = bool_const(g, 1);
                    else if (kind == IT_ALL) nv = bool_const(g, 0);
                    else nv = box_val(g, elem);
                    store_var(g, rslot, nv);
                    lpp->brk_used = 1;
                    E(g, "  br %s()\n", lx);
                }
            }
        } else if (kind == IT_INJECT) {
            if (v.ty == TY_NIL) v = mkval(TY_ANY, "8");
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

    char a2[110];
    switch (kind) {
    case IT_EACH:
    case IT_EACH_IDX: return src->range_lit ? nil_val() : src->recv;
    case IT_EACH_OBJ: return memo;
    case IT_INJECT: return load_var(g, acc_slot, f->vars[acc_slot].ty);
    case IT_SELECT:
    case IT_REJECT: return res;
    case IT_COUNT: return rt_call(g, TY_INT, "carm_rt_len", res.name);
    case IT_SORT_BY:
        snprintf(a2, sizeof a2, "%s, %s", res2.name, res.name);
        return rt_call(g, TY_ARR, "carm_rt_sort_by", a2);
    case IT_MIN_BY:
    case IT_MAX_BY:
        snprintf(a2, sizeof a2, "%s, %s, %d", res2.name, res.name, kind == IT_MAX_BY ? 1 : 0);
        return rt_call(g, TY_ANY, "carm_rt_minmax_by", a2);
    case IT_GROUP_BY:
        snprintf(a2, sizeof a2, "%s, %s", res2.name, res.name);
        return rt_call(g, TY_HASH, "carm_rt_group_by", a2);
    case IT_SUM: {
        val_t nm = sym_value(g, "sum", 3);
        snprintf(a2, sizeof a2, "%s, %s", res.name, nm.name);
        return rt_call(g, TY_ANY, "carm_rt_send0", a2);
    }
    case IT_ANY:
    case IT_ALL: return load_var(g, rslot, TY_BOOL);
    case IT_FIND: return load_var(g, rslot, TY_ANY);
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
        if (args[i].ty == TY_NIL) args[i] = mkval(TY_ANY, "8");
        if (!HAS_VALUE(args[i].ty)) return fail_at(g, c->arguments->arguments.nodes[i], "unsupported method argument");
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
    else if (strcmp(name, "each_pair") == 0) kind = IT_EACH;
    else if (strcmp(name, "each_with_object") == 0) kind = IT_EACH_OBJ;
    else if (strcmp(name, "find_all") == 0) kind = IT_SELECT;
    else if (strcmp(name, "sort_by") == 0) kind = IT_SORT_BY;
    else if (strcmp(name, "min_by") == 0) kind = IT_MIN_BY;
    else if (strcmp(name, "max_by") == 0) kind = IT_MAX_BY;
    else if (strcmp(name, "group_by") == 0) kind = IT_GROUP_BY;
    else if (strcmp(name, "sum") == 0) kind = IT_SUM;
    else if (strcmp(name, "count") == 0) kind = IT_COUNT;
    else if (strcmp(name, "any?") == 0) kind = IT_ANY;
    else if (strcmp(name, "all?") == 0) kind = IT_ALL;
    else if (strcmp(name, "find") == 0 || strcmp(name, "detect") == 0) kind = IT_FIND;

    const pm_node_t *init = NULL;
    if (kind == IT_INJECT || kind == IT_EACH_OBJ) {
        if (argc != 1) return unsupported(g, n, "this iterator needs exactly one argument (inject: an initial value)");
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
    if (r.ty != TY_ARR && r.ty != TY_ANY && r.ty != TY_HASH) return fail_at(g, n, "this iterator needs an Array, a Hash or a range of Integers (unsupported)");
    src.ty = r.ty;
    src.recv = r;
    if (r.ty == TY_ARR) src.is_arr = 1;
    else src.generic = 1;
    return gen_iter(g, n, blk, kind, &src, init);
}

/* ---------- classes ---------- */

/* an array of dynamic values on the stack; returns the SSA name of its address */
static val_t argv_array(gen_t *g, int n, char (*vals)[48]) {
    fn_t *f = g->cur;
    char name[32];
    snprintf(name, sizeof name, ".argv%d", lbl(g));
    int slot = var_add(f, name, TY_ANY);
    if (slot < 0) return fail_msg(g, "too many local variables");
    f->vars[slot].size = 8 * (n > 0 ? n : 1);
    f->defd[slot] = 1;
    int p = tmp(g);
    E(g, "  %%t%d = slotaddr %d\n", p, slot);
    for (int i = 0; i < n; i++) {
        if (i == 0) {
            E(g, "  store.i64 %%t%d, %s\n", p, vals[i]);
        } else {
            int q = tmp(g);
            E(g, "  %%t%d = ptradd %%t%d, %d\n  store.i64 %%t%d, %s\n", q, p, 8 * i, q, vals[i]);
        }
    }
    return mkval(TY_NIL, "%%t%d", p);
}

static val_t self_value(gen_t *g, const pm_node_t *at) {
    fn_t *f = g->cur;
    int slot = var_find(f, "self");
    if (slot < 0) return fail_at(g, at, "self / instance variables are only available inside methods of a class (unsupported here)");
    return load_var(g, slot, TY_ANY);
}

static val_t const_value(gen_t *g, const char *key) {
    val_t sym = sym_value(g, key, strlen(key));
    return rt_call(g, TY_ANY, "carm_rt_const_get", sym.name);
}

/* name of a constant as seen from the current code: constants of the enclosing class (and its ancestors) first */
static void const_key(gen_t *g, const char *name, char *out, size_t cap) {
    fn_t *f = g->cur;
    if (f->has_self) {
        cls_t *owner = cls_const_owner(g, f->owner, name);
        if (owner) { snprintf(out, cap, "%s::%s", owner->name, name); return; }
    }
    snprintf(out, cap, "%s", name);
}

static void bind_method_params(gen_t *g, fn_t *f) {
    const pm_def_node_t *d = f->def;
    const pm_parameters_node_t *ps = d->parameters;
    int nreq = ps ? (int)ps->requireds.size : 0, nopt = ps ? (int)ps->optionals.size : 0;
    bind_var(g, "self", mkval(TY_ANY, "%%a0"));
    for (int i = 0; i < nreq && !g->failed; i++) {
        char pname[64], incoming[16];
        text_of(g, ps->requireds.nodes[i]->location, pname, sizeof pname);
        snprintf(incoming, sizeof incoming, "%%a%d", i + 1);
        bind_var(g, pname, mkval(TY_ANY, "%s", incoming));
    }
    int slots[8];
    for (int j = 0; j < nopt && !g->failed; j++) {
        const pm_optional_parameter_node_t *op = (const pm_optional_parameter_node_t *)ps->optionals.nodes[j];
        char pname[64], incoming[16];
        text_of(g, op->name_loc, pname, sizeof pname);
        snprintf(incoming, sizeof incoming, "%%a%d", nreq + 1 + j);
        slots[j] = bind_var(g, pname, mkval(TY_ANY, "%s", incoming));
    }
    /* a missing optional argument arrives as the "undefined" marker: compute its default value */
    for (int j = 0; j < nopt && !g->failed; j++) {
        const pm_optional_parameter_node_t *op = (const pm_optional_parameter_node_t *)ps->optionals.nodes[j];
        val_t cur = load_var(g, slots[j], TY_ANY);
        int id = lbl(g), c = tmp(g);
        E(g, "  %%t%d = eq.i64 %s, 24\n  brif %%t%d, Od%d(), Oe%d()\nOd%d():\n", c, cur.name, c, id, id, id);
        val_t dv = gen_expr(g, op->value, 1);
        if (g->failed) return;
        dv = box_val(g, dv);
        store_var(g, slots[j], dv);
        E(g, "  br Oe%d()\nOe%d():\n", id, id);
    }
}

/* finds or compiles the function for a method of a user-defined class */
static fn_t *method_get(gen_t *g, cls_t *ci, const char *mname, int singleton, const pm_def_node_t *d) {
    for (int i = 0; i < g->nmfns; i++) {
        fn_t *m = g->mfns[i];
        if (m->def == d) return m;
    }
    if (g->nfns >= MAXFN || g->nmfns >= 512) { fail_msg(g, "too many methods"); return NULL; }
    const pm_parameters_node_t *ps = d->parameters;
    int nreq = ps ? (int)ps->requireds.size : 0, nopt = ps ? (int)ps->optionals.size : 0;
    fn_t *f = calloc(1, sizeof *f);
    if (!f) { fprintf(stderr, "carm: out of memory\n"); exit(1); }
    snprintf(f->name, sizeof f->name, "%s", mname);
    char mg[96];
    mangle(mname, mg, sizeof mg);
    snprintf(f->ir, sizeof f->ir, "c%s_%s_%s", singleton ? "s" : "", ci->name, mg);
    f->def = d;
    f->has_self = 1;
    f->singleton = singleton;
    snprintf(f->owner, sizeof f->owner, "%s", ci->name);
    f->nchain = 1;
    f->nparams = 1 + nreq + nopt;
    for (int i = 0; i < f->nparams && i < MAXPARAM; i++) f->argty[i] = TY_ANY;
    f->ret_widen = 1;
    g->fns[g->nfns++] = f;
    g->mfns[g->nmfns++] = f;
    compile_fn(g, f);
    return f;
}

static int gen_method_def(gen_t *g, cls_t *ci, val_t cls, const pm_def_node_t *d) {
    char name[64];
    text_of(g, d->name_loc, name, sizeof name);
    int singleton = d->receiver != NULL;
    fn_t *mf = method_get(g, ci, name, singleton, d);
    if (!mf || g->failed) return 0;
    const pm_parameters_node_t *ps = d->parameters;
    int nreq = ps ? (int)ps->requireds.size : 0, nopt = ps ? (int)ps->optionals.size : 0;
    int p = tmp(g);
    E(g, "  %%t%d = globaladdr @m_%s\n", p, mf->ir);
    val_t sym = sym_value(g, name, strlen(name));
    char args[200];
    snprintf(args, sizeof args, "%s, %s, %%t%d, %d, %d", cls.name, sym.name, p, nreq, nreq + nopt);
    rt_call(g, TY_ANY, singleton ? "carm_rt_def_smethod" : "carm_rt_def_method", args);
    return 1;
}

static val_t gen_class_def(gen_t *g, const pm_node_t *n) {
    fn_t *f = g->cur;
    if (!f->is_main || f->cur_inl != 0 || f->nchain != 1) return unsupported(g, n, "class definition inside a method or block");
    pm_class_node_t view;
    const pm_class_node_t *cn = (const pm_class_node_t *)n;
    int is_module = n->type == PM_MODULE_NODE;
    if (is_module) {
        const pm_module_node_t *mn = (const pm_module_node_t *)n;
        memset(&view, 0, sizeof view);
        view.constant_path = mn->constant_path;
        view.body = mn->body;
        cn = &view;
    }
    char name[64], supname[64] = "";
    text_of(g, cn->constant_path->location, name, sizeof name);
    cls_t *ci = cls_find(g, name);
    if (!ci) return fail_msg(g, "internal error: class was not registered");
    val_t nm = sym_value(g, name, strlen(name));
    char supb[48] = "8";
    if (cn->superclass) {
        text_of(g, cn->superclass->location, supname, sizeof supname);
        val_t sv = const_value(g, supname);
        snprintf(supb, sizeof supb, "%s", sv.name);
    }
    char args[110];
    snprintf(args, sizeof args, "%s, %s", nm.name, supb);
    val_t cls = rt_call(g, TY_ANY, is_module ? "carm_rt_module_open" : "carm_rt_class_open", is_module ? nm.name : args);
    if (!cn->body) return nil_val();
    const pm_statements_node_t *st = (const pm_statements_node_t *)cn->body;
    for (uint32_t i = 0; i < st->body.size && !g->failed; i++) {
        const pm_node_t *s = st->body.nodes[i];
        if (s->type == PM_DEF_NODE) {
            gen_method_def(g, ci, cls, (const pm_def_node_t *)s);
        } else if (s->type == PM_CALL_NODE && !((const pm_call_node_t *)s)->receiver) {
            const pm_call_node_t *cc = (const pm_call_node_t *)s;
            char mn[32];
            text_of(g, cc->message_loc, mn, sizeof mn);
            int reader = strcmp(mn, "attr_reader") == 0 || strcmp(mn, "attr_accessor") == 0;
            int writer = strcmp(mn, "attr_writer") == 0 || strcmp(mn, "attr_accessor") == 0;
            if (reader || writer) {
                for (uint32_t k = 0; cc->arguments && k < cc->arguments->arguments.size && !g->failed; k++) {
                    const pm_symbol_node_t *sy = (const pm_symbol_node_t *)cc->arguments->arguments.nodes[k];
                    char an[64], iv[66], wn[66];
                    snprintf(an, sizeof an, "%.*s", (int)pm_string_length(&sy->unescaped), (const char *)pm_string_source(&sy->unescaped));
                    snprintf(iv, sizeof iv, "@%s", an);
                    snprintf(wn, sizeof wn, "%s=", an);
                    int id = ivar_id(g, iv);
                    if (reader) {
                        val_t sv = sym_value(g, an, strlen(an));
                        snprintf(args, sizeof args, "%s, %s, 2, %d", cls.name, sv.name, id);
                        rt_call(g, TY_ANY, "carm_rt_attr", args);
                    }
                    if (writer) {
                        val_t sv = sym_value(g, wn, strlen(wn));
                        snprintf(args, sizeof args, "%s, %s, 3, %d", cls.name, sv.name, id);
                        rt_call(g, TY_ANY, "carm_rt_attr", args);
                    }
                }
            } else if (strcmp(mn, "private") == 0 || strcmp(mn, "public") == 0 || strcmp(mn, "protected") == 0) {
                /* visibility is not enforced; `private def x ... end` still defines the method */
                for (uint32_t k = 0; cc->arguments && k < cc->arguments->arguments.size && !g->failed; k++) {
                    const pm_node_t *a = cc->arguments->arguments.nodes[k];
                    if (a->type == PM_DEF_NODE) gen_method_def(g, ci, cls, (const pm_def_node_t *)a);
                }
            } else if (strcmp(mn, "include") == 0) {
                for (uint32_t k = 0; cc->arguments && k < cc->arguments->arguments.size && !g->failed; k++) {
                    char in[64];
                    text_of(g, cc->arguments->arguments.nodes[k]->location, in, sizeof in);
                    val_t mv = const_value(g, in);
                    snprintf(args, sizeof args, "%s, %s", cls.name, mv.name);
                    rt_call(g, TY_ANY, "carm_rt_include", args);
                }
            } else {
                gen_expr(g, s, 0);
            }
        } else if (s->type == PM_CONSTANT_WRITE_NODE) {
            const pm_constant_write_node_t *cw = (const pm_constant_write_node_t *)s;
            char cname[64], key[140];
            text_of(g, cw->name_loc, cname, sizeof cname);
            snprintf(key, sizeof key, "%s::%s", name, cname);
            val_t v = gen_expr(g, cw->value, 1);
            if (g->failed) break;
            char vb[48], a2[110];
            to_any(g, v, vb, sizeof vb);
            val_t ks = sym_value(g, key, strlen(key));
            snprintf(a2, sizeof a2, "%s, %s", ks.name, vb);
            rt_call(g, TY_ANY, "carm_rt_const_set", a2);
        } else {
            gen_expr(g, s, 0);
        }
    }
    return nil_val();
}

/* @x, @x = v, @x += v, @x ||= v */
static val_t ivar_get(gen_t *g, const pm_node_t *at, const char *name) {
    val_t self = self_value(g, at);
    if (g->failed) return self;
    char args[110];
    snprintf(args, sizeof args, "%s, %d", self.name, ivar_id(g, name));
    return rt_call(g, TY_ANY, "carm_rt_ivar_get", args);
}

static val_t ivar_set(gen_t *g, const pm_node_t *at, const char *name, val_t v) {
    val_t self = self_value(g, at);
    if (g->failed) return self;
    char vb[48], args[170];
    to_any(g, v, vb, sizeof vb);
    snprintf(args, sizeof args, "%s, %d, %s", self.name, ivar_id(g, name), vb);
    return rt_call(g, TY_ANY, "carm_rt_ivar_set", args);
}

static int op_index(const char *op) {
    static const char *names[] = { "+", "-", "*", "/", "%", NULL };
    for (int i = 0; names[i]; i++) if (strcmp(op, names[i]) == 0) return i;
    return -1;
}

static val_t gen_binop(gen_t *g, const pm_node_t *n, int k, val_t a, val_t b);

/* r.name(args) with already boxed arguments */
static val_t send_boxed(gen_t *g, const char *rb, const char *name, int argc, char (*ab)[48]) {
    val_t nm = sym_value(g, name, strlen(name));
    char args[260];
    if (argc == 0) snprintf(args, sizeof args, "%s, %s", rb, nm.name);
    else if (argc == 1) snprintf(args, sizeof args, "%s, %s, %s", rb, nm.name, ab[0]);
    else snprintf(args, sizeof args, "%s, %s, %s, %s", rb, nm.name, ab[0], ab[1]);
    return rt_call(g, TY_ANY, argc == 0 ? "carm_rt_send0" : argc == 1 ? "carm_rt_send1" : "carm_rt_send2", args);
}

/* super / super(args) */
static val_t gen_super(gen_t *g, const pm_node_t *n) {
    fn_t *f = g->cur;
    if (!f->has_self) return unsupported(g, n, "super outside a method of a class");
    if (n->type == PM_SUPER_NODE ? ((const pm_super_node_t *)n)->block != NULL : ((const pm_forwarding_super_node_t *)n)->block != NULL)
        return unsupported(g, n, "super with a block");
    val_t self = self_value(g, n);
    if (g->failed) return self;
    char vals[8][48];
    int argc = 0;
    if (n->type == PM_SUPER_NODE) {
        const pm_arguments_node_t *a = ((const pm_super_node_t *)n)->arguments;
        for (uint32_t i = 0; a && i < a->arguments.size; i++) {
            if (argc >= 8) return unsupported(g, n, "super with more than 8 arguments");
            val_t v = gen_expr(g, a->arguments.nodes[i], 1);
            if (g->failed) return v;
            if (!HAS_VALUE(v.ty) && v.ty != TY_NIL) return fail_at(g, n, "unsupported argument");
            to_any(g, v, vals[argc++], 48);
        }
    } else {
        /* bare `super` passes the method's own parameters along */
        const pm_parameters_node_t *ps = f->def->parameters;
        uint32_t nreq = ps ? ps->requireds.size : 0, nopt = ps ? ps->optionals.size : 0;
        for (uint32_t i = 0; i < nreq + nopt; i++) {
            char pname[64];
            if (i < nreq) text_of(g, ps->requireds.nodes[i]->location, pname, sizeof pname);
            else text_of(g, ((const pm_optional_parameter_node_t *)ps->optionals.nodes[i - nreq])->name_loc, pname, sizeof pname);
            int slot = var_find(f, pname);
            if (slot < 0) return fail_at(g, n, "super: parameter not found");
            val_t pv = load_var(g, slot, f->vars[slot].ty);
            to_any(g, pv, vals[argc++], 48);
        }
    }
    val_t owner = const_value(g, f->owner);
    val_t mname = sym_value(g, f->name, strlen(f->name));
    val_t av = argv_array(g, argc, vals);
    char args[320];
    snprintf(args, sizeof args, "%s, %s, %s, %d, %s", owner.name, self.name, mname.name, argc, av.name);
    return rt_call(g, TY_ANY, "carm_rt_super", args);
}

/* recv.attr += v, recv.attr ||= v */
static val_t gen_call_op_write(gen_t *g, const pm_node_t *n) {
    fn_t *f = g->cur;
    int is_or = n->type == PM_CALL_OR_WRITE_NODE;
    const pm_node_t *recv, *value;
    pm_location_t mloc;
    char op[16] = "";
    if (is_or) {
        const pm_call_or_write_node_t *w = (const pm_call_or_write_node_t *)n;
        recv = w->receiver; value = w->value; mloc = w->message_loc;
    } else {
        const pm_call_operator_write_node_t *w = (const pm_call_operator_write_node_t *)n;
        recv = w->receiver; value = w->value; mloc = w->message_loc;
        text_of(g, w->binary_operator_loc, op, sizeof op);
        size_t l = strlen(op);
        if (l > 0 && op[l - 1] == '=') op[l - 1] = 0;
    }
    if (!recv) return unsupported(g, n, "attribute assignment without a receiver");
    char name[64], setter[66];
    text_of(g, mloc, name, sizeof name);
    snprintf(setter, sizeof setter, "%s=", name);
    val_t r = gen_expr(g, recv, 1);
    if (g->failed) return r;
    char rb[48], ab[2][48];
    to_any(g, r, rb, sizeof rb);
    val_t cur = send_boxed(g, rb, name, 0, ab);
    if (!is_or) {
        int k = op_index(op);
        if (k < 0) return unsupported(g, n, "compound assignment operator");
        val_t rhs = gen_expr(g, value, 1);
        if (g->failed) return rhs;
        val_t res = gen_binop(g, n, k, cur, rhs);
        if (g->failed) return res;
        to_any(g, res, ab[0], 48);
        return send_boxed(g, rb, setter, 1, ab);
    }
    cond_t cd = to_cond(g, cur);
    int id = lbl(g);
    char ls[24], lj[24];
    snprintf(ls, sizeof ls, "Ls%d", id);
    snprintf(lj, sizeof lj, "Lj%d", id);
    E(g, "  brif %s, %s(%s), %s()\n", cd.name, lj, cur.name, ls);
    unsigned char d0[MAXV];
    snapshot(f, d0);
    E(g, "%s():\n", ls);
    val_t nv = gen_expr(g, value, 1);
    if (g->failed) return nv;
    to_any(g, nv, ab[0], 48);
    send_boxed(g, rb, setter, 1, ab);
    E(g, "  br %s(%s)\n", lj, ab[0]);
    memcpy(f->defd, d0, sizeof d0);
    int rr = tmp(g), cp = tmp(g);
    E(g, "%s(%%t%d: i64):\n  %%t%d = add.i64 %%t%d, 0\n", lj, rr, cp, rr);
    return mkval(TY_ANY, "%%t%d", cp);
}

static val_t gen_ivar_or_op_write(gen_t *g, const pm_node_t *n) {
    fn_t *f = g->cur;
    if (n->type == PM_INSTANCE_VARIABLE_WRITE_NODE) {
        const pm_instance_variable_write_node_t *w = (const pm_instance_variable_write_node_t *)n;
        char name[64];
        text_of(g, w->name_loc, name, sizeof name);
        val_t v = gen_expr(g, w->value, 1);
        if (g->failed) return v;
        if (!HAS_VALUE(v.ty) && v.ty != TY_NIL) return fail_at(g, n, "unsupported value in assignment");
        return ivar_set(g, n, name, v);
    }
    if (n->type == PM_INSTANCE_VARIABLE_OPERATOR_WRITE_NODE) {
        const pm_instance_variable_operator_write_node_t *w = (const pm_instance_variable_operator_write_node_t *)n;
        char name[64], op[16];
        text_of(g, w->name_loc, name, sizeof name);
        text_of(g, w->binary_operator_loc, op, sizeof op);
        size_t l = strlen(op);
        if (l > 0 && op[l - 1] == '=') op[l - 1] = 0;
        int k = op_index(op);
        if (k < 0) return unsupported(g, n, "compound assignment operator");
        val_t cur = ivar_get(g, n, name);
        if (g->failed) return cur;
        val_t rhs = gen_expr(g, w->value, 1);
        if (g->failed) return rhs;
        val_t res = gen_binop(g, n, k, cur, rhs);
        if (g->failed) return res;
        return ivar_set(g, n, name, res);
    }
    /* @x ||= v */
    const pm_instance_variable_or_write_node_t *w = (const pm_instance_variable_or_write_node_t *)n;
    char name[64];
    text_of(g, w->name_loc, name, sizeof name);
    val_t cur = ivar_get(g, n, name);
    if (g->failed) return cur;
    cond_t cd = to_cond(g, cur);
    int id = lbl(g);
    char ls[24], lj[24];
    snprintf(ls, sizeof ls, "Ls%d", id);
    snprintf(lj, sizeof lj, "Lj%d", id);
    E(g, "  brif %s, %s(%s), %s()\n", cd.name, lj, cur.name, ls);
    unsigned char d0[MAXV];
    snapshot(f, d0);
    E(g, "%s():\n", ls);
    val_t nv = gen_expr(g, w->value, 1);
    if (g->failed) return nv;
    val_t stored = ivar_set(g, n, name, nv);
    E(g, "  br %s(%s)\n", lj, stored.name);
    memcpy(f->defd, d0, sizeof d0);
    int rr = tmp(g), cp = tmp(g);
    E(g, "%s(%%t%d: i64):\n  %%t%d = add.i64 %%t%d, 0\n", lj, rr, cp, rr);
    return mkval(TY_ANY, "%%t%d", cp);
}

static const char *OPS[] = { "+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", "**", NULL };
static const char *DYN_OP[] = { "carm_rt_add", "carm_rt_sub", "carm_rt_mul", "carm_rt_div", "carm_rt_mod", "carm_rt_eq",
                                "carm_rt_ne", "carm_rt_lt", "carm_rt_le", "carm_rt_gt", "carm_rt_ge", "carm_rt_pow" };

static val_t bool_of_value(gen_t *g, val_t v) {
    int b = tmp(g);
    E(g, "  %%t%d = ne.i64 %s, 0\n", b, v.name);
    return mkval(TY_BOOL, "%%t%d", b);
}

static val_t gen_binop(gen_t *g, const pm_node_t *n, int k, val_t a, val_t b) {
    int eq = (k == 5 || k == 6);
    if (k == 11) {
        /* Integer power through the runtime; the result is unboxed again when both sides are Integers */
        if (!HAS_VALUE(a.ty) || !HAS_VALUE(b.ty)) return fail_at(g, n, "operand types are not supported for ** (unsupported)");
        char xa[48], xb[48], pargs[110];
        to_any(g, a, xa, sizeof xa);
        to_any(g, b, xb, sizeof xb);
        snprintf(pargs, sizeof pargs, "%s, %s", xa, xb);
        val_t pr = rt_call(g, TY_ANY, "carm_rt_pow", pargs);
        if (a.ty == TY_INT && b.ty == TY_INT) return rt_call(g, TY_INT, "carm_rt_unbox", pr.name);
        return pr;
    }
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
    return (k >= 5 && k <= 10) ? bool_of_value(g, r) : r;
}

static val_t gen_index_write(gen_t *g, const pm_node_t *n) {
    fn_t *f = g->cur;
    int is_or = n->type == PM_INDEX_OR_WRITE_NODE;
    const pm_node_t *recv;
    const pm_arguments_node_t *args;
    const pm_node_t *value;
    char op[16] = "";
    if (is_or) {
        const pm_index_or_write_node_t *w = (const pm_index_or_write_node_t *)n;
        recv = w->receiver; args = w->arguments; value = w->value;
    } else {
        const pm_index_operator_write_node_t *w = (const pm_index_operator_write_node_t *)n;
        recv = w->receiver; args = w->arguments; value = w->value;
        text_of(g, w->binary_operator_loc, op, sizeof op);
        size_t l = strlen(op);
        if (l > 0 && op[l - 1] == '=') op[l - 1] = 0;
    }
    if (!args || args->arguments.size != 1) return unsupported(g, n, "index assignment with several indexes");
    val_t r = gen_expr(g, recv, 1);
    if (g->failed) return r;
    if (!(r.ty == TY_ARR || r.ty == TY_HASH || r.ty == TY_ANY)) return fail_at(g, n, "indexed assignment needs an Array or Hash (unsupported)");
    val_t idx = gen_expr(g, args->arguments.nodes[0], 1);
    if (g->failed) return idx;
    if (!HAS_VALUE(idx.ty) && idx.ty != TY_NIL) return fail_at(g, n, "unsupported index");
    char ib[48], a1[110], a3[170];
    to_any(g, idx, ib, sizeof ib);
    snprintf(a1, sizeof a1, "%s, %s", r.name, ib);
    val_t cur = rt_call(g, TY_ANY, "carm_rt_index", a1);
    if (!is_or) {
        int k = -1;
        for (int i = 0; i < 5; i++) if (strcmp(op, OPS[i]) == 0) k = i;
        if (k < 0) return unsupported(g, n, "compound assignment operator");
        val_t rhs = gen_expr(g, value, 1);
        if (g->failed) return rhs;
        val_t res = gen_binop(g, n, k, cur, rhs);
        if (g->failed) return res;
        char rb[48];
        to_any(g, res, rb, sizeof rb);
        snprintf(a3, sizeof a3, "%s, %s, %s", r.name, ib, rb);
        return rt_call(g, TY_ANY, "carm_rt_index_set", a3);
    }
    cond_t c = to_cond(g, cur);
    int id = lbl(g);
    char ls[24], lj[24];
    snprintf(ls, sizeof ls, "Ls%d", id);
    snprintf(lj, sizeof lj, "Lj%d", id);
    E(g, "  brif %s, %s(%s), %s()\n", c.name, lj, cur.name, ls);
    unsigned char d0[MAXV];
    snapshot(f, d0);
    E(g, "%s():\n", ls);
    val_t nv = gen_expr(g, value, 1);
    if (g->failed) return nv;
    if (!HAS_VALUE(nv.ty) && nv.ty != TY_NIL) return fail_at(g, n, "unsupported value");
    char vb[48];
    to_any(g, nv, vb, sizeof vb);
    snprintf(a3, sizeof a3, "%s, %s, %s", r.name, ib, vb);
    rt_call(g, TY_ANY, "carm_rt_index_set", a3);
    E(g, "  br %s(%s)\n", lj, vb);
    memcpy(f->defd, d0, sizeof d0);
    int rr = tmp(g), cp = tmp(g);
    E(g, "%s(%%t%d: i64):\n  %%t%d = add.i64 %%t%d, 0\n", lj, rr, cp, rr);
    return mkval(TY_ANY, "%%t%d", cp);
}

static val_t range_array(gen_t *g, const pm_node_t *at, const pm_range_node_t *rg) {
    if (!rg->left || !rg->right) return unsupported(g, at, "endless / beginless range");
    val_t lo = gen_expr(g, rg->left, 1);
    if (g->failed) return lo;
    val_t hi = gen_expr(g, rg->right, 1);
    if (g->failed) return hi;
    if (lo.ty != TY_INT || hi.ty != TY_INT) return fail_at(g, at, "only ranges of Integers are supported");
    char a[48], b[48], args[170];
    to_any(g, lo, a, sizeof a);
    to_any(g, hi, b, sizeof b);
    snprintf(args, sizeof args, "%s, %s, %d", a, b, (rg->base.flags & PM_RANGE_FLAGS_EXCLUDE_END) ? 1 : 0);
    return rt_call(g, TY_ARR, "carm_rt_range_a", args);
}

static val_t send_boxed(gen_t *g, const char *rb, const char *name, int argc, char (*ab)[48]);
static val_t argv_array(gen_t *g, int n, char (*vals)[48]);

/* recv.name(args): dispatched by name at run time */
static val_t gen_send(gen_t *g, const pm_node_t *n, val_t r, const char *name, const pm_call_node_t *c, uint32_t argc) {
    if (argc > 8) return unsupported(g, n, "method call with more than 8 arguments");
    if (!HAS_VALUE(r.ty) && r.ty != TY_NIL) return fail_at(g, n, "unsupported receiver");
    char rb[48], ab[8][48];
    to_any(g, r, rb, sizeof rb);
    for (uint32_t i = 0; i < argc; i++) {
        val_t v = gen_expr(g, c->arguments->arguments.nodes[i], 1);
        if (g->failed) return v;
        if (!HAS_VALUE(v.ty) && v.ty != TY_NIL) return fail_at(g, c->arguments->arguments.nodes[i], "unsupported argument");
        to_any(g, v, ab[i], sizeof ab[i]);
    }
    if (argc <= 2) return send_boxed(g, rb, name, (int)argc, ab);
    val_t nm = sym_value(g, name, strlen(name));
    val_t av = argv_array(g, (int)argc, ab);
    char args[200];
    snprintf(args, sizeof args, "%s, %s, %u, %s", rb, nm.name, argc, av.name);
    return rt_call(g, TY_ANY, "carm_rt_sendv", args);
}

static int class_code(const char *cn) {
    static const char *names[] = { "Integer", "Numeric", "String", "Array", "Hash", "Symbol", "NilClass", "TrueClass", "FalseClass", "Object", "Comparable", "Enumerable", NULL };
    for (int i = 0; names[i]; i++) if (strcmp(cn, names[i]) == 0) return i + 1;
    if (strcmp(cn, "Float") == 0 || strcmp(cn, "Range") == 0 || strcmp(cn, "Proc") == 0) return 99; /* no such values exist here */
    return 0;
}

/* the test of one `when` condition against the case subject: a Bool value */
static val_t when_test(gen_t *g, const pm_node_t *cond, val_t subj, int has_subj) {
    if (!has_subj) {
        val_t v = gen_expr(g, cond, 1);
        if (g->failed) return v;
        cond_t c = to_cond(g, v);
        if (c.kind == 1) return bool_const(g, 1);
        if (c.kind == 2) return bool_const(g, 0);
        return mkval(TY_BOOL, "%s", c.name);
    }
    if (cond->type == PM_SPLAT_NODE) return unsupported(g, cond, "splat in when");
    const pm_range_node_t *rg = as_range(cond);
    if (rg) {
        if (!rg->left || !rg->right) return unsupported(g, cond, "endless / beginless range in when");
        val_t lo = gen_expr(g, rg->left, 1);
        if (g->failed) return lo;
        val_t hi = gen_expr(g, rg->right, 1);
        if (g->failed) return hi;
        if (lo.ty != TY_INT || hi.ty != TY_INT) return fail_at(g, cond, "only ranges of Integers are supported");
        int excl = (rg->base.flags & PM_RANGE_FLAGS_EXCLUDE_END) ? 1 : 0;
        if (subj.ty == TY_INT) {
            val_t a = compare(g, "sle", lo, subj, 0);
            val_t b = excl ? compare(g, "slt", subj, hi, 0) : compare(g, "sle", subj, hi, 0);
            int t = tmp(g);
            E(g, "  %%t%d = and.i8 %s, %s\n", t, a.name, b.name);
            return mkval(TY_BOOL, "%%t%d", t);
        }
        if (!HAS_VALUE(subj.ty)) return bool_const(g, 0);
        char sb[48], lb[48], hb[48], args[200];
        to_any(g, subj, sb, sizeof sb);
        to_any(g, lo, lb, sizeof lb);
        to_any(g, hi, hb, sizeof hb);
        snprintf(args, sizeof args, "%s, %s, %s, %d", sb, lb, hb, excl);
        return bool_of_value(g, rt_call(g, TY_ANY, "carm_rt_range_eqq", args));
    }
    if (cond->type == PM_CONSTANT_READ_NODE) {
        char cn[32];
        text_of(g, cond->location, cn, sizeof cn);
        int code = class_code(cn);
        if (code == 0) {
            if (!cls_find(g, cn)) return unsupported(g, cond, "class in when (unknown class)");
            val_t cv = const_value(g, cn);
            char sb2[48], args2[110];
            to_any(g, subj, sb2, sizeof sb2);
            snprintf(args2, sizeof args2, "%s, %s", sb2, cv.name);
            return bool_of_value(g, rt_call(g, TY_ANY, "carm_rt_is_a_class", args2));
        }
        char sb[48], args[110];
        to_any(g, subj, sb, sizeof sb);
        snprintf(args, sizeof args, "%s, %d", sb, code);
        return bool_of_value(g, rt_call(g, TY_ANY, "carm_rt_is_a", args));
    }
    val_t cv = gen_expr(g, cond, 1);
    if (g->failed) return cv;
    return gen_binop(g, cond, 5, cv, subj); /* condition === subject is == for literals */
}

static int case_widened(const gen_t *g, const pm_node_t *n) {
    for (int i = 0; i < g->n_case_any; i++) if (g->case_any[i] == n) return 1;
    return 0;
}

static val_t gen_case(gen_t *g, const pm_node_t *n, int want) {
    fn_t *f = g->cur;
    const pm_case_node_t *cn = (const pm_case_node_t *)n;
    int widen = case_widened(g, n);
    int has_subj = cn->predicate != NULL;
    val_t subj = nil_val();
    if (has_subj) {
        subj = gen_expr(g, cn->predicate, 1);
        if (g->failed) return subj;
        if (subj.ty == TY_NIL) subj = mkval(TY_ANY, "8");
        if (!HAS_VALUE(subj.ty)) return fail_at(g, cn->predicate, "unsupported case subject");
    }
    int id = lbl(g);
    char lj[24];
    snprintf(lj, sizeof lj, "Cj%d", id);
    unsigned char d0[MAXV], dacc[MAXV];
    snapshot(f, d0);
    int have_acc = 0;
    ty_t joined = TY_UNKNOWN;
    int live_arms = 0;

    /* finishes an arm: branch to the join block with its value */
#define ARM_END(vexpr) do { \
        val_t av_ = (vexpr); \
        if (!f->dead && !g->failed) { \
            if (widen && want) av_ = box_val(g, av_); \
            ty_t at_ = (want && HAS_VALUE(av_.ty)) ? av_.ty : TY_NIL; \
            if (live_arms > 0 && at_ != joined) { \
                if (widen || g->n_case_any >= 16) { fail_at(g, n, "branches of case have different types (unsupported)"); } \
                else { g->case_any[g->n_case_any++] = n; g->restart = 1; g->failed = 1; } \
            } else { \
                joined = at_; \
                if (at_ != TY_NIL) { char op_[48]; as_i64(g, av_, op_, sizeof op_); E(g, "  br %s(%s)\n", lj, op_); } \
                else E(g, "  br %s()\n", lj); \
                live_arms++; \
                unsigned char dn_[MAXV]; snapshot(f, dn_); \
                if (!have_acc) { memcpy(dacc, dn_, sizeof dacc); have_acc = 1; } \
                else for (int q_ = 0; q_ < MAXV; q_++) dacc[q_] = dacc[q_] && dn_[q_]; \
            } \
        } \
    } while (0)

    for (uint32_t w = 0; w < cn->conditions.size && !g->failed; w++) {
        const pm_node_t *wn = cn->conditions.nodes[w];
        if (wn->type != PM_WHEN_NODE) return unsupported(g, wn, "case clause");
        const pm_when_node_t *wh = (const pm_when_node_t *)wn;
        char lb[32], ln[32];
        snprintf(lb, sizeof lb, "Cw%d_%u", id, w);
        snprintf(ln, sizeof ln, "Cn%d_%u", id, w);
        for (uint32_t k = 0; k < wh->conditions.size && !g->failed; k++) {
            val_t t = when_test(g, wh->conditions.nodes[k], subj, has_subj);
            if (g->failed) break;
            if (k + 1 == wh->conditions.size) {
                E(g, "  brif %s, %s(), %s()\n", t.name, lb, ln);
            } else {
                char lc[32];
                snprintf(lc, sizeof lc, "Cc%d_%u_%u", id, w, k);
                E(g, "  brif %s, %s(), %s()\n%s():\n", t.name, lb, lc, lc);
            }
        }
        if (g->failed) break;
        memcpy(f->defd, d0, sizeof d0);
        f->dead = 0;
        E(g, "%s():\n", lb);
        val_t av = gen_stmts(g, wh->statements, want);
        ARM_END(av);
        E(g, "%s():\n", ln);
    }
    if (g->failed) return nil_val();
    /* the else branch (or nil when nothing matched) */
    memcpy(f->defd, d0, sizeof d0);
    f->dead = 0;
    if (cn->else_clause) {
        val_t av = gen_stmts(g, cn->else_clause->statements, want);
        ARM_END(av);
    } else {
        ARM_END(nil_val());
    }
#undef ARM_END
    if (g->failed) return nil_val();
    if (live_arms == 0) { f->dead = 1; return nil_val(); }
    f->dead = 0;
    memcpy(f->defd, dacc, sizeof dacc);
    if (joined != TY_NIL) {
        int r = tmp(g), cp = tmp(g);
        E(g, "%s(%%t%d: i64):\n  %%t%d = add.i64 %%t%d, 0\n", lj, r, cp, r);
        if (joined == TY_BOOL) {
            int b = tmp(g);
            E(g, "  %%t%d = ne.i64 %%t%d, 0\n", b, cp);
            return mkval(TY_BOOL, "%%t%d", b);
        }
        return mkval(joined, "%%t%d", cp);
    }
    E(g, "%s():\n", lj);
    return nil_val();
}

static int ref_receiver(ty_t t) { return t == TY_STR || t == TY_ARR || t == TY_ANY || t == TY_HASH; }

static val_t gen_call(gen_t *g, const pm_node_t *n) {
    const pm_call_node_t *c = (const pm_call_node_t *)n;
    char name[64];
    text_of(g, c->message_loc, name, sizeof name);
    /* for indexing, the message location covers "[...]" rather than the method name */
    if (name[0] == '[') snprintf(name, sizeof name, "%s", (n->flags & PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE) ? "[]=" : "[]");
    else if ((n->flags & PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE) && c->receiver) {
        size_t nl = strlen(name);
        if (nl + 2 < sizeof name) { name[nl] = '='; name[nl + 1] = 0; }
    }
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;
    if (c->block) return gen_block_call(g, n);

    if (!c->receiver) {
        if (strcmp(name, "puts") == 0) return gen_print(g, c, 1);
        if (strcmp(name, "print") == 0) return gen_print(g, c, 0);
        if (strcmp(name, "raise") == 0) return gen_raise(g, c, n);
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
        fn_t *cf = g->cur;
        /* methods every object / class has: a bare call means self.name */
        static const char *self_builtins[] = { "new", "name", "class", "to_s", "inspect", "itself", "freeze", "frozen?", "nil?", "is_a?", "kind_of?",
                                               "respond_to?", "send", "public_send", "instance_of?", "superclass", NULL };
        int self_builtin = 0;
        for (int sb = 0; self_builtins[sb]; sb++) if (strcmp(self_builtins[sb], name) == 0) self_builtin = 1;
        if (cf->has_self && (self_builtin || cls_has_method(g, cf->owner, name, cf->singleton))) {
            val_t sv = self_value(g, n);
            if (g->failed) return sv;
            return gen_send(g, n, sv, name, c, argc);
        }
        if ((n->flags & PM_CALL_NODE_FLAGS_VARIABLE_CALL) && !def_find(g, name)) {
            char msg[160];
            snprintf(msg, sizeof msg, "undefined local variable or method '%s' (NameError)", name);
            return fail_at(g, n, msg);
        }
        return gen_call_user(g, c, n, name);
    }

    if (c->receiver->type == PM_CONSTANT_READ_NODE) {
        char cn[32];
        text_of(g, c->receiver->location, cn, sizeof cn);
        if (strcmp(cn, "Hash") == 0 && strcmp(name, "new") == 0 && argc <= 1) {
            if (argc == 0) return rt_call(g, TY_HASH, "carm_rt_hash_new", "");
            val_t d = gen_expr(g, c->arguments->arguments.nodes[0], 1);
            if (g->failed) return d;
            char db[48];
            to_any(g, d, db, sizeof db);
            return rt_call(g, TY_HASH, "carm_rt_hash_new_default", db);
        }
        if (strcmp(cn, "Array") == 0 && strcmp(name, "new") == 0 && (argc == 1 || argc == 2)) {
            val_t cnt = gen_expr(g, c->arguments->arguments.nodes[0], 1);
            if (g->failed) return cnt;
            if (cnt.ty != TY_INT) return fail_at(g, n, "Array.new needs an Integer size (unsupported)");
            char cb[48], fb[48] = "8", args[110];
            to_any(g, cnt, cb, sizeof cb);
            if (argc == 2) {
                val_t fill = gen_expr(g, c->arguments->arguments.nodes[1], 1);
                if (g->failed) return fill;
                to_any(g, fill, fb, sizeof fb);
            }
            snprintf(args, sizeof args, "%s, %s", cb, fb);
            return rt_call(g, TY_ARR, "carm_rt_array_new_n", args);
        }
    }

    val_t r;
    const pm_range_node_t *rg = as_range(c->receiver);
    if (rg) {
        if (strcmp(name, "each") == 0 || strcmp(name, "step") == 0) return unsupported(g, n, "range method without a block");
        r = range_array(g, n, rg);
    } else {
        r = gen_expr(g, c->receiver, 1);
    }
    if (g->failed) return r;

    if (argc == 1 && (strcmp(name, "is_a?") == 0 || strcmp(name, "kind_of?") == 0 || strcmp(name, "instance_of?") == 0)) {
        const pm_node_t *ca = c->arguments->arguments.nodes[0];
        if (ca->type == PM_CONSTANT_READ_NODE) {
            char cn[32];
            text_of(g, ca->location, cn, sizeof cn);
            int code = class_code(cn);
            if (code == 0) {
                if (!cls_find(g, cn)) return unsupported(g, ca, "class in is_a? (unknown class)");
                val_t cv = const_value(g, cn);
                char rb2[48], args2[110];
                to_any(g, r, rb2, sizeof rb2);
                snprintf(args2, sizeof args2, "%s, %s", rb2, cv.name);
                return bool_of_value(g, rt_call(g, TY_ANY, "carm_rt_is_a_class", args2));
            }
            char rb[48], args[110];
            to_any(g, r, rb, sizeof rb);
            snprintf(args, sizeof args, "%s, %d", rb, code);
            return bool_of_value(g, rt_call(g, TY_ANY, "carm_rt_is_a", args));
        }
    }

    if (argc == 0) {
        if (strcmp(name, "-") == 0 || strcmp(name, "-@") == 0) {
            if (r.ty == TY_ANY) {
                char margs[110];
                snprintf(margs, sizeof margs, "1, %s", r.name); /* tagged 0 minus the value */
                return rt_call(g, TY_ANY, "carm_rt_sub", margs);
            }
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
        if ((strcmp(name, "first") == 0 || strcmp(name, "last") == 0) && (r.ty == TY_ARR || r.ty == TY_STR)) {
            char args[110];
            snprintf(args, sizeof args, "%s, %s", r.name, name[0] == 'f' ? "1" : "-1"); /* tagged 0 and -1 */
            return rt_call(g, TY_ANY, "carm_rt_index", args);
        }
        return gen_send(g, n, r, name, c, 0);
    }

    if (argc == 2 && strcmp(name, "[]=") == 0) {
        if (!ref_receiver(r.ty)) return fail_at(g, n, "[]= needs an Array or Hash (unsupported)");
        val_t i = gen_expr(g, c->arguments->arguments.nodes[0], 1);
        if (g->failed) return i;
        val_t v = gen_expr(g, c->arguments->arguments.nodes[1], 1);
        if (g->failed) return v;
        if (i.ty != TY_INT && (r.ty == TY_ARR || r.ty == TY_STR)) return fail_at(g, n, "array index must be an Integer (unsupported)");
        char bi[48], bv[48], args[170];
        to_any(g, i, bi, sizeof bi);
        to_any(g, v, bv, sizeof bv);
        snprintf(args, sizeof args, "%s, %s, %s", r.name, bi, bv);
        return rt_call(g, TY_ANY, "carm_rt_index_set", args);
    }
    if (argc != 1) return gen_send(g, n, r, name, c, argc);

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
            if (b.ty != TY_INT && (r.ty == TY_ARR || r.ty == TY_STR)) return fail_at(g, n, "index must be an Integer (unsupported)");
        }
        to_any(g, b, bv, sizeof bv);
        snprintf(args, sizeof args, "%s, %s", r.name, bv);
        if (name[0] == '[') return rt_call(g, TY_ANY, "carm_rt_index", args);
        return rt_call(g, r.ty, "carm_rt_push", args);
    }
    return gen_send(g, n, r, name, c, 1);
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
    if (v.ty == TY_NIL) v = mkval(TY_ANY, "8"); /* nil is stored as a dynamic value */
    if (!HAS_VALUE(v.ty)) return fail_at(g, n, "unsupported value in assignment");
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
        if (f->ensure_depth) return unsupported(g, n, "return inside begin ... ensure");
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
        if (f->cur_inl == 0 && f->has_self && !f->singleton && strcmp(f->name, "each") == 0) {
            const pm_arguments_node_t *ea = ((const pm_yield_node_t *)n)->arguments;
            int na = ea ? (int)ea->arguments.size : 0;
            if (na > 4) return unsupported(g, n, "yield with more than 4 values");
            char vals[4][48], one[48] = "8";
            for (int i = 0; i < na; i++) {
                val_t v = gen_expr(g, ea->arguments.nodes[i], 1);
                if (g->failed) return v;
                to_any(g, v, vals[i], sizeof vals[i]);
            }
            if (na == 1) snprintf(one, sizeof one, "%s", vals[0]);
            else if (na > 1) {
                val_t arr = rt_call(g, TY_ARR, "carm_rt_arr_new", "0");
                for (int i = 0; i < na; i++) {
                    char args[110];
                    snprintf(args, sizeof args, "%s, %s", arr.name, vals[i]);
                    rt_call(g, TY_ANY, "carm_rt_arr_push", args);
                }
                snprintf(one, sizeof one, "%s", arr.name);
            }
            rt_call(g, TY_ANY, "carm_rt_yield", one);
            return nil_val();
        }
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
            if (vals[i].ty == TY_NIL) vals[i] = mkval(TY_ANY, "8");
            if (!HAS_VALUE(vals[i].ty)) return fail_at(g, ya->arguments.nodes[i], "unsupported value for yield");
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
    case PM_SYMBOL_NODE: {
        const pm_symbol_node_t *sy = (const pm_symbol_node_t *)n;
        return sym_value(g, (const char *)pm_string_source(&sy->unescaped), pm_string_length(&sy->unescaped));
    }
    case PM_HASH_NODE: {
        const pm_hash_node_t *hn = (const pm_hash_node_t *)n;
        val_t hv = rt_call(g, TY_HASH, "carm_rt_hash_new", "");
        for (uint32_t i = 0; i < hn->elements.size && !g->failed; i++) {
            const pm_node_t *el = hn->elements.nodes[i];
            if (el->type != PM_ASSOC_NODE) return unsupported(g, el, "hash element (splat / shorthand)");
            const pm_assoc_node_t *as = (const pm_assoc_node_t *)el;
            val_t k = gen_expr(g, as->key, 1);
            if (g->failed) break;
            val_t v = gen_expr(g, as->value, 1);
            if (g->failed) break;
            if (!HAS_VALUE(k.ty) && k.ty != TY_NIL) return fail_at(g, as->key, "unsupported hash key");
            if (!HAS_VALUE(v.ty) && v.ty != TY_NIL) return fail_at(g, as->value, "unsupported hash value");
            char kb[48], vb[48], args[170];
            to_any(g, k, kb, sizeof kb);
            to_any(g, v, vb, sizeof vb);
            snprintf(args, sizeof args, "%s, %s, %s", hv.name, kb, vb);
            rt_call(g, TY_ANY, "carm_rt_hash_set", args);
        }
        return hv;
    }
    case PM_INDEX_OPERATOR_WRITE_NODE:
    case PM_INDEX_OR_WRITE_NODE:
        return gen_index_write(g, n);
    case PM_CASE_NODE: return gen_case(g, n, want);
    case PM_CLASS_NODE: return gen_class_def(g, n);
    case PM_MODULE_NODE: return gen_class_def(g, n);
    case PM_BEGIN_NODE:
    case PM_RESCUE_MODIFIER_NODE: return gen_begin(g, n);
    case PM_RETRY_NODE:
        if (!f->retry[0]) return fail_at(g, n, "retry outside of rescue");
        E(g, "  br %s()\n", f->retry);
        f->dead = 1;
        return nil_val();
    case PM_SELF_NODE: return self_value(g, n);
    case PM_INSTANCE_VARIABLE_READ_NODE: {
        char nm[64];
        text_of(g, n->location, nm, sizeof nm);
        return ivar_get(g, n, nm);
    }
    case PM_INSTANCE_VARIABLE_WRITE_NODE:
    case PM_INSTANCE_VARIABLE_OPERATOR_WRITE_NODE:
    case PM_INSTANCE_VARIABLE_OR_WRITE_NODE:
        return gen_ivar_or_op_write(g, n);
    case PM_CALL_OPERATOR_WRITE_NODE:
    case PM_CALL_OR_WRITE_NODE:
        return gen_call_op_write(g, n);
    case PM_SUPER_NODE:
    case PM_FORWARDING_SUPER_NODE:
        return gen_super(g, n);
    case PM_CONSTANT_READ_NODE: {
        char cn[64], key[140];
        text_of(g, n->location, cn, sizeof cn);
        const_key(g, cn, key, sizeof key);
        return const_value(g, key);
    }
    case PM_CONSTANT_PATH_NODE: {
        const pm_constant_path_node_t *cp = (const pm_constant_path_node_t *)n;
        char cn[64], key[140];
        text_of(g, cp->name_loc, cn, sizeof cn);
        snprintf(key, sizeof key, "%s", cn);
        if (cp->parent && cp->parent->type == PM_CONSTANT_READ_NODE) {
            char pn[64];
            text_of(g, cp->parent->location, pn, sizeof pn);
            cls_t *owner = cls_const_owner(g, pn, cn);
            if (owner) snprintf(key, sizeof key, "%s::%s", owner->name, cn);
        } else if (cp->parent) {
            return unsupported(g, n, "namespaced constant");
        }
        return const_value(g, key);
    }
    case PM_CONSTANT_WRITE_NODE: {
        const pm_constant_write_node_t *cw = (const pm_constant_write_node_t *)n;
        char cn[64];
        text_of(g, cw->name_loc, cn, sizeof cn);
        val_t v = gen_expr(g, cw->value, 1);
        if (g->failed) return v;
        char vb[48], a2[110];
        to_any(g, v, vb, sizeof vb);
        val_t ks = sym_value(g, cn, strlen(cn));
        snprintf(a2, sizeof a2, "%s, %s", ks.name, vb);
        return rt_call(g, TY_ANY, "carm_rt_const_set", a2);
    }
    case PM_LOCAL_VARIABLE_OR_WRITE_NODE: {
        const pm_local_variable_or_write_node_t *w = (const pm_local_variable_or_write_node_t *)n;
        char name[64];
        text_of(g, w->name_loc, name, sizeof name);
        int slot = var_find(f, name);
        if (slot < 0 || !f->defd[slot]) return gen_assign(g, n, w->name_loc, w->value, NULL);
        val_t cur = load_var(g, slot, f->vars[slot].ty);
        cond_t cd = to_cond(g, cur);
        if (cd.kind == 1) return cur; /* always truthy: the value is never evaluated */
        int id = lbl(g);
        char ls[24], lj[24];
        snprintf(ls, sizeof ls, "Ls%d", id);
        snprintf(lj, sizeof lj, "Lj%d", id);
        if (cd.kind == 2) E(g, "  br %s()\n", ls);
        else E(g, "  brif %s, %s(), %s()\n", cd.name, lj, ls);
        unsigned char d0[MAXV];
        snapshot(f, d0);
        E(g, "%s():\n", ls);
        val_t nv = gen_expr(g, w->value, 1);
        if (g->failed) return nv;
        if (!HAS_VALUE(nv.ty)) return fail_at(g, n, "nil cannot be stored in a variable yet (unsupported)");
        assign_typed(g, n, slot, name, nv);
        if (g->failed) return nil_val();
        E(g, "  br %s()\n%s():\n", lj, lj);
        memcpy(f->defd, d0, sizeof d0);
        return load_var(g, slot, f->vars[slot].ty);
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

static val_t gen_raise(gen_t *g, const pm_call_node_t *c, const pm_node_t *n) {
    fn_t *f = g->cur;
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;
    if (argc > 2) return unsupported(g, n, "raise with more than 2 arguments");
    char a[2][48] = { "24", "24" };
    for (uint32_t i = 0; i < argc; i++) {
        val_t v = gen_expr(g, c->arguments->arguments.nodes[i], 1);
        if (g->failed) return v;
        to_any(g, v, a[i], sizeof a[i]);
    }
    if (argc == 0) {
        if (f->rescued[0]) snprintf(a[0], sizeof a[0], "%s", f->rescued);
        else {
            val_t s = str_value(g, (const uint8_t *)"unhandled exception", 19);
            snprintf(a[0], sizeof a[0], "%s", s.name);
        }
    }
    char args[110];
    snprintf(args, sizeof args, "%s, %s", a[0], a[1]);
    rt_call(g, TY_ANY, "carm_rt_raise", args);
    E(g, "  br %s()\n", handler_of(f));
    f->dead = 1;
    return nil_val();
}

/* stores the value of a finished arm and leaves for `to` */
static void arm_end(gen_t *g, val_t v, int slot, const char *to) {
    if (g->failed || g->cur->dead) return;
    store_var(g, slot, box_val(g, v));
    E(g, "  br %s()\n", to);
}

static void merge_defd(fn_t *f, unsigned char *acc, int *live) {
    if (f->dead) return;
    for (int i = 0; i < MAXV; i++) acc[i] = *live ? (unsigned char)(acc[i] && f->defd[i]) : f->defd[i];
    *live = 1;
}

/* begin / rescue / else / ensure; a `rescue` modifier is passed as body_expr + mod_expr */
static val_t gen_protect(gen_t *g, const pm_statements_node_t *body, const pm_node_t *body_expr, const pm_rescue_node_t *rc,
                         const pm_node_t *mod_expr, const pm_statements_node_t *els, const pm_statements_node_t *ens) {
    fn_t *f = g->cur;
    int id = lbl(g);
    char lb[24], lr[24], lf[24], name[32];
    snprintf(lb, sizeof lb, "Bg%d", id);
    snprintf(lr, sizeof lr, "Rs%d", id);
    snprintf(lf, sizeof lf, "Fi%d", id);
    snprintf(name, sizeof name, ".bv%d", id);
    int slot = bind_var(g, name, mkval(TY_ANY, "8"));
    char outer[24], retry0[24], rescued0[48];
    memcpy(outer, f->handler, sizeof outer);
    memcpy(retry0, f->retry, sizeof retry0);
    memcpy(rescued0, f->rescued, sizeof rescued0);
    int has_rescue = rc || mod_expr;
    char after[24]; /* where exceptions go that this construct does not handle */
    snprintf(after, sizeof after, "%s", ens ? lf : (outer[0] ? outer : "Lunw"));
    unsigned char d0[MAXV], acc[MAXV];
    snapshot(f, d0);
    memcpy(acc, d0, sizeof acc);
    int live = 0;
    if (ens) f->ensure_depth++;

    E(g, "  br %s()\n%s():\n", lb, lb);
    snprintf(f->handler, sizeof f->handler, "%s", has_rescue ? lr : after);
    val_t v = body_expr ? gen_expr(g, body_expr, 1) : gen_stmts(g, body, els ? 0 : 1);
    snprintf(f->handler, sizeof f->handler, "%s", after);
    if (!g->failed && !f->dead && els) v = gen_stmts(g, els, 1);
    merge_defd(f, acc, &live);
    arm_end(g, v, slot, lf);

    if (has_rescue && !g->failed) {
        f->dead = 0;
        memcpy(f->defd, d0, sizeof d0);
        E(g, "%s():\n", lr);
        val_t ex = rt_call(g, TY_ANY, "carm_rt_exc_take", "");
        snprintf(f->retry, sizeof f->retry, "%s", lb);
        snprintf(f->rescued, sizeof f->rescued, "%s", ex.name);
        for (const pm_rescue_node_t *r = rc; !g->failed && (r || mod_expr); r = r ? r->subsequent : NULL) {
            int k = lbl(g);
            f->dead = 0;
            memcpy(f->defd, d0, sizeof d0);
            uint32_t nc = r ? r->exceptions.size : 0;
            for (uint32_t i = 0; i < (nc ? nc : 1) && !g->failed; i++) {
                char cls[48] = "24", args[110];
                if (nc) {
                    val_t cv = gen_expr(g, r->exceptions.nodes[i], 1);
                    if (g->failed) break;
                    to_any(g, cv, cls, sizeof cls);
                }
                snprintf(args, sizeof args, "%s, %s", ex.name, cls);
                val_t m = rt_call(g, TY_INT, "carm_rt_exc_match", args);
                int z = tmp(g);
                E(g, "  %%t%d = ne.i64 %s, 0\n  brif %%t%d, Cl%d(), Cn%d_%u()\nCn%d_%u():\n", z, m.name, z, k, k, i, k, i);
            }
            /* no class of this clause matched: try the next one */
            int nx = lbl(g);
            E(g, "  br Nx%d()\nCl%d():\n", nx, k);
            if (r && r->reference) {
                if (r->reference->type != PM_LOCAL_VARIABLE_TARGET_NODE) { unsupported(g, r->reference, "rescue => target"); break; }
                char vn[64];
                text_of(g, r->reference->location, vn, sizeof vn);
                bind_var(g, vn, ex);
            }
            val_t rv = r ? gen_stmts(g, r->statements, 1) : gen_expr(g, mod_expr, 1);
            merge_defd(f, acc, &live);
            arm_end(g, rv, slot, lf);
            E(g, "Nx%d():\n", nx);
            f->dead = 0;
            if (!r) break;
        }
        if (!g->failed) {
            char args[80];
            snprintf(args, sizeof args, "%s, 24", ex.name);
            rt_call(g, TY_ANY, "carm_rt_raise", args);
            E(g, "  br %s()\n", after);
        }
    }
    memcpy(f->handler, outer, sizeof outer);
    memcpy(f->retry, retry0, sizeof retry0);
    memcpy(f->rescued, rescued0, sizeof rescued0);
    if (ens) f->ensure_depth--;
    if (g->failed) return nil_val();
    if (!live && !ens) { f->dead = 1; return nil_val(); }

    f->dead = 0;
    memcpy(f->defd, acc, sizeof acc);
    E(g, "%s():\n", lf);
    if (ens) {
        val_t saved = rt_call(g, TY_ANY, "carm_rt_exc_take", "");
        gen_stmts(g, ens, 0);
        if (g->failed || f->dead) return nil_val();
        rt_call(g, TY_ANY, "carm_rt_exc_restore", saved.name);
        /* go on unwinding if an exception is still in flight */
        val_t p = rt_call(g, TY_INT, "carm_rt_pending", "");
        int z = tmp(g), k = lbl(g);
        E(g, "  %%t%d = ne.i64 %s, 0\n  brif %%t%d, %s(), En%d()\nEn%d():\n", z, p.name, z, handler_of(f), k, k);
        if (!live) { E(g, "  br %s()\n", handler_of(f)); f->dead = 1; return nil_val(); }
    }
    return load_var(g, slot, TY_ANY);
}

static val_t gen_begin(gen_t *g, const pm_node_t *n) {
    if (n->type == PM_RESCUE_MODIFIER_NODE) {
        const pm_rescue_modifier_node_t *m = (const pm_rescue_modifier_node_t *)n;
        return gen_protect(g, NULL, m->expression, NULL, m->rescue_expression, NULL, NULL);
    }
    const pm_begin_node_t *b = (const pm_begin_node_t *)n;
    const pm_statements_node_t *els = b->else_clause ? b->else_clause->statements : NULL;
    const pm_statements_node_t *ens = b->ensure_clause ? b->ensure_clause->statements : NULL;
    if (!b->rescue_clause && !ens) return gen_stmts(g, b->statements, 1);
    return gen_protect(g, b->statements, NULL, b->rescue_clause, NULL, els, ens);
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
    if (f->has_self) bind_method_params(g, f);
    for (int i = 0; !f->has_self && i < f->nparams; i++) {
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
    if (!g->failed) {
        val_t v = body && body->type == PM_BEGIN_NODE ? gen_begin(g, body) : gen_stmts(g, (const pm_statements_node_t *)body, 1);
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
    for (int i = 0; i < f->nvars; i++) buf_printf(&g->funcs, "  slot %d: size=%d align=8\n", i, f->vars[i].size);
    if (f->is_main && g->needs_rt) {
        buf_printf(&g->funcs, "entry(%%argc: i32, %%argv: ptr):\n  %%rtinit = call @carm_rt_init(%%argv)\n");
        if (g->exc) buf_printf(&g->funcs, "  %%excinit = call @carm_rt_exc_enable()\n");
    } else {
        buf_printf(&g->funcs, "entry(");
        for (int i = 0; i < f->nparams; i++) buf_printf(&g->funcs, "%s%%a%d: i64", i ? ", " : "", i);
        buf_printf(&g->funcs, "):\n");
    }
    if (f->body.p) buf_printf(&g->funcs, "%s", f->body.p);
    if (f->is_main && !f->dead) buf_printf(&g->funcs, "  ret 0\n");
    if (g->exc) {
        if (f->is_main) buf_printf(&g->funcs, "Lunw():\n  %%uw = call @carm_rt_uncaught()\n  ret 1\n");
        else buf_printf(&g->funcs, "Lunw():\n  ret 8\n");
    }
    buf_printf(&g->funcs, "}\n\n");
}

/* ---------- prelude ---------- */

static void hex_global(buf_t *b, const char *name, const char *text) {
    size_t n = strlen(text);
    buf_printf(b, "global @%s: [%zu x i8] const align=1 = bytes(\"", name, n);
    for (size_t i = 0; i < n; i++) buf_printf(b, "%02x", (unsigned char)text[i]);
    buf_printf(b, "\")\n");
}

static void emit_prelude(buf_t *out, int exc) {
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
    const char *zd = exc ? "  %x = call @carm_om_zero_div()\n  ret 0\n" : "  %x = call @carm_zerodiv()\n  unreachable\n";
    /* Ruby semantics: floor division, modulo takes the sign of the divisor */
    buf_printf(out,
        "func @carm_div(i64, i64) -> i64 cc=c {\n"
        "entry(%%a: i64, %%b: i64):\n"
        "  %%a1 = add.i64 %%a, 0\n"
        "  %%b1 = add.i64 %%b, 0\n"
        "  %%z = eq.i64 %%b, 0\n"
        "  brif %%z, zd(), chk()\n"
        "zd():\n"
        "%s"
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
        "%s"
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
        "}\n\n", zd, zd);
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
        "carm_rt_inspect(i64)", "carm_rt_sym(ptr, i64)", "carm_rt_hash_new()", "carm_rt_hash_new_default(i64)",
        "carm_rt_hash_set(i64, i64, i64)", "carm_rt_send0(i64, i64)", "carm_rt_send1(i64, i64, i64)",
        "carm_rt_send2(i64, i64, i64, i64)", "carm_rt_is_a(i64, i64)", "carm_rt_array_new_n(i64, i64)",
        "carm_rt_pow(i64, i64)", "carm_rt_range_a(i64, i64, i64)", "carm_rt_iter_len(i64)", "carm_rt_iter_at(i64, i64)",
        "carm_rt_splat(i64, i64)", "carm_rt_new_like(i64)", "carm_rt_collect(i64, i64)", "carm_rt_sort_by(i64, i64)",
        "carm_rt_minmax_by(i64, i64, i64)", "carm_rt_group_by(i64, i64)", "carm_rt_range_eqq(i64, i64, i64, i64)", "carm_rt_class_open(i64, i64)", "carm_rt_def_method(i64, i64, ptr, i64, i64)",
        "carm_rt_def_smethod(i64, i64, ptr, i64, i64)", "carm_rt_attr(i64, i64, i64, i64)", "carm_rt_ivar_get(i64, i64)",
        "carm_rt_ivar_set(i64, i64, i64)", "carm_rt_const_get(i64)", "carm_rt_const_set(i64, i64)", "carm_rt_sendv(i64, i64, i64, ptr)",
        "carm_rt_super(i64, i64, i64, i64, ptr)", "carm_rt_is_a_class(i64, i64)", "carm_rt_class_of(i64)",
        "carm_rt_module_open(i64)", "carm_rt_include(i64, i64)", "carm_rt_iter_prep(i64)", "carm_rt_yield(i64)",
        "carm_rt_exc_enable()", "carm_rt_pending()", "carm_rt_exc_take()", "carm_rt_exc_restore(i64)",
        "carm_rt_raise(i64, i64)", "carm_rt_exc_match(i64, i64)", "carm_rt_uncaught()",
        "carm_om_zero_div()", NULL
    };
    for (int i = 0; DECLS[i]; i++) {
        const char *d = DECLS[i];
        const char *paren = strchr(d, '(');
        buf_printf(out, "func @%.*s%s -> i64 cc=c link=extern_decl\n", (int)(paren - d), d, paren);
    }
    buf_printf(out, "\n");
}

/* ---------- entry point ---------- */

static int method_ok(gen_t *g, const pm_def_node_t *d, const pm_node_t *at) {
    const pm_parameters_node_t *ps = d->parameters;
    if (ps && (ps->rest || ps->posts.size || ps->keywords.size || ps->keyword_rest || ps->block)) {
        unsupported(g, at, "parameter kind in a method of a class (only required and optional parameters)");
        return 0;
    }
    if (ps && ps->requireds.size + ps->optionals.size > 8) { fail_at(g, at, "too many parameters"); return 0; }
    for (uint32_t k = 0; ps && k < ps->requireds.size; k++)
        if (ps->requireds.nodes[k]->type != PM_REQUIRED_PARAMETER_NODE) { unsupported(g, at, "parameter pattern"); return 0; }
    return 1;
}

/* records the methods, attributes and constants of a top-level class so that calls can be resolved */
static int register_class(gen_t *g, const pm_node_t *n) {
    pm_class_node_t view;
    const pm_class_node_t *cn = (const pm_class_node_t *)n;
    if (n->type == PM_MODULE_NODE) {
        const pm_module_node_t *mn = (const pm_module_node_t *)n;
        memset(&view, 0, sizeof view);
        view.constant_path = mn->constant_path;
        view.body = mn->body;
        cn = &view;
    }
    if (cn->constant_path->type != PM_CONSTANT_READ_NODE) { unsupported(g, n, "namespaced class name"); return 0; }
    char name[64], sup[64] = "";
    text_of(g, cn->constant_path->location, name, sizeof name);
    if (cn->superclass) {
        if (cn->superclass->type != PM_CONSTANT_READ_NODE) { unsupported(g, n, "superclass expression"); return 0; }
        text_of(g, cn->superclass->location, sup, sizeof sup);
    }
    cls_t *c = cls_get(g, name);
    if (!c) { fail_at(g, n, "too many classes"); return 0; }
    if (sup[0]) snprintf(c->super, sizeof c->super, "%s", sup);
    if (!cn->body) return 1;
    if (cn->body->type != PM_STATEMENTS_NODE) { unsupported(g, cn->body, "class body (begin/rescue)"); return 0; }
    const pm_statements_node_t *st = (const pm_statements_node_t *)cn->body;
    for (uint32_t i = 0; i < st->body.size; i++) {
        const pm_node_t *s = st->body.nodes[i];
        if (s->type == PM_DEF_NODE) {
            const pm_def_node_t *d = (const pm_def_node_t *)s;
            char mn[64];
            text_of(g, d->name_loc, mn, sizeof mn);
            if (d->receiver && d->receiver->type != PM_SELF_NODE) { unsupported(g, s, "singleton method on another object"); return 0; }
            if (!method_ok(g, d, s)) return 0;
            cls_add_method(c, mn, d->receiver != NULL);
        } else if (s->type == PM_CALL_NODE && !((const pm_call_node_t *)s)->receiver) {
            const pm_call_node_t *cc = (const pm_call_node_t *)s;
            char mn[32];
            text_of(g, cc->message_loc, mn, sizeof mn);
            int reader = strcmp(mn, "attr_reader") == 0 || strcmp(mn, "attr_accessor") == 0;
            int writer = strcmp(mn, "attr_writer") == 0 || strcmp(mn, "attr_accessor") == 0;
            if (reader || writer) {
                for (uint32_t k = 0; cc->arguments && k < cc->arguments->arguments.size; k++) {
                    const pm_node_t *a = cc->arguments->arguments.nodes[k];
                    if (a->type != PM_SYMBOL_NODE) { unsupported(g, a, "attribute name (only symbols)"); return 0; }
                    const pm_symbol_node_t *sy = (const pm_symbol_node_t *)a;
                    char an[64], iv[66], wn[66];
                    snprintf(an, sizeof an, "%.*s", (int)pm_string_length(&sy->unescaped), (const char *)pm_string_source(&sy->unescaped));
                    snprintf(iv, sizeof iv, "@%s", an);
                    snprintf(wn, sizeof wn, "%s=", an);
                    ivar_id(g, iv);
                    if (reader) cls_add_method(c, an, 0);
                    if (writer) cls_add_method(c, wn, 0);
                }
            } else if (strcmp(mn, "private") == 0 || strcmp(mn, "public") == 0 || strcmp(mn, "protected") == 0) {
                for (uint32_t k = 0; cc->arguments && k < cc->arguments->arguments.size; k++) {
                    const pm_node_t *a = cc->arguments->arguments.nodes[k];
                    if (a->type == PM_DEF_NODE) {
                        const pm_def_node_t *d = (const pm_def_node_t *)a;
                        char dn[64];
                        text_of(g, d->name_loc, dn, sizeof dn);
                        if (!method_ok(g, d, a)) return 0;
                        cls_add_method(c, dn, 0);
                    }
                }
            } else if (strcmp(mn, "include") == 0) {
                for (uint32_t k = 0; cc->arguments && k < cc->arguments->arguments.size; k++) {
                    const pm_node_t *a = cc->arguments->arguments.nodes[k];
                    if (a->type != PM_CONSTANT_READ_NODE || c->ninc >= 8) { unsupported(g, a, "include argument"); return 0; }
                    text_of(g, a->location, c->inc[c->ninc++], 64);
                }
            } else if (strcmp(mn, "extend") == 0 || strcmp(mn, "prepend") == 0) {
                unsupported(g, s, "extend / prepend are not supported yet");
                return 0;
            }
        } else if (s->type == PM_CONSTANT_WRITE_NODE) {
            char cname[64];
            text_of(g, ((const pm_constant_write_node_t *)s)->name_loc, cname, sizeof cname);
            if (!name_in(c->consts, c->nconsts, cname) && c->nconsts < 16) snprintf(c->consts[c->nconsts++], 64, "%s", cname);
        } else if (s->type == PM_CLASS_NODE || s->type == PM_MODULE_NODE) {
            unsupported(g, s, "nested class / module");
            return 0;
        }
    }
    return 1;
}

static void free_gen(gen_t *g) {
    for (int i = 0; i < g->nfns; i++) { free(g->fns[i]->body.p); free(g->fns[i]); }
    for (int i = 0; i < g->ndefs; i++) free(g->defs[i]);
    for (int i = 0; i < g->nclasses; i++) free(g->classes[i]);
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
    /* textual test: a false positive only costs the extra checks */
    for (size_t i = 0; i + 5 <= len; i++)
        if (!memcmp(source + i, "raise", 5) || (i + 6 <= len && (!memcmp(source + i, "rescue", 6) || !memcmp(source + i, "ensure", 6)))) { g.exc = 1; g.needs_rt = 1; break; }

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
                if (s->type == PM_CLASS_NODE || s->type == PM_MODULE_NODE) { if (!register_class(&g, s)) break; continue; }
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
            emit_prelude(&out, g.exc);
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
