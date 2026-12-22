/* Strings, arrays, dynamic operators and printing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "carm_rt.h"
#include "carm_rt_api.h"

/* ---- Integer boxing ---- */

VALUE carm_rt_box(int64_t i) {
    if (i > FIX_MAX || i < FIX_MIN) carm_die("carm: Integer too large to store in a dynamic value (arbitrary-precision Integer is not implemented yet)");
    return V_FIX(i);
}

int64_t carm_rt_unbox(VALUE v) {
    if (!V_IS_FIX(v)) carm_die("TypeError: Integer expected");
    return V_UNFIX(v);
}

/* ---- strings ---- */

#define str_of carm_str_of

static void str_reserve(carm_str *s, int64_t extra) {
    if (s->len + extra + 1 <= s->cap) return;
    int64_t cap = s->cap ? s->cap : 16;
    while (cap < s->len + extra + 1) cap *= 2;
    s->p = realloc(s->p, (size_t)cap);
    if (!s->p) carm_die("carm: out of memory");
    s->cap = cap;
}

VALUE carm_rt_str_new(const char *p, int64_t len) {
    carm_str *s = carm_alloc_obj(T_STRING, sizeof *s);
    str_reserve(s, len);
    if (len) memcpy(s->p, p, (size_t)len);
    s->len = len;
    s->p[len] = 0;
    return (VALUE)(uintptr_t)s;
}

VALUE carm_rt_str_cat_bytes(VALUE sv, const char *p, int64_t len) {
    carm_str *s = str_of(sv);
    str_reserve(s, len);
    if (len) memcpy(s->p + s->len, p, (size_t)len);
    s->len += len;
    s->p[s->len] = 0;
    return sv;
}

VALUE carm_rt_str_cat_value(VALUE sv, VALUE v) {
    VALUE t = carm_rt_to_s(v);
    carm_str *x = str_of(t);
    return carm_rt_str_cat_bytes(sv, x->p, x->len);
}

static int64_t utf8_len(const carm_str *s) {
    int64_t n = 0;
    for (int64_t i = 0; i < s->len; i++)
        if (((unsigned char)s->p[i] & 0xC0) != 0x80) n++;
    return n;
}

/* byte offset of the character at index ci, or -1 */
static int64_t utf8_offset(const carm_str *s, int64_t ci) {
    int64_t n = 0;
    for (int64_t i = 0; i < s->len; i++) {
        if (((unsigned char)s->p[i] & 0xC0) != 0x80) {
            if (n == ci) return i;
            n++;
        }
    }
    return -1;
}

/* ---- arrays ---- */

#define arr_of carm_arr_of

VALUE carm_rt_arr_new(int64_t cap) {
    carm_arr *a = carm_alloc_obj(T_ARRAY, sizeof *a);
    if (cap < 4) cap = 4;
    a->p = calloc((size_t)cap, sizeof(VALUE));
    if (!a->p) carm_die("carm: out of memory");
    a->cap = cap;
    return (VALUE)(uintptr_t)a;
}

VALUE carm_rt_arr_push(VALUE av, VALUE v) {
    carm_arr *a = arr_of(av);
    if (a->len == a->cap) {
        a->cap *= 2;
        a->p = realloc(a->p, (size_t)a->cap * sizeof(VALUE));
        if (!a->p) carm_die("carm: out of memory");
    }
    a->p[a->len++] = v;
    return av;
}

/* ---- generic methods ---- */

int64_t carm_rt_len(VALUE v) {
    if (V_TYPE(v) == T_OBJECT) {
        VALUE r;
        if (carm_om_respond(v, "length")) r = carm_om_call(v, "length", 0, NULL);
        else r = carm_om_call(v, "size", 0, NULL);
        return carm_rt_unbox(r);
    }
    carm_str *s = str_of(v);
    if (s) return utf8_len(s);
    carm_arr *a = arr_of(v);
    if (a) return a->len;
    carm_hash *h = carm_hash_of(v);
    if (h) return h->len;
    carm_die("NoMethodError: undefined method 'length'");
}

VALUE carm_rt_empty_p(VALUE v) {
    if (carm_om_respond(v, "empty?")) return carm_om_call(v, "empty?", 0, NULL);
    return V_BOOL(carm_rt_len(v) == 0);
}

