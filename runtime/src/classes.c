/* Classes, objects, constants and dynamic dispatch of user-defined methods. */
#include <stdlib.h>
#include <string.h>

#include "carm_rt.h"
#include "carm_rt_api.h"

/* ---- constants ---- */

static VALUE *const_names, *const_vals;
static int64_t nconsts, capconsts;

void carm_om_roots(void (*mark)(VALUE)) {
    for (int64_t i = 0; i < nconsts; i++) mark(const_vals[i]);
}

VALUE carm_rt_const_set(VALUE name, VALUE v) {
    for (int64_t i = 0; i < nconsts; i++) {
        if (const_names[i] == name) { const_vals[i] = v; return v; }
    }
    if (nconsts == capconsts) {
        capconsts = capconsts ? capconsts * 2 : 64;
        const_names = realloc(const_names, (size_t)capconsts * sizeof(VALUE));
        const_vals = realloc(const_vals, (size_t)capconsts * sizeof(VALUE));
        if (!const_names) carm_die("carm: out of memory");
        if (!const_vals) carm_die("carm: out of memory");
    }
    const_names[nconsts] = name;
    const_vals[nconsts] = v;
    nconsts++;
    return v;
}

static int const_find(VALUE name, VALUE *out) {
    for (int64_t i = 0; i < nconsts; i++) {
        if (const_names[i] == name) { *out = const_vals[i]; return 1; }
    }
    return 0;
}

VALUE carm_rt_const_get(VALUE name) {
    VALUE v;
    if (const_find(name, &v)) return v;
    int64_t n;
    const char *s = carm_sym_name(name, &n);
    VALUE m = carm_rt_str_new("NameError: uninitialized constant ", 34);
    carm_rt_str_cat_bytes(m, s, n);
    carm_die(carm_str_of(m)->p);
}

/* ---- classes ---- */

static carm_class *new_class(const char *name, int64_t nlen, carm_class *super) {
    carm_class *c = carm_alloc_obj(T_CLASS, sizeof *c);
    c->name = malloc((size_t)nlen + 1);
    if (!c->name) carm_die("carm: out of memory");
    memcpy(c->name, name, (size_t)nlen);
    c->name[nlen] = 0;
    c->super = super;
    return c;
}

static carm_class *c_object, *c_integer, *c_string, *c_array, *c_hash, *c_symbol, *c_nil, *c_true, *c_false, *c_class;
static int builtins_ready;

static carm_class *builtin_class(const char *name, carm_class *super) {
    carm_class *c = new_class(name, (int64_t)strlen(name), super);
    VALUE sym = carm_rt_sym(name, (int64_t)strlen(name));
    carm_rt_const_set(sym, (VALUE)(uintptr_t)c);
    return c;
}

static void ensure_builtins(void) {
    if (builtins_ready) return;
    builtins_ready = 1;
    c_object = builtin_class("Object", NULL);
    c_integer = builtin_class("Integer", c_object);
    c_string = builtin_class("String", c_object);
    c_array = builtin_class("Array", c_object);
    c_hash = builtin_class("Hash", c_object);
    c_symbol = builtin_class("Symbol", c_object);
    c_nil = builtin_class("NilClass", c_object);
    c_true = builtin_class("TrueClass", c_object);
    c_false = builtin_class("FalseClass", c_object);
    c_class = builtin_class("Class", c_object);
}

/* the builtin classes exist before the program starts creating its own */
static void init_hook(void) { ensure_builtins(); }

void carm_om_init(void) { ensure_builtins(); }

VALUE carm_rt_class_open(VALUE name, VALUE super) {
    init_hook();
    VALUE existing;
    if (const_find(name, &existing)) {
        if (carm_class_of_v(existing) == NULL) carm_die("TypeError: constant is not a class");
        return existing;
    }
    carm_class *sup = c_object;
    if (super != V_NIL) {
        sup = carm_class_of_v(super);
        if (!sup) carm_die("TypeError: superclass must be a Class");
    }
    int64_t n;
    const char *s = carm_sym_name(name, &n);
    carm_class *c = new_class(s, n, sup);
    VALUE cv = (VALUE)(uintptr_t)c;
    carm_rt_const_set(name, cv);
    return cv;
}

