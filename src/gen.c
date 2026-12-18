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

typedef enum { TY_UNKNOWN, TY_NIL, TY_INT, TY_BOOL } ty_t;

typedef struct {
    ty_t ty;
    char name[48]; /* SSA name or immediate; empty for nil */
} val_t;

typedef struct { int kind; /* 0 value, 1 constant true, 2 constant false */ char name[48]; } cond_t;

#define MAXV 256
#define MAXFN 256
#define MAXLOOP 32

typedef struct { char name[64]; ty_t ty; } var_t;
typedef struct { char brk[24], nxt[24]; int brk_used; } loop_t;

typedef struct fn {
    char name[64];
    char ir[96]; /* name usable in the IR */
    int nparams;
    const pm_def_node_t *def;
    uint32_t def_start;
    int state; /* 0 pending, 1 compiling, 2 done */
    ty_t ret;
    int ret_assumed;
    int is_main;
    buf_t body;
    var_t vars[MAXV];
    unsigned char defd[MAXV];
    int nvars, dead, ntmp, nlbl;
    loop_t loops[MAXLOOP];
    int nloops;
} fn_t;

typedef struct {
    const pm_parser_t *parser;
    const uint8_t *src;
    const char *path;
    fn_t *fns[MAXFN];
    int nfns;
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
    } else if (v.ty == TY_INT) {
        snprintf(out, cap, "%s", v.name);
    } else {
        snprintf(out, cap, "0");
    }
}

static val_t bool_const(gen_t *g, int value) {
    int t = tmp(g);
    E(g, "  %%t%d = %s.i64 0, 0\n", t, value ? "eq" : "ne");
    return mkval(TY_BOOL, "%%t%d", t);
}

static cond_t to_cond(val_t v) {
    cond_t c = { 0, "" };
    if (v.ty == TY_BOOL) snprintf(c.name, sizeof c.name, "%s", v.name);
    else if (v.ty == TY_INT) c.kind = 1; /* every Integer is truthy */
    else c.kind = 2;                     /* nil is falsy */
    return c;
}

static void branch(gen_t *g, cond_t c, const char *lt, const char *lf) {
    if (c.kind == 1) E(g, "  br %s()\n", lt);
    else if (c.kind == 2) E(g, "  br %s()\n", lf);
    else E(g, "  brif %s, %s(), %s()\n", c.name, lt, lf);
}

/* ---------- locals ---------- */

static int var_find(fn_t *f, const char *name) {
    for (int i = 0; i < f->nvars; i++)
        if (strcmp(f->vars[i].name, name) == 0) return i;
    return -1;
}

static int var_add(fn_t *f, const char *name, ty_t ty) {
    if (f->nvars >= MAXV) return -1;
    snprintf(f->vars[f->nvars].name, sizeof f->vars[0].name, "%s", name);
    f->vars[f->nvars].ty = ty;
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
    return mkval(TY_INT, "%%t%d", v);
}

/* ---------- functions ---------- */