VALUE carm_rt_index(VALUE r, VALUE iv) {
    if (V_TYPE(r) == T_OBJECT) return carm_om_call(r, "[]", 1, &iv);
    if (carm_hash_of(r)) return carm_rt_hash_get(r, iv);
    int64_t i = carm_rt_unbox(iv);
    carm_arr *a = arr_of(r);
    if (a) {
        if (i < 0) i += a->len;
        if (i < 0 || i >= a->len) return V_NIL;
        return a->p[i];
    }
    carm_str *s = str_of(r);
    if (s) {
        int64_t n = utf8_len(s);
        if (i < 0) i += n;
        if (i < 0 || i >= n) return V_NIL;
        int64_t off = utf8_offset(s, i), end = off + 1;
        while (end < s->len && ((unsigned char)s->p[end] & 0xC0) == 0x80) end++;
        return carm_rt_str_new(s->p + off, end - off);
    }
    carm_die("NoMethodError: undefined method '[]'");
}

VALUE carm_rt_index_set(VALUE r, VALUE iv, VALUE v) {
    if (V_TYPE(r) == T_OBJECT) {
        VALUE args[2];
        args[0] = iv;
        args[1] = v;
        carm_om_call(r, "[]=", 2, args);
        return v;
    }
    if (carm_hash_of(r)) return carm_rt_hash_set(r, iv, v);
    carm_arr *a = arr_of(r);
    if (!a) carm_die("NoMethodError: undefined method '[]='");
    int64_t i = carm_rt_unbox(iv);
    if (i < 0) i += a->len;
    if (i < 0) carm_die("IndexError: index out of range");
    while (a->len <= i) carm_rt_arr_push(r, V_NIL);
    a->p[i] = v;
    return v;
}

VALUE carm_rt_push(VALUE r, VALUE v) {
    if (V_TYPE(r) == T_OBJECT) return carm_om_call(r, "<<", 1, &v);
    if (arr_of(r)) return carm_rt_arr_push(r, v);
    carm_str *s = str_of(r);
    if (s) {
        carm_str *x = str_of(v);
        if (!x) carm_die("TypeError: no implicit conversion into String");
        return carm_rt_str_cat_bytes(r, x->p, x->len);
    }
    carm_die("NoMethodError: undefined method '<<'");
}

/* ---- equality, ordering, arithmetic ---- */

int carm_val_eq(VALUE a, VALUE b) {
    if (a == b) return 1;
    int user_result = 0;
    if (carm_om_user_eq(a, b, &user_result)) return user_result;
    carm_str *x = str_of(a), *y = str_of(b);
    if (x != NULL) {
        if (y == NULL) return 0;
        if (x->len != y->len) return 0;
        if (memcmp(x->p, y->p, (size_t)x->len) != 0) return 0;
        return 1;
    }
    carm_arr *p = arr_of(a), *q = arr_of(b);
    if (p != NULL) {
        if (q == NULL) return 0;
        if (p->len != q->len) return 0;
        for (int64_t i = 0; i < p->len; i++) {
            if (!carm_val_eq(p->p[i], q->p[i])) return 0;
        }
        return 1;
    }
    carm_hash *ha = carm_hash_of(a), *hb = carm_hash_of(b);
    if (ha != NULL) {
        if (hb == NULL) return 0;
        if (ha->len != hb->len) return 0;
        for (int64_t i = 0; i < ha->len; i++) {
            if (!carm_rt_hash_has_key(b, ha->ents[i].key)) return 0;
            if (!carm_val_eq(ha->ents[i].val, carm_rt_hash_get(b, ha->ents[i].key))) return 0;
        }
        return 1;
    }
    return 0;
}

VALUE carm_rt_eq(VALUE a, VALUE b) { return V_BOOL(carm_val_eq(a, b)); }
VALUE carm_rt_ne(VALUE a, VALUE b) { return V_BOOL(!carm_val_eq(a, b)); }