static void add_method(carm_method **arr, int64_t *n, int64_t *cap, carm_method m) {
    for (int64_t i = 0; i < *n; i++) {
        if ((*arr)[i].name == m.name) { (*arr)[i] = m; return; }
    }
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *arr = realloc(*arr, (size_t)*cap * sizeof(carm_method));
        if (!*arr) carm_die("carm: out of memory");
    }
    (*arr)[(*n)++] = m;
}

VALUE carm_rt_def_method(VALUE cls, VALUE name, void *fn, int64_t min_args, int64_t max_args) {
    carm_class *c = carm_class_of_v(cls);
    carm_method m = { name, 1, fn, (int)min_args, (int)max_args, 0 };
    add_method(&c->methods, &c->nmethods, &c->cmethods, m);
    return name;
}

VALUE carm_rt_def_smethod(VALUE cls, VALUE name, void *fn, int64_t min_args, int64_t max_args) {
    carm_class *c = carm_class_of_v(cls);
    carm_method m = { name, 1, fn, (int)min_args, (int)max_args, 0 };
    add_method(&c->smethods, &c->nsmethods, &c->csmethods, m);
    return name;
}

VALUE carm_rt_attr(VALUE cls, VALUE name, int64_t kind, int64_t ivar) {
    carm_class *c = carm_class_of_v(cls);
    carm_method m = { name, (int)kind, NULL, kind == 3 ? 1 : 0, kind == 3 ? 1 : 0, ivar };
    add_method(&c->methods, &c->nmethods, &c->cmethods, m);
    return name;
}

static carm_method *find_in(carm_method *arr, int64_t n, VALUE name) {
    for (int64_t i = 0; i < n; i++) {
        if (arr[i].name == name) return &arr[i];
    }
    return NULL;
}

static carm_method *find_method(carm_class *c, VALUE name, int singleton) {
    for (; c; c = c->super) {
        carm_method *m = singleton ? find_in(c->smethods, c->nsmethods, name) : find_in(c->methods, c->nmethods, name);
        if (m) return m;
    }
    return NULL;
}

/* ---- objects ---- */

VALUE carm_rt_ivar_get(VALUE self, int64_t id) {
    carm_obj *o = carm_obj_of(self);
    if (!o) return V_NIL;
    for (int64_t i = 0; i < o->n; i++) {
        if (o->ids[i] == id) return o->vals[i];
    }
    return V_NIL;
}

VALUE carm_rt_ivar_set(VALUE self, int64_t id, VALUE v) {
    carm_obj *o = carm_obj_of(self);
    if (!o) carm_die("RuntimeError: instance variables need an object");
    for (int64_t i = 0; i < o->n; i++) {
        if (o->ids[i] == id) { o->vals[i] = v; return v; }
    }
    if (o->n == o->cap) {
        o->cap = o->cap ? o->cap * 2 : 4;
        o->ids = realloc(o->ids, (size_t)o->cap * sizeof(int64_t));
        o->vals = realloc(o->vals, (size_t)o->cap * sizeof(VALUE));
        if (!o->ids) carm_die("carm: out of memory");
        if (!o->vals) carm_die("carm: out of memory");
    }
    o->ids[o->n] = id;
    o->vals[o->n] = v;
    o->n++;
    return v;
}

typedef VALUE (*fn1)(VALUE);
typedef VALUE (*fn2)(VALUE, VALUE);
typedef VALUE (*fn3)(VALUE, VALUE, VALUE);
typedef VALUE (*fn4)(VALUE, VALUE, VALUE, VALUE);
typedef VALUE (*fn5)(VALUE, VALUE, VALUE, VALUE, VALUE);
typedef VALUE (*fn6)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);
typedef VALUE (*fn7)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);
typedef VALUE (*fn8)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);
typedef VALUE (*fn9)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);