static fn_t *fn_find(gen_t *g, const char *name) {
    for (int i = 0; i < g->nfns; i++)
        if (strcmp(g->fns[i]->name, name) == 0) return g->fns[i];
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
    return to_cond(gen_expr(g, pred, 1));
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
        if (want && (tv.ty == TY_INT || tv.ty == TY_BOOL)) {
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
        if (want && (ev.ty == TY_INT || ev.ty == TY_BOOL)) {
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

    if (want && (joined == TY_INT || joined == TY_BOOL)) {
        int r = tmp(g);
        E(g, "%s(%%t%d: i64):\n", lj, r);
        if (joined == TY_BOOL) {
            int b = tmp(g);
            E(g, "  %%t%d = ne.i64 %%t%d, 0\n", b, r);
            return mkval(TY_BOOL, "%%t%d", b);
        }
        int cp = tmp(g);
        E(g, "  %%t%d = add.i64 %%t%d, 0\n", cp, r);
        return mkval(TY_INT, "%%t%d", cp);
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
    if (l.ty == TY_INT) {
        if (is_and) return gen_expr(g, right, 1);
        return l;
    }
    if (l.ty == TY_NIL) {
        if (is_and) return nil_val();
        return gen_expr(g, right, 1);
    }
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

static void unify_ret(gen_t *g, fn_t *f, const pm_node_t *at, ty_t ty) {
    if (f->ret == TY_UNKNOWN) {
        if (f->ret_assumed && ty != TY_INT) { fail_at(g, at, "cannot infer the result type of this recursive method (only Integer results are supported)"); return; }
        f->ret = ty;
    } else if (f->ret != ty) {
        fail_at(g, at, "method returns values of different types (unsupported)");
    }
}

static val_t gen_call_user(gen_t *g, const pm_call_node_t *c, const pm_node_t *n, const char *name) {
    fn_t *callee = fn_find(g, name);
    if (!callee) {
        char msg[160];
        snprintf(msg, sizeof msg, "undefined method '%s' (NoMethodError)", name);
        return fail_at(g, n, msg);
    }
    if (g->cur->is_main && n->location.start < callee->def_start) {
        char msg[160];
        snprintf(msg, sizeof msg, "method '%s' is called before it is defined (NoMethodError)", name);
        return fail_at(g, n, msg);
    }
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;
    if ((int)argc != callee->nparams) {
        char msg[160];
        snprintf(msg, sizeof msg, "wrong number of arguments for '%s' (given %u, expected %d)", name, argc, callee->nparams);
        return fail_at(g, n, msg);
    }
    if (callee->state == 0) compile_fn(g, callee);
    if (g->failed) return nil_val();

    buf_t args = {0};
    for (uint32_t i = 0; i < argc; i++) {
        val_t a = gen_expr(g, c->arguments->arguments.nodes[i], 1);
        if (g->failed) { free(args.p); return nil_val(); }
        if (a.ty != TY_INT) { free(args.p); return fail_at(g, c->arguments->arguments.nodes[i], "method arguments must be Integers (unsupported)"); }
        buf_printf(&args, "%s%s", i ? ", " : "", a.name);
    }
    if (callee->state == 1 && callee->ret == TY_UNKNOWN) callee->ret_assumed = 1;
    int t = tmp(g);
    E(g, "  %%t%d = call @m_%s(%s)\n", t, callee->ir, args.p ? args.p : "");
    free(args.p);
    ty_t rt = callee->ret == TY_UNKNOWN ? TY_INT : callee->ret;
    if (rt == TY_BOOL) {
        int b = tmp(g);
        E(g, "  %%t%d = ne.i64 %%t%d, 0\n", b, t);
        return mkval(TY_BOOL, "%%t%d", b);
    }
    if (rt == TY_NIL) return nil_val();
    return mkval(TY_INT, "%%t%d", t);
}

static void emit_string(gen_t *g, const uint8_t *s, size_t len, int add_nl) {
    size_t total = len + (add_nl ? 1 : 0);
    if (total == 0) return;
    int id = g->nstr++;
    buf_printf(&g->data, "global @s%d: [%zu x i8] const align=1 = bytes(\"", id, total);
    for (size_t i = 0; i < len; i++) buf_printf(&g->data, "%02x", s[i]);
    if (add_nl) buf_printf(&g->data, "0a");
    buf_printf(&g->data, "\")\n");
    int t = tmp(g), u = tmp(g);
    E(g, "  %%t%d = globaladdr @s%d\n  %%t%d = call @rt_write(1, %%t%d, %zu)\n", t, id, u, t, total);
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
        if (v.ty != TY_INT) { fail_at(g, a, "only Integers and string literals can be printed so far (unsupported)"); break; }
        E(g, "  %%t%d = call @print_i64(%s)\n", tmp(g), v.name);
        if (newline) E(g, "  %%t%d = call @print_nl()\n", tmp(g));
    }
    return nil_val();
}

static val_t gen_call(gen_t *g, const pm_node_t *n) {
    const pm_call_node_t *c = (const pm_call_node_t *)n;
    char name[64];
    text_of(g, c->message_loc, name, sizeof name);
    uint32_t argc = c->arguments ? c->arguments->arguments.size : 0;
    if (c->block) return unsupported(g, n, "block");

    if (!c->receiver) {
        if (strcmp(name, "puts") == 0) return gen_print(g, c, 1);
        if (strcmp(name, "print") == 0) return gen_print(g, c, 0);
        if ((n->flags & PM_CALL_NODE_FLAGS_VARIABLE_CALL) && !fn_find(g, name)) {
            char msg[160];
            snprintf(msg, sizeof msg, "undefined local variable or method '%s' (NameError)", name);
            return fail_at(g, n, msg);
        }
        return gen_call_user(g, c, n, name);
    }

    /* operators */
    if (argc == 0) {
        if (strcmp(name, "-") == 0 || strcmp(name, "-@") == 0) {
            val_t a = gen_expr(g, c->receiver, 1);
            if (g->failed) return a;
            if (a.ty != TY_INT) return fail_at(g, n, "unary minus needs an Integer (unsupported)");
            return arith(g, "carm_sub", mkval(TY_INT, "0"), a);
        }
        if (strcmp(name, "!") == 0) {
            val_t a = gen_expr(g, c->receiver, 1);
            if (g->failed) return a;
            if (a.ty == TY_BOOL) { int t = tmp(g); E(g, "  %%t%d = eq.i8 %s, 0\n", t, a.name); return mkval(TY_BOOL, "%%t%d", t); }
            return bool_const(g, a.ty == TY_NIL);
        }
        return unsupported(g, n, "method call");
    }
    if (argc != 1) return unsupported(g, n, "method call");

    static const char *ops[] = { "+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", NULL };
    int k = -1;
    for (int i = 0; ops[i]; i++) if (strcmp(name, ops[i]) == 0) { k = i; break; }
    if (k < 0) return unsupported(g, n, "method call (operator or method not supported yet)");

    val_t a = gen_expr(g, c->receiver, 1);
    if (g->failed) return a;
    val_t b = gen_expr(g, c->arguments->arguments.nodes[0], 1);
    if (g->failed) return b;
    int eq = (k == 5 || k == 6);
    if (eq ? (a.ty != b.ty || (a.ty != TY_INT && a.ty != TY_BOOL)) : (a.ty != TY_INT || b.ty != TY_INT))
        return fail_at(g, n, "operand types are not supported for this operator (unsupported)");
    switch (k) {
    case 0: return arith(g, "carm_add", a, b);
    case 1: return arith(g, "carm_sub", a, b);
    case 2: return arith(g, "carm_mul", a, b);
    case 3: return arith(g, "carm_div", a, b);
    case 4: return arith(g, "carm_mod", a, b);
    case 5: if (a.ty == TY_BOOL) { char x[48], y[48]; as_i64(g, a, x, sizeof x); as_i64(g, b, y, sizeof y); return compare(g, "eq", mkval(TY_INT, "%s", x), mkval(TY_INT, "%s", y), 0); } return compare(g, "eq", a, b, 0);
    case 6: if (a.ty == TY_BOOL) { char x[48], y[48]; as_i64(g, a, x, sizeof x); as_i64(g, b, y, sizeof y); return compare(g, "ne", mkval(TY_INT, "%s", x), mkval(TY_INT, "%s", y), 0); } return compare(g, "ne", a, b, 0);
    case 7: return compare(g, "slt", a, b, 0);
    case 8: return compare(g, "sle", a, b, 0);
    case 9: return compare(g, "slt", a, b, 1);
    default: return compare(g, "sle", a, b, 1);
    }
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
        if (cur.ty != TY_INT || rhs.ty != TY_INT) return fail_at(g, n, "compound assignment needs Integers (unsupported)");
        const char *fnname = strcmp(binop, "+") == 0 ? "carm_add" : strcmp(binop, "-") == 0 ? "carm_sub" :
                             strcmp(binop, "*") == 0 ? "carm_mul" : strcmp(binop, "/") == 0 ? "carm_div" :
                             strcmp(binop, "%") == 0 ? "carm_mod" : NULL;
        if (!fnname) return unsupported(g, n, "compound assignment operator");
        v = arith(g, fnname, cur, rhs);
    } else {
        v = gen_expr(g, value, 1);
        if (g->failed) return v;
    }
    if (v.ty != TY_INT && v.ty != TY_BOOL) return fail_at(g, n, "only Integer and boolean values can be stored in variables so far (unsupported)");
    if (slot < 0) {
        slot = var_add(f, name, v.ty);
        if (slot < 0) return fail_at(g, n, "too many local variables");
    } else if (f->vars[slot].ty != v.ty) {
        return fail_at(g, n, "variable changes type (unsupported)");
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
        if (f->nloops == 0) return unsupported(g, n, "break/next outside a loop");
        loop_t *lp = &f->loops[f->nloops - 1];
        if (n->type == PM_BREAK_NODE) { lp->brk_used = 1; E(g, "  br %s()\n", lp->brk); }
        else E(g, "  br %s()\n", lp->nxt);
        f->dead = 1;
        return nil_val();
    }
    case PM_RETURN_NODE: {
        if (f->is_main) return unsupported(g, n, "return at top level");
        const pm_arguments_node_t *a = ((const pm_return_node_t *)n)->arguments;
        val_t v = nil_val();
        if (a) {
            if (a->arguments.size != 1) return unsupported(g, n, "return with several values");
            v = gen_expr(g, a->arguments.nodes[0], 1);
            if (g->failed) return v;
        }
        unify_ret(g, f, n, v.ty);
        char op[48];
        as_i64(g, v, op, sizeof op);
        E(g, "  ret %s\n", op);
        f->dead = 1;
        return nil_val();
    }
    case PM_DEF_NODE: {
        if (!f->is_main) return unsupported(g, n, "nested method definition");
        char name[64];
        text_of(g, ((const pm_def_node_t *)n)->name_loc, name, sizeof name);
        fn_t *d = fn_find(g, name);
        if (d && d->state == 0) compile_fn(g, d);
        return nil_val();
    }
    case PM_STRING_NODE:
        return fail_at(g, n, "string values are only supported as literal arguments of puts/print so far (unsupported)");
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

static void compile_fn(gen_t *g, fn_t *f) {
    fn_t *saved = g->cur;
    g->cur = f;
    f->state = 1;
    const pm_def_node_t *d = f->def;

    const pm_parameters_node_t *ps = d->parameters;
    for (int i = 0; i < f->nparams; i++) {
        const pm_node_t *p = ps->requireds.nodes[i];
        char pname[64];
        text_of(g, p->location, pname, sizeof pname);
        int slot = var_add(f, pname, TY_INT);
        if (slot < 0) { fail_at(g, p, "too many parameters"); break; }
        f->defd[slot] = 1;
        int t = tmp(g);
        E(g, "  %%t%d = slotaddr %d\n  store.i64 %%t%d, %%a%d\n", t, slot, t, i);
    }
    const pm_node_t *body = d->body;
    if (!g->failed && body && body->type != PM_STATEMENTS_NODE) {
        unsupported(g, body, "method body (begin/rescue/ensure)");
    } else if (!g->failed) {
        val_t v = gen_stmts(g, (const pm_statements_node_t *)body, 1);
        if (!g->failed && !f->dead) {
            unify_ret(g, f, (const pm_node_t *)d, v.ty);
            char op[48];
            as_i64(g, v, op, sizeof op);
            E(g, "  ret %s\n", op);
        }
    }
    if (f->ret == TY_UNKNOWN) f->ret = f->ret_assumed ? TY_INT : TY_NIL;
    f->state = 2;
    g->cur = saved;
}

static void assemble_fn(gen_t *g, fn_t *f) {
    if (f->is_main) {
        buf_printf(&g->funcs, "func @main() -> i32 cc=c {\n");
    } else {
        buf_printf(&g->funcs, "func @m_%s(", f->ir);
        for (int i = 0; i < f->nparams; i++) buf_printf(&g->funcs, "%si64", i ? ", " : "");
        buf_printf(&g->funcs, ") -> i64 cc=c {\n");
    }
    for (int i = 0; i < f->nvars; i++) buf_printf(&g->funcs, "  slot %d: size=8 align=8\n", i);
    buf_printf(&g->funcs, "entry(");
    for (int i = 0; i < f->nparams; i++) buf_printf(&g->funcs, "%s%%a%d: i64", i ? ", " : "", i);
    buf_printf(&g->funcs, "):\n");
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

/* ---------- entry point ---------- */

static void free_gen(gen_t *g) {
    for (int i = 0; i < g->nfns; i++) { free(g->fns[i]->body.p); free(g->fns[i]); }
    free(g->funcs.p);
    free(g->data.p);
}

static fn_t *new_fn(gen_t *g) {
    fn_t *f = calloc(1, sizeof *f);
    if (!f) { fprintf(stderr, "carm: out of memory\n"); exit(1); }
    (void)g;
    return f;
}

char *carm_compile(const char *path, const uint8_t *source, size_t len) {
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
                if (fn_find(&g, name)) { fail_at(&g, s, "method defined twice (unsupported)"); break; }
                const pm_parameters_node_t *ps = d->parameters;
                if (ps && (ps->optionals.size || ps->rest || ps->posts.size || ps->keywords.size || ps->keyword_rest || ps->block)) { unsupported(&g, s, "parameter kind (only plain required parameters)"); break; }
                for (uint32_t k = 0; ps && k < ps->requireds.size; k++)
                    if (ps->requireds.nodes[k]->type != PM_REQUIRED_PARAMETER_NODE) { unsupported(&g, s, "parameter pattern"); break; }
                if (g.failed) break;
                if (g.nfns >= MAXFN) { fail_at(&g, s, "too many methods"); break; }
                fn_t *f = new_fn(&g);
                snprintf(f->name, sizeof f->name, "%s", name);
                {
                    size_t nl = strlen(name);
                    snprintf(f->ir, sizeof f->ir, "%s", name);
                    if (name[nl - 1] == '?') snprintf(f->ir + nl - 1, sizeof f->ir - nl + 1, "__q");
                    else if (name[nl - 1] == '!') snprintf(f->ir + nl - 1, sizeof f->ir - nl + 1, "__x");
                }
                f->def = d;
                f->def_start = s->location.start;
                f->nparams = ps ? (int)ps->requireds.size : 0;
                g.fns[g.nfns++] = f;
            }
        }

        fn_t *main_fn = new_fn(&g);
        main_fn->is_main = 1;
        main_fn->state = 1;
        g.cur = main_fn;
        if (!g.failed) gen_stmts(&g, st, 0);

        if (!g.failed) {
            for (int i = 0; i < g.nfns; i++) if (g.fns[i]->state == 0) compile_fn(&g, g.fns[i]);
        }
        if (!g.failed) {
            for (int i = 0; i < g.nfns; i++) assemble_fn(&g, g.fns[i]);
            assemble_fn(&g, main_fn);
            buf_t out = {0};
            buf_printf(&out, "; generated by carm %s from %s\n", CARM_VERSION, path);
            emit_prelude(&out);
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