int carm_val_cmp(VALUE a, VALUE b) {
    int user_result = 0;
    if (carm_om_user_cmp(a, b, &user_result)) return user_result;
    if (V_IS_FIX(a)) {
        if (V_IS_FIX(b)) {
            int64_t i = V_UNFIX(a), j = V_UNFIX(b);
            if (i < j) return -1;
            if (i > j) return 1;
            return 0;
        }
    }
    carm_str *x = str_of(a), *y = str_of(b);
    if (x != NULL) {
        if (y != NULL) {
            int64_t n = x->len < y->len ? x->len : y->len;
            int c = memcmp(x->p, y->p, (size_t)n);
            if (c < 0) return -1;
            if (c > 0) return 1;
            if (x->len < y->len) return -1;
            if (x->len > y->len) return 1;
            return 0;
        }
    }
    carm_arr *pa = arr_of(a), *pb = arr_of(b);
    if (pa != NULL) {
        if (pb != NULL) {
            int64_t n = pa->len < pb->len ? pa->len : pb->len;
            for (int64_t i = 0; i < n; i++) {
                int c = carm_val_cmp(pa->p[i], pb->p[i]);
                if (c != 0) return c;
            }
            if (pa->len < pb->len) return -1;
            if (pa->len > pb->len) return 1;
            return 0;
        }
    }
    if (V_IS_SYM(a)) {
        if (V_IS_SYM(b)) {
            int64_t la, lb;
            const char *na = carm_sym_name(a, &la), *nb = carm_sym_name(b, &lb);
            int64_t n = la < lb ? la : lb;
            int c = memcmp(na, nb, (size_t)n);
            if (c < 0) return -1;
            if (c > 0) return 1;
            if (la < lb) return -1;
            if (la > lb) return 1;
            return 0;
        }
    }
    carm_die("ArgumentError: comparison failed");
}

static VALUE user_op(VALUE a, const char *op, VALUE b) {
    return carm_om_call(a, op, 1, &b);
}

VALUE carm_rt_lt(VALUE a, VALUE b) {
    if (carm_om_respond(a, "<")) return V_BOOL(V_TRUTHY(user_op(a, "<", b)));
    return V_BOOL(carm_val_cmp(a, b) < 0);
}
VALUE carm_rt_le(VALUE a, VALUE b) { return V_BOOL(carm_val_cmp(a, b) <= 0); }
VALUE carm_rt_gt(VALUE a, VALUE b) { return V_BOOL(carm_val_cmp(a, b) > 0); }
VALUE carm_rt_ge(VALUE a, VALUE b) { return V_BOOL(carm_val_cmp(a, b) >= 0); }

static int64_t need_int(VALUE v) {
    if (!V_IS_FIX(v)) carm_die("TypeError: Integer expected");
    return V_UNFIX(v);
}

VALUE carm_rt_add(VALUE a, VALUE b) {
    if (V_TYPE(a) == T_OBJECT) return user_op(a, "+", b);
    if (V_IS_FIX(a) && V_IS_FIX(b)) return carm_rt_box(V_UNFIX(a) + V_UNFIX(b));
    carm_str *x = str_of(a), *y = str_of(b);
    if (x && y) {
        VALUE r = carm_rt_str_new(x->p, x->len);
        return carm_rt_str_cat_bytes(r, y->p, y->len);
    }
    carm_arr *p = arr_of(a), *q = arr_of(b);
    if (p && q) {
        VALUE r = carm_rt_arr_new(p->len + q->len);
        for (int64_t i = 0; i < p->len; i++) carm_rt_arr_push(r, p->p[i]);
        for (int64_t i = 0; i < q->len; i++) carm_rt_arr_push(r, q->p[i]);
        return r;
    }
    carm_die("TypeError: operands of + do not match");
}

VALUE carm_rt_sub(VALUE a, VALUE b) {
    if (V_TYPE(a) == T_OBJECT) return user_op(a, "-", b);
    carm_arr *p = arr_of(a), *q = arr_of(b);
    if (p != NULL) {
        if (q != NULL) {
            VALUE r = carm_rt_arr_new(p->len);
            for (int64_t i = 0; i < p->len; i++) {
                int found = 0;
                for (int64_t j = 0; j < q->len; j++) {
                    if (carm_val_eq(p->p[i], q->p[j])) { found = 1; break; }
                }
                if (!found) carm_rt_arr_push(r, p->p[i]);
            }
            return r;
        }
    }
    return carm_rt_box(need_int(a) - need_int(b));
}

VALUE carm_rt_pow(VALUE a, VALUE b) {
    int64_t base = need_int(a), e = need_int(b);
    if (e < 0) carm_die("carm: negative exponent needs Rational (not implemented yet)");
    int64_t r = 1;
    while (e > 0) {
        if (e & 1) {
            if (__builtin_mul_overflow(r, base, &r)) carm_die("carm: Integer overflow (arbitrary-precision Integer is not implemented yet)");
        }
        e >>= 1;
        if (e > 0) {
            if (__builtin_mul_overflow(base, base, &base)) carm_die("carm: Integer overflow (arbitrary-precision Integer is not implemented yet)");
        }
    }
    return carm_rt_box(r);
}