static void arity_error(int64_t given, int min, int max) {
    VALUE m = carm_rt_str_new("ArgumentError: wrong number of arguments (given ", 49);
    carm_rt_str_cat_value(m, carm_rt_box(given));
    carm_rt_str_cat_bytes(m, ", expected ", 11);
    carm_rt_str_cat_value(m, carm_rt_box(min));
    if (max != min) {
        carm_rt_str_cat_bytes(m, "..", 2);
        carm_rt_str_cat_value(m, carm_rt_box(max));
    }
    carm_rt_str_cat_bytes(m, ")", 1);
    carm_die(carm_str_of(m)->p);
}

static VALUE invoke(carm_method *m, VALUE self, int64_t argc, VALUE *argv) {
    if (m->kind == 2) {
        if (argc != 0) arity_error(argc, 0, 0);
        return carm_rt_ivar_get(self, m->ivar);
    }
    if (m->kind == 3) {
        if (argc != 1) arity_error(argc, 1, 1);
        return carm_rt_ivar_set(self, m->ivar, argv[0]);
    }
    if (argc < m->min_args) arity_error(argc, m->min_args, m->max_args);
    if (argc > m->max_args) arity_error(argc, m->min_args, m->max_args);
    VALUE a[8];
    for (int i = 0; i < 8; i++) a[i] = V_UNDEF;
    for (int64_t i = 0; i < argc; i++) a[i] = argv[i];
    void *fn = m->fn;
    switch (m->max_args) {
    case 0: return ((fn1)fn)(self);
    case 1: return ((fn2)fn)(self, a[0]);
    case 2: return ((fn3)fn)(self, a[0], a[1]);
    case 3: return ((fn4)fn)(self, a[0], a[1], a[2]);
    case 4: return ((fn5)fn)(self, a[0], a[1], a[2], a[3]);
    case 5: return ((fn6)fn)(self, a[0], a[1], a[2], a[3], a[4]);
    case 6: return ((fn7)fn)(self, a[0], a[1], a[2], a[3], a[4], a[5]);
    case 7: return ((fn8)fn)(self, a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
    default: return ((fn9)fn)(self, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    }
}

VALUE carm_rt_new(VALUE clsv, int64_t argc, VALUE *argv) {
    carm_class *c = carm_class_of_v(clsv);
    if (!c) carm_die("NoMethodError: undefined method 'new'");
    carm_obj *o = carm_alloc_obj(T_OBJECT, sizeof *o);
    o->cls = c;
    VALUE ov = (VALUE)(uintptr_t)o;
    VALUE init = carm_rt_sym("initialize", 10);
    carm_method *m = find_method(c, init, 0);
    if (m) invoke(m, ov, argc, argv);
    else if (argc != 0) arity_error(argc, 0, 0);
    return ov;
}

VALUE carm_rt_class_of(VALUE v) {
    init_hook();
    carm_class *c;
    if (V_IS_FIX(v)) c = c_integer;
    else if (V_IS_SYM(v)) c = c_symbol;
    else if (v == V_NIL) c = c_nil;
    else if (v == V_TRUE) c = c_true;
    else if (v == V_FALSE) c = c_false;
    else if (carm_str_of(v)) c = c_string;
    else if (carm_arr_of(v)) c = c_array;
    else if (carm_hash_of(v)) c = c_hash;
    else if (carm_obj_of(v)) c = carm_obj_of(v)->cls;
    else c = c_class;
    return (VALUE)(uintptr_t)c;
}

VALUE carm_rt_is_a_class(VALUE v, VALUE clsv) {
    carm_class *want = carm_class_of_v(clsv);
    if (!want) carm_die("TypeError: class or module required");
    carm_class *c = carm_class_of_v(carm_rt_class_of(v));
    for (; c; c = c->super) {
        if (c == want) return V_TRUE;
    }
    return V_FALSE;
}

static VALUE class_name_value(carm_class *c) { return carm_rt_str_new(c->name, (int64_t)strlen(c->name)); }

VALUE carm_om_to_s(VALUE v) {
    carm_obj *o = carm_obj_of(v);
    if (o) {
        carm_method *m = find_method(o->cls, carm_rt_sym("to_s", 4), 0);
        if (m) {
            VALUE r = invoke(m, v, 0, NULL);
            if (carm_str_of(r)) return r;
        }
        VALUE s = carm_rt_str_new("#<", 2);
        carm_rt_str_cat_bytes(s, o->cls->name, (int64_t)strlen(o->cls->name));
        carm_rt_str_cat_bytes(s, ">", 1);
        return s;
    }
    carm_class *c = carm_class_of_v(v);
    return class_name_value(c);
}

void carm_om_inspect_into(VALUE out, VALUE v) {
    carm_obj *o = carm_obj_of(v);
    if (o) {
        carm_method *m = find_method(o->cls, carm_rt_sym("inspect", 7), 0);
        if (m) {
            VALUE r = invoke(m, v, 0, NULL);
            if (carm_str_of(r)) {
                carm_str *s = carm_str_of(r);
                carm_rt_str_cat_bytes(out, s->p, s->len);
                return;
            }
        }
    }
    VALUE s = carm_om_to_s(v);
    if (o) {
        /* default inspect (no address): #<Foo> */
        carm_str *x = carm_str_of(s);
        carm_rt_str_cat_bytes(out, x->p, x->len);
        return;
    }
    carm_str *x = carm_str_of(s);
    carm_rt_str_cat_bytes(out, x->p, x->len);
}

int carm_om_user_eq(VALUE a, VALUE b, int *result) {
    carm_obj *o = carm_obj_of(a);
    if (!o) return 0;
    carm_method *m = find_method(o->cls, carm_rt_sym("==", 2), 0);
    if (!m) return 0;
    VALUE r = invoke(m, a, 1, &b);
    *result = V_TRUTHY(r) ? 1 : 0;
    return 1;
}

int carm_om_user_cmp(VALUE a, VALUE b, int *result) {
    carm_obj *o = carm_obj_of(a);
    if (!o) return 0;
    carm_method *m = find_method(o->cls, carm_rt_sym("<=>", 3), 0);
    if (!m) return 0;
    VALUE r = invoke(m, a, 1, &b);
    if (!V_IS_FIX(r)) carm_die("ArgumentError: comparison failed");
    int64_t x = V_UNFIX(r);
    *result = x < 0 ? -1 : (x > 0 ? 1 : 0);
    return 1;
}

static void no_method_error(VALUE recv, VALUE name) {
    int64_t n;
    const char *s = carm_sym_name(name, &n);
    VALUE m = carm_rt_str_new("NoMethodError: undefined method '", 33);
    carm_rt_str_cat_bytes(m, s, n);
    carm_rt_str_cat_bytes(m, "' for ", 6);
    carm_class *c = carm_class_of_v(recv);
    if (c) {
        carm_rt_str_cat_bytes(m, "class ", 6);
        carm_rt_str_cat_bytes(m, c->name, (int64_t)strlen(c->name));
    } else {
        carm_rt_str_cat_bytes(m, "an instance of ", 15);
        carm_class *k = carm_class_of_v(carm_rt_class_of(recv));
        carm_rt_str_cat_bytes(m, k->name, (int64_t)strlen(k->name));
    }
    carm_die(carm_str_of(m)->p);
}

static int is_sym(VALUE sym, const char *want) {
    int64_t n;
    const char *s = carm_sym_name(sym, &n);
    if (n != (int64_t)strlen(want)) return 0;
    return memcmp(s, want, (size_t)n) == 0;
}

/* methods every object has */
static VALUE object_builtin(VALUE recv, VALUE name, int64_t argc, VALUE *argv) {
    if (is_sym(name, "class")) return carm_rt_class_of(recv);
    if (is_sym(name, "nil?")) return V_FALSE;
    if (is_sym(name, "to_s")) return carm_om_to_s(recv);
    if (is_sym(name, "inspect")) {
        VALUE out = carm_rt_str_new("", 0);
        carm_om_inspect_into(out, recv);
        return out;
    }
    if (is_sym(name, "itself")) return recv;
    if (is_sym(name, "freeze")) return recv;
    if (is_sym(name, "frozen?")) return V_FALSE;
    if (argc == 1) {
        if (is_sym(name, "==")) return V_BOOL(carm_val_eq(recv, argv[0]));
        if (is_sym(name, "!=")) return V_BOOL(!carm_val_eq(recv, argv[0]));
        if (is_sym(name, "equal?")) return V_BOOL(recv == argv[0]);
        if (is_sym(name, "is_a?")) return carm_rt_is_a_class(recv, argv[0]);
        if (is_sym(name, "kind_of?")) return carm_rt_is_a_class(recv, argv[0]);
        if (is_sym(name, "instance_of?")) return V_BOOL(carm_rt_class_of(recv) == argv[0]);
        if (is_sym(name, "respond_to?")) {
            carm_obj *o = carm_obj_of(recv);
            if (o) return V_BOOL(find_method(o->cls, argv[0], 0) != NULL);
            carm_class *c = carm_class_of_v(recv);
            if (c) return V_BOOL(find_method(c, argv[0], 1) != NULL);
            return V_FALSE;
        }
    }
    no_method_error(recv, name);
    return V_NIL;
}

VALUE carm_rt_sendv(VALUE recv, VALUE name, int64_t argc, VALUE *argv) {
    carm_obj *o = carm_obj_of(recv);
    if (o) {
        carm_method *m = find_method(o->cls, name, 0);
        if (m) return invoke(m, recv, argc, argv);
        if (is_sym(name, "send")) {
            if (argc >= 1) return carm_rt_sendv(recv, argv[0], argc - 1, argv + 1);
        }
        if (is_sym(name, "public_send")) {
            if (argc >= 1) return carm_rt_sendv(recv, argv[0], argc - 1, argv + 1);
        }
        return object_builtin(recv, name, argc, argv);
    }
    carm_class *c = carm_class_of_v(recv);
    if (c) {
        carm_method *m = find_method(c, name, 1);
        if (m) return invoke(m, recv, argc, argv);
        if (is_sym(name, "new")) return carm_rt_new(recv, argc, argv);
        if (is_sym(name, "name")) return class_name_value(c);
        if (is_sym(name, "superclass")) {
            if (c->super) return (VALUE)(uintptr_t)c->super;
            return V_NIL;
        }
        if (is_sym(name, "to_s")) return class_name_value(c);
        if (is_sym(name, "inspect")) return class_name_value(c);
        if (is_sym(name, "class")) {
            init_hook();
            return (VALUE)(uintptr_t)c_class;
        }
        return object_builtin(recv, name, argc, argv);
    }
    /* builtin value: the fixed-arity senders know the builtin methods */
    if (is_sym(name, "class")) return carm_rt_class_of(recv);
    if (argc == 0) return carm_rt_send0(recv, name);
    if (argc == 1) {
        if (is_sym(name, "is_a?")) {
            if (carm_class_of_v(argv[0])) return carm_rt_is_a_class(recv, argv[0]);
        }
        return carm_rt_send1(recv, name, argv[0]);
    }
    if (argc == 2) return carm_rt_send2(recv, name, argv[0], argv[1]);
    no_method_error(recv, name);
    return V_NIL;
}

VALUE carm_rt_super(VALUE owner, VALUE self, VALUE name, int64_t argc, VALUE *argv) {
    carm_class *oc = carm_class_of_v(owner);
    carm_class *start = oc ? oc->super : NULL;
    int singleton = carm_class_of_v(self) != NULL;
    carm_method *m = start ? find_method(start, name, singleton) : NULL;
    if (m) return invoke(m, self, argc, argv);
    if (is_sym(name, "initialize")) return V_NIL;
    if (is_sym(name, "respond_to_missing?")) return V_FALSE;
    if (carm_obj_of(self)) return object_builtin(self, name, argc, argv);
    carm_die("NoMethodError: super: no superclass method");
}

/* helpers for the operators and containers implemented in object.c: call a user-defined method by name */
int carm_om_respond(VALUE v, const char *name) {
    carm_obj *o = carm_obj_of(v);
    if (!o) return 0;
    return find_method(o->cls, carm_rt_sym(name, (int64_t)strlen(name)), 0) != NULL;
}

VALUE carm_om_call(VALUE v, const char *name, int64_t argc, VALUE *argv) {
    return carm_rt_sendv(v, carm_rt_sym(name, (int64_t)strlen(name)), argc, argv);
}