VALUE carm_rt_mul(VALUE a, VALUE b) {
    if (V_TYPE(a) == T_OBJECT) return user_op(a, "*", b);
    carm_str *x = str_of(a);
    if (x && V_IS_FIX(b)) {
        int64_t n = V_UNFIX(b);
        if (n < 0) carm_die("ArgumentError: negative argument");
        VALUE r = carm_rt_str_new("", 0);
        for (int64_t i = 0; i < n; i++) carm_rt_str_cat_bytes(r, x->p, x->len);
        return r;
    }
    int64_t p = need_int(a), q = need_int(b);
    int64_t res;
    if (__builtin_mul_overflow(p, q, &res)) carm_die("carm: Integer overflow (arbitrary-precision Integer is not implemented yet)");
    return carm_rt_box(res);
}

VALUE carm_rt_div(VALUE a, VALUE b) {
    if (V_TYPE(a) == T_OBJECT) return user_op(a, "/", b);
    int64_t x = need_int(a), y = need_int(b);
    if (y == 0) carm_die("divided by 0 (ZeroDivisionError)");
    int64_t q = x / y;
    if ((x % y != 0) && ((x ^ y) < 0)) q--;
    return carm_rt_box(q);
}

VALUE carm_rt_mod(VALUE a, VALUE b) {
    if (V_TYPE(a) == T_OBJECT) return user_op(a, "%", b);
    int64_t x = need_int(a), y = need_int(b);
    if (y == 0) carm_die("divided by 0 (ZeroDivisionError)");
    int64_t r = x % y;
    if (r != 0 && ((r ^ y) < 0)) r += y;
    return carm_rt_box(r);
}

/* ---- conversion and output ---- */

VALUE carm_rt_to_s(VALUE v) {
    if (str_of(v)) return v;
    if (V_TYPE(v) == T_OBJECT) return carm_om_to_s(v);
    if (V_TYPE(v) == T_CLASS) return carm_om_to_s(v);
    char buf[64];
    if (V_IS_FIX(v)) { int n = snprintf(buf, sizeof buf, "%lld", (long long)V_UNFIX(v)); return carm_rt_str_new(buf, n); }
    if (V_IS_SYM(v)) {
        int64_t n;
        const char *name = carm_sym_name(v, &n);
        return carm_rt_str_new(name, n);
    }
    if (v == V_NIL) return carm_rt_str_new("", 0);
    if (v == V_TRUE) return carm_rt_str_new("true", 4);
    if (v == V_FALSE) return carm_rt_str_new("false", 5);
    return carm_rt_inspect(v);
}

/* a symbol name that prints without quotes: identifier, optionally ending in ? ! or = */
static int is_alpha_(char c) {
    if (c >= 'a') { if (c <= 'z') return 1; }
    if (c >= 'A') { if (c <= 'Z') return 1; }
    if (c == '_') return 1;
    return 0;
}

static int is_digit_(char c) {
    if (c >= '0') { if (c <= '9') return 1; }
    return 0;
}

static int sym_simple(const char *p, int64_t n) {
    if (n == 0) return 0;
    if (!is_alpha_(p[0])) return 0;
    for (int64_t i = 1; i < n; i++) {
        char c = p[i];
        if (is_alpha_(c)) continue;
        if (is_digit_(c)) continue;
        if (i == n - 1) {
            if (c == '?') continue;
            if (c == '!') continue;
        }
        return 0;
    }
    return 1;
}

void carm_inspect_into(VALUE out, VALUE v) {
    char buf[64];
    carm_str *s = str_of(v);
    if (s) {
        carm_rt_str_cat_bytes(out, "\"", 1);
        for (int64_t i = 0; i < s->len; i++) {
            unsigned char c = (unsigned char)s->p[i];
            if (c == '"' || c == '\\') { char e[2] = { '\\', (char)c }; carm_rt_str_cat_bytes(out, e, 2); }
            else if (c == '\n') carm_rt_str_cat_bytes(out, "\\n", 2);
            else if (c == '\t') carm_rt_str_cat_bytes(out, "\\t", 2);
            else if (c == '\r') carm_rt_str_cat_bytes(out, "\\r", 2);
            else if (c == 0x1b) carm_rt_str_cat_bytes(out, "\\e", 2);
            else if (c < 0x20 || c == 0x7f) { int n = snprintf(buf, sizeof buf, "\\x%02X", c); carm_rt_str_cat_bytes(out, buf, n); }
            else carm_rt_str_cat_bytes(out, (const char *)&c, 1);
        }
        carm_rt_str_cat_bytes(out, "\"", 1);
        return;
    }
    carm_arr *a = arr_of(v);
    if (a) {
        carm_rt_str_cat_bytes(out, "[", 1);
        for (int64_t i = 0; i < a->len; i++) {
            if (i) carm_rt_str_cat_bytes(out, ", ", 2);
            carm_inspect_into(out, a->p[i]);
        }
        carm_rt_str_cat_bytes(out, "]", 1);
        return;
    }
    if (V_TYPE(v) == T_OBJECT) { carm_om_inspect_into(out, v); return; }
    if (V_TYPE(v) == T_CLASS) { carm_om_inspect_into(out, v); return; }
    carm_hash *hh = carm_hash_of(v);
    if (hh) {
        if (hh->len == 0) { carm_rt_str_cat_bytes(out, "{}", 2); return; }
        carm_rt_str_cat_bytes(out, "{", 1);
        for (int64_t i = 0; i < hh->len; i++) {
            if (i) carm_rt_str_cat_bytes(out, ", ", 2);
            VALUE k = hh->ents[i].key;
            if (V_IS_SYM(k)) {
                int64_t n;
                const char *name = carm_sym_name(k, &n);
                if (sym_simple(name, n)) {
                    carm_rt_str_cat_bytes(out, name, n);
                } else {
                    VALUE q = carm_rt_str_new(name, n);
                    carm_inspect_into(out, q);
                }
                carm_rt_str_cat_bytes(out, ": ", 2);
            } else {
                carm_inspect_into(out, k);
                carm_rt_str_cat_bytes(out, " => ", 4);
            }
            carm_inspect_into(out, hh->ents[i].val);
        }
        carm_rt_str_cat_bytes(out, "}", 1);
        return;
    }
    if (V_IS_SYM(v)) {
        int64_t n;
        const char *name = carm_sym_name(v, &n);
        if (sym_simple(name, n)) {
            carm_rt_str_cat_bytes(out, ":", 1);
            carm_rt_str_cat_bytes(out, name, n);
        } else {
            carm_rt_str_cat_bytes(out, ":", 1);
            VALUE q = carm_rt_str_new(name, n);
            carm_inspect_into(out, q);
        }
        return;
    }
    if (v == V_NIL) { carm_rt_str_cat_bytes(out, "nil", 3); return; }
    VALUE t = carm_rt_to_s(v);
    carm_str *x = str_of(t);
    carm_rt_str_cat_bytes(out, x->p, x->len);
}

VALUE carm_rt_inspect(VALUE v) {
    VALUE out = carm_rt_str_new("", 0);
    carm_inspect_into(out, v);
    return out;
}

static void emit(VALUE s, int nl) {
    carm_str *x = str_of(s);
    if (x->len) rt_write(1, x->p, x->len);
    int add_nl = 0;
    if (nl != 0) {
        add_nl = 1;
        if (x->len > 0) {
            if (x->p[x->len - 1] == '\n') add_nl = 0;
        }
    }
    if (add_nl) rt_write(1, "\n", 1);
}

static void puts_value(VALUE v) {
    carm_arr *a = arr_of(v);
    if (a) {
        if (a->len == 0) { return; }
        for (int64_t i = 0; i < a->len; i++) puts_value(a->p[i]);
        return;
    }
    emit(carm_rt_to_s(v), 1);
}

VALUE carm_rt_puts(VALUE v) {
    carm_arr *a = arr_of(v);
    if (a && a->len == 0) { rt_write(1, "\n", 1); return V_NIL; }
    puts_value(v);
    return V_NIL;
}

VALUE carm_rt_print(VALUE v) {
    emit(carm_rt_to_s(v), 0);
    return V_NIL;
}

VALUE carm_rt_p(VALUE v) {
    emit(carm_rt_inspect(v), 1);
    return v;
}
