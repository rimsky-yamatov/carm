/* Builtin methods called by name (receiver type decided at run time). */
#include <stdlib.h>
#include <string.h>

#include "carm_rt.h"
#include "carm_rt_api.h"

static VALUE str_c(const char *s) { return carm_rt_str_new(s, (int64_t)strlen(s)); }

static int is_name(const char *name, const char *want) { return strcmp(name, want) == 0; }

static void no_method(const char *name) {
    VALUE m = str_c("NoMethodError: undefined method '");
    carm_rt_str_cat_bytes(m, name, (int64_t)strlen(name));
    carm_rt_str_cat_bytes(m, "'", 1);
    carm_str *s = carm_str_of(m);
    carm_die(s->p);
}

static carm_str *need_str(VALUE v) {
    carm_str *s = carm_str_of(v);
    if (!s) carm_die("TypeError: String expected");
    return s;
}

static int64_t need_int(VALUE v) {
    if (!V_IS_FIX(v)) carm_die("TypeError: Integer expected");
    return V_UNFIX(v);
}

static int is_space(char c) {
    if (c == ' ') return 1;
    if (c == '\t') return 1;
    if (c == '\n') return 1;
    if (c == '\r') return 1;
    if (c == '\f') return 1;
    if (c == '\v') return 1;
    return 0;
}

static int64_t char_len_at(const carm_str *s, int64_t i) {
    int64_t n = 1;
    while (i + n < s->len) {
        if (((unsigned char)s->p[i + n] & 0xC0) != 0x80) break;
        n++;
    }
    return n;
}

static int64_t utf8_count(const carm_str *s) {
    int64_t n = 0;
    for (int64_t i = 0; i < s->len; i++) {
        if (((unsigned char)s->p[i] & 0xC0) != 0x80) n++;
    }
    return n;
}

/* ---- strings ---- */

static VALUE str_map_ascii(carm_str *s, int mode) {
    VALUE r = carm_rt_str_new(s->p, s->len);
    carm_str *o = carm_str_of(r);
    for (int64_t i = 0; i < o->len; i++) {
        char c = o->p[i];
        if (mode == 0) { if (c >= 'a') { if (c <= 'z') o->p[i] = (char)(c - 32); } }
        else if (mode == 1) { if (c >= 'A') { if (c <= 'Z') o->p[i] = (char)(c + 32); } }
        else if (mode == 2) {
            if (i == 0) { if (c >= 'a') { if (c <= 'z') o->p[i] = (char)(c - 32); } }
            else { if (c >= 'A') { if (c <= 'Z') o->p[i] = (char)(c + 32); } }
        }
    }
    return r;
}

static VALUE str_reverse(carm_str *s) {
    VALUE r = carm_rt_str_new("", 0);
    int64_t end = s->len;
    while (end > 0) {
        int64_t start = end - 1;
        while (start > 0) {
            if (((unsigned char)s->p[start] & 0xC0) != 0x80) break;
            start--;
        }
        carm_rt_str_cat_bytes(r, s->p + start, end - start);
        end = start;
    }
    return r;
}

static VALUE str_strip(carm_str *s, int left, int right) {
    int64_t a = 0, b = s->len;
    if (left) { while (a < b) { if (!is_space(s->p[a])) break; a++; } }
    if (right) { while (b > a) { if (!is_space(s->p[b - 1])) break; b--; } }
    return carm_rt_str_new(s->p + a, b - a);
}

static VALUE str_chars(carm_str *s) {
    VALUE a = carm_rt_arr_new(s->len);
    int64_t i = 0;
    while (i < s->len) {
        int64_t n = char_len_at(s, i);
        carm_rt_arr_push(a, carm_rt_str_new(s->p + i, n));
        i += n;
    }
    return a;
}

static VALUE str_split(carm_str *s, VALUE sepv) {
    VALUE a = carm_rt_arr_new(4);
    if (sepv == V_NIL) {
        int64_t i = 0;
        while (i < s->len) {
            while (i < s->len) { if (!is_space(s->p[i])) break; i++; }
            if (i >= s->len) break;
            int64_t j = i;
            while (j < s->len) { if (is_space(s->p[j])) break; j++; }
            carm_rt_arr_push(a, carm_rt_str_new(s->p + i, j - i));
            i = j;
        }
        return a;
    }
    carm_str *sep = need_str(sepv);
    if (sep->len == 0) return str_chars(s);
    int64_t start = 0;
    for (int64_t i = 0; i + sep->len <= s->len;) {
        if (memcmp(s->p + i, sep->p, (size_t)sep->len) == 0) {
            carm_rt_arr_push(a, carm_rt_str_new(s->p + start, i - start));
            i += sep->len;
            start = i;
        } else {
            i++;
        }
    }
    carm_rt_arr_push(a, carm_rt_str_new(s->p + start, s->len - start));
    /* trailing empty fields are dropped */
    carm_arr *arr = carm_arr_of(a);
    while (arr->len > 0) {
        carm_str *last = carm_str_of(arr->p[arr->len - 1]);
        if (last->len != 0) break;
        arr->len--;
    }
    return a;
}

static int64_t str_find(carm_str *s, carm_str *t) {
    if (t->len == 0) return 0;
    for (int64_t i = 0; i + t->len <= s->len; i++) {
        if (memcmp(s->p + i, t->p, (size_t)t->len) == 0) return i;
    }
    return -1;
}

static int64_t byte_to_char_index(carm_str *s, int64_t byte) {
    int64_t n = 0;
    for (int64_t i = 0; i < byte; i++) {
        if (((unsigned char)s->p[i] & 0xC0) != 0x80) n++;
    }
    return n;
}

static VALUE str_to_i(carm_str *s) {
    int64_t i = 0, sign = 1, v = 0;
    while (i < s->len) { if (!is_space(s->p[i])) break; i++; }
    if (i < s->len) {
        if (s->p[i] == '-') { sign = -1; i++; }
        else if (s->p[i] == '+') i++;
    }
    while (i < s->len) {
        char c = s->p[i];
        if (c >= '0') {
            if (c <= '9') { v = v * 10 + (c - '0'); i++; continue; }
        }
        if (c == '_') { i++; continue; }
        break;
    }
    return carm_rt_box(sign * v);
}

static VALUE str_pad(carm_str *s, int64_t width, carm_str *pad, int mode) {
    int64_t len = utf8_count(s);
    if (width <= len) return carm_rt_str_new(s->p, s->len);
    if (pad->len == 0) carm_die("ArgumentError: zero width padding");
    int64_t total = width - len;
    int64_t left = 0, right = 0;
    if (mode == 0) right = total;
    else if (mode == 1) left = total;
    else { left = total / 2; right = total - left; }
    VALUE r = carm_rt_str_new("", 0);
    for (int64_t i = 0; i < left; i++) carm_rt_str_cat_bytes(r, pad->p + (i % pad->len), 1);
    carm_rt_str_cat_bytes(r, s->p, s->len);
    for (int64_t i = 0; i < right; i++) carm_rt_str_cat_bytes(r, pad->p + (i % pad->len), 1);
    return r;
}

/* ---- arrays ---- */

static void join_into(VALUE out, carm_arr *a, const char *sep, int64_t seplen, int *first) {
    for (int64_t i = 0; i < a->len; i++) {
        carm_arr *sub = carm_arr_of(a->p[i]);
        if (sub) { join_into(out, sub, sep, seplen, first); continue; }
        if (!*first) carm_rt_str_cat_bytes(out, sep, seplen);
        *first = 0;
        carm_rt_str_cat_value(out, a->p[i]);
    }
}

static void flatten_into(VALUE out, carm_arr *a) {
    for (int64_t i = 0; i < a->len; i++) {
        carm_arr *sub = carm_arr_of(a->p[i]);
        if (sub) flatten_into(out, sub);
        else carm_rt_arr_push(out, a->p[i]);
    }
}

static int cmp_values(const void *x, const void *y) {
    return carm_val_cmp(*(const VALUE *)x, *(const VALUE *)y);
}

static VALUE arr_copy(carm_arr *a) {
    VALUE r = carm_rt_arr_new(a->len);
    for (int64_t i = 0; i < a->len; i++) carm_rt_arr_push(r, a->p[i]);
    return r;
}

static VALUE hash_copy(VALUE h) {
    carm_hash *t = carm_hash_of(h);
    VALUE r = carm_rt_hash_new_default(t->def);
    for (int64_t i = 0; i < t->len; i++) carm_rt_hash_set(r, t->ents[i].key, t->ents[i].val);
    return r;
}

static int64_t arr_index_of(carm_arr *a, VALUE v) {
    for (int64_t i = 0; i < a->len; i++) {
        if (carm_val_eq(a->p[i], v)) return i;
    }
    return -1;
}

static VALUE int_to_s_base(int64_t v, int64_t base) {
    if (base < 2) carm_die("ArgumentError: invalid radix");
    if (base > 36) carm_die("ArgumentError: invalid radix");
    char buf[80];
    int n = 0;
    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    if (u == 0) buf[n++] = '0';
    while (u > 0) {
        int d = (int)(u % (uint64_t)base);
        buf[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        u /= (uint64_t)base;
    }
    if (v < 0) buf[n++] = '-';
    VALUE r = carm_rt_str_new("", 0);
    while (n > 0) { n--; carm_rt_str_cat_bytes(r, &buf[n], 1); }
    return r;
}

/* ---- dispatch ---- */

VALUE carm_rt_send0(VALUE r, VALUE sym) {
    if (V_TYPE(r) == T_OBJECT) return carm_rt_sendv(r, sym, 0, NULL);
    if (V_TYPE(r) == T_CLASS) return carm_rt_sendv(r, sym, 0, NULL);
    const char *name = carm_sym_name(sym, NULL);

    if (V_IS_FIX(r)) {
        int64_t i = V_UNFIX(r);
        if (is_name(name, "abs")) return carm_rt_box(i < 0 ? -i : i);
        if (is_name(name, "even?")) return V_BOOL((i & 1) == 0);
        if (is_name(name, "odd?")) return V_BOOL((i & 1) != 0);
        if (is_name(name, "zero?")) return V_BOOL(i == 0);
        if (is_name(name, "positive?")) return V_BOOL(i > 0);
        if (is_name(name, "negative?")) return V_BOOL(i < 0);
        if (is_name(name, "succ")) return carm_rt_box(i + 1);
        if (is_name(name, "next")) return carm_rt_box(i + 1);
        if (is_name(name, "pred")) return carm_rt_box(i - 1);
        if (is_name(name, "to_i")) return r;
        if (is_name(name, "to_int")) return r;
        if (is_name(name, "ord")) return r;
        if (is_name(name, "chr")) {
            char c = (char)i;
            return carm_rt_str_new(&c, 1);
        }
    }

    carm_str *s = carm_str_of(r);
    if (s) {
        if (is_name(name, "upcase")) return str_map_ascii(s, 0);
        if (is_name(name, "downcase")) return str_map_ascii(s, 1);
        if (is_name(name, "capitalize")) return str_map_ascii(s, 2);
        if (is_name(name, "reverse")) return str_reverse(s);
        if (is_name(name, "strip")) return str_strip(s, 1, 1);
        if (is_name(name, "lstrip")) return str_strip(s, 1, 0);
        if (is_name(name, "rstrip")) return str_strip(s, 0, 1);
        if (is_name(name, "chars")) return str_chars(s);
        if (is_name(name, "split")) return str_split(s, V_NIL);
        if (is_name(name, "to_i")) return str_to_i(s);
        if (is_name(name, "to_sym")) return carm_rt_sym(s->p, s->len);
        if (is_name(name, "intern")) return carm_rt_sym(s->p, s->len);
        if (is_name(name, "ord")) {
            if (s->len == 0) carm_die("ArgumentError: empty string");
            int64_t n = char_len_at(s, 0);
            int64_t cp = (unsigned char)s->p[0];
            if (n == 2) cp = ((cp & 0x1F) << 6) | ((unsigned char)s->p[1] & 0x3F);
            else if (n == 3) cp = ((cp & 0x0F) << 12) | (((unsigned char)s->p[1] & 0x3F) << 6) | ((unsigned char)s->p[2] & 0x3F);
            else if (n == 4) cp = ((cp & 0x07) << 18) | (((unsigned char)s->p[1] & 0x3F) << 12) | (((unsigned char)s->p[2] & 0x3F) << 6) | ((unsigned char)s->p[3] & 0x3F);
            return carm_rt_box(cp);
        }
        if (is_name(name, "chomp")) {
            int64_t n = s->len;
            if (n > 0) { if (s->p[n - 1] == '\n') n--; }
            return carm_rt_str_new(s->p, n);
        }
        if (is_name(name, "freeze")) return r;
        if (is_name(name, "dup")) return carm_rt_str_new(s->p, s->len);
        if (is_name(name, "itself")) return r;
    }

    carm_arr *a = carm_arr_of(r);
    if (a) {
        if (is_name(name, "pop")) {
            if (a->len == 0) return V_NIL;
            return a->p[--a->len];
        }
        if (is_name(name, "first")) {
            if (a->len == 0) return V_NIL;
            return a->p[0];
        }
        if (is_name(name, "last")) {
            if (a->len == 0) return V_NIL;
            return a->p[a->len - 1];
        }
        if (is_name(name, "shift")) {
            if (a->len == 0) return V_NIL;
            VALUE v = a->p[0];
            for (int64_t i = 1; i < a->len; i++) a->p[i - 1] = a->p[i];
            a->len--;
            return v;
        }
        if (is_name(name, "reverse")) {
            VALUE out = carm_rt_arr_new(a->len);
            for (int64_t i = a->len - 1; i >= 0; i--) carm_rt_arr_push(out, a->p[i]);
            return out;
        }
        if (is_name(name, "sort")) {
            VALUE out = arr_copy(a);
            carm_arr *o = carm_arr_of(out);
            if (o->len > 1) qsort(o->p, (size_t)o->len, sizeof(VALUE), cmp_values);
            return out;
        }
        if (is_name(name, "min") || is_name(name, "max")) {
            if (a->len == 0) return V_NIL;
            int want_max = is_name(name, "max");
            VALUE best = a->p[0];
            for (int64_t i = 1; i < a->len; i++) {
                int c = carm_val_cmp(a->p[i], best);
                if (want_max) { if (c > 0) best = a->p[i]; }
                else { if (c < 0) best = a->p[i]; }
            }
            return best;
        }
        if (is_name(name, "sum")) {
            VALUE acc = V_FIX(0);
            for (int64_t i = 0; i < a->len; i++) acc = carm_rt_add(acc, a->p[i]);
            return acc;
        }
        if (is_name(name, "join")) {
            VALUE out = carm_rt_str_new("", 0);
            int first = 1;
            join_into(out, a, "", 0, &first);
            return out;
        }
        if (is_name(name, "uniq")) {
            VALUE out = carm_rt_arr_new(a->len);
            carm_arr *o = carm_arr_of(out);
            for (int64_t i = 0; i < a->len; i++) {
                if (arr_index_of(o, a->p[i]) < 0) carm_rt_arr_push(out, a->p[i]);
            }
            return out;
        }
        if (is_name(name, "flatten")) {
            VALUE out = carm_rt_arr_new(a->len);
            flatten_into(out, a);
            return out;
        }
        if (is_name(name, "compact")) {
            VALUE out = carm_rt_arr_new(a->len);
            for (int64_t i = 0; i < a->len; i++) { if (a->p[i] != V_NIL) carm_rt_arr_push(out, a->p[i]); }
            return out;
        }
        if (is_name(name, "clear")) { a->len = 0; return r; }
        if (is_name(name, "dup")) return arr_copy(a);
        if (is_name(name, "to_a")) return r;
        if (is_name(name, "count")) return carm_rt_box(a->len);
        if (is_name(name, "freeze")) return r;
        if (is_name(name, "itself")) return r;
    }

    carm_hash *h = carm_hash_of(r);
    if (h) {
        if (is_name(name, "keys")) return carm_rt_keys(r);
        if (is_name(name, "values")) return carm_rt_values(r);
        if (is_name(name, "to_a")) {
            VALUE out = carm_rt_arr_new(h->len);
            for (int64_t i = 0; i < h->len; i++) carm_rt_arr_push(out, carm_rt_hash_pair_at(r, i));
            return out;
        }
        if (is_name(name, "clear")) { h->len = 0; return r; }
        if (is_name(name, "dup")) return hash_copy(r);
        if (is_name(name, "count")) return carm_rt_box(h->len);
        if (is_name(name, "freeze")) return r;
        if (is_name(name, "itself")) return r;
    }

    if (V_IS_SYM(r)) {
        if (is_name(name, "to_sym")) return r;
        if (is_name(name, "to_s")) return carm_rt_to_s(r);
        if (is_name(name, "name")) return carm_rt_to_s(r);
        if (is_name(name, "length")) { int64_t n; carm_sym_name(r, &n); return carm_rt_box(n); }
    }

    if (r == V_NIL) {
        if (is_name(name, "to_a")) return carm_rt_arr_new(0);
        if (is_name(name, "to_i")) return V_FIX(0);
    }

    if (is_name(name, "nil?")) return V_BOOL(r == V_NIL);
    if (is_name(name, "class")) return carm_rt_class_of(r);
    if (is_name(name, "freeze")) return r;
    if (is_name(name, "itself")) return r;
    if (is_name(name, "dup")) return r;
    if (is_name(name, "frozen?")) {
        if (V_IS_HEAP(r)) return V_FALSE;
        return V_TRUE;
    }
    no_method(name);
    return V_NIL;
}

VALUE carm_rt_send1(VALUE r, VALUE sym, VALUE x) {
    if (V_TYPE(r) == T_OBJECT) return carm_rt_sendv(r, sym, 1, &x);
    if (V_TYPE(r) == T_CLASS) return carm_rt_sendv(r, sym, 1, &x);
    const char *name = carm_sym_name(sym, NULL);

    if (V_IS_FIX(r)) {
        int64_t i = V_UNFIX(r);
        if (is_name(name, "to_s")) return int_to_s_base(i, need_int(x));
        if (is_name(name, "gcd")) {
            int64_t p = i < 0 ? -i : i, q = need_int(x);
            if (q < 0) q = -q;
            while (q != 0) { int64_t t = p % q; p = q; q = t; }
            return carm_rt_box(p);
        }
        if (is_name(name, "pow")) return carm_rt_pow(r, x);
        if (is_name(name, "fdiv")) carm_die("carm: Float is not implemented yet");
    }

    carm_str *s = carm_str_of(r);
    if (s) {
        if (is_name(name, "split")) return str_split(s, x);
        if (is_name(name, "include?")) return V_BOOL(str_find(s, need_str(x)) >= 0);
        if (is_name(name, "start_with?")) {
            carm_str *t = need_str(x);
            if (t->len > s->len) return V_FALSE;
            return V_BOOL(memcmp(s->p, t->p, (size_t)t->len) == 0);
        }
        if (is_name(name, "end_with?")) {
            carm_str *t = need_str(x);
            if (t->len > s->len) return V_FALSE;
            return V_BOOL(memcmp(s->p + s->len - t->len, t->p, (size_t)t->len) == 0);
        }
        if (is_name(name, "index")) {
            int64_t b = str_find(s, need_str(x));
            if (b < 0) return V_NIL;
            return carm_rt_box(byte_to_char_index(s, b));
        }
        if (is_name(name, "ljust")) return str_pad(s, need_int(x), carm_str_of(carm_rt_str_new(" ", 1)), 0);
        if (is_name(name, "rjust")) return str_pad(s, need_int(x), carm_str_of(carm_rt_str_new(" ", 1)), 1);
        if (is_name(name, "center")) return str_pad(s, need_int(x), carm_str_of(carm_rt_str_new(" ", 1)), 2);
        if (is_name(name, "<<")) return carm_rt_push(r, x);
        if (is_name(name, "concat")) return carm_rt_push(r, x);
        if (is_name(name, "chomp")) {
            carm_str *t = need_str(x);
            if (t->len <= s->len) {
                if (memcmp(s->p + s->len - t->len, t->p, (size_t)t->len) == 0) return carm_rt_str_new(s->p, s->len - t->len);
            }
            return carm_rt_str_new(s->p, s->len);
        }
    }

    carm_arr *a = carm_arr_of(r);
    if (a) {
        if (is_name(name, "push")) return carm_rt_arr_push(r, x);
        if (is_name(name, "append")) return carm_rt_arr_push(r, x);
        if (is_name(name, "unshift") || is_name(name, "prepend")) {
            carm_rt_arr_push(r, V_NIL);
            for (int64_t i = a->len - 1; i > 0; i--) a->p[i] = a->p[i - 1];
            a->p[0] = x;
            return r;
        }
        if (is_name(name, "concat")) {
            carm_arr *b = carm_arr_of(x);
            if (!b) carm_die("TypeError: Array expected");
            int64_t n = b->len;
            for (int64_t i = 0; i < n; i++) carm_rt_arr_push(r, b->p[i]);
            return r;
        }
        if (is_name(name, "include?")) return V_BOOL(arr_index_of(a, x) >= 0);
        if (is_name(name, "index")) {
            int64_t i = arr_index_of(a, x);
            if (i < 0) return V_NIL;
            return carm_rt_box(i);
        }
        if (is_name(name, "count")) {
            int64_t n = 0;
            for (int64_t i = 0; i < a->len; i++) { if (carm_val_eq(a->p[i], x)) n++; }
            return carm_rt_box(n);
        }
        if (is_name(name, "join")) {
            VALUE out = carm_rt_str_new("", 0);
            carm_str *sep = need_str(x);
            int first = 1;
            join_into(out, a, sep->p, sep->len, &first);
            return out;
        }
        if (is_name(name, "take") || is_name(name, "first")) {
            int64_t n = need_int(x);
            if (n < 0) carm_die("ArgumentError: negative array size");
            if (n > a->len) n = a->len;
            VALUE out = carm_rt_arr_new(n);
            for (int64_t i = 0; i < n; i++) carm_rt_arr_push(out, a->p[i]);
            return out;
        }
        if (is_name(name, "drop")) {
            int64_t n = need_int(x);
            if (n < 0) carm_die("ArgumentError: attempt to drop negative size");
            VALUE out = carm_rt_arr_new(a->len);
            for (int64_t i = n; i < a->len; i++) carm_rt_arr_push(out, a->p[i]);
            return out;
        }
        if (is_name(name, "last")) {
            int64_t n = need_int(x);
            if (n < 0) carm_die("ArgumentError: negative array size");
            if (n > a->len) n = a->len;
            VALUE out = carm_rt_arr_new(n);
            for (int64_t i = a->len - n; i < a->len; i++) carm_rt_arr_push(out, a->p[i]);
            return out;
        }
        if (is_name(name, "delete")) {
            VALUE found = V_NIL;
            int64_t w = 0;
            for (int64_t i = 0; i < a->len; i++) {
                if (carm_val_eq(a->p[i], x)) { found = a->p[i]; continue; }
                a->p[w++] = a->p[i];
            }
            a->len = w;
            return found;
        }
        if (is_name(name, "delete_at")) {
            int64_t i = need_int(x);
            if (i < 0) i += a->len;
            if (i < 0) return V_NIL;
            if (i >= a->len) return V_NIL;
            VALUE v = a->p[i];
            for (int64_t k = i + 1; k < a->len; k++) a->p[k - 1] = a->p[k];
            a->len--;
            return v;
        }
        if (is_name(name, "fill")) {
            for (int64_t i = 0; i < a->len; i++) a->p[i] = x;
            return r;
        }
    }

    carm_hash *h = carm_hash_of(r);
    if (h) {
        if (is_name(name, "key?") || is_name(name, "has_key?") || is_name(name, "include?") || is_name(name, "member?")) return carm_rt_hash_has_key(r, x);
        if (is_name(name, "delete")) return carm_rt_hash_delete(r, x);
        if (is_name(name, "fetch")) {
            if (carm_rt_hash_has_key(r, x) == V_FALSE) {
                VALUE m = str_c("KeyError: key not found: ");
                carm_rt_str_cat_value(m, carm_rt_inspect(x));
                carm_die(carm_str_of(m)->p);
            }
            return carm_rt_hash_get(r, x);
        }
        if (is_name(name, "merge")) {
            carm_hash *o = carm_hash_of(x);
            if (!o) carm_die("TypeError: Hash expected");
            VALUE out = hash_copy(r);
            for (int64_t i = 0; i < o->len; i++) carm_rt_hash_set(out, o->ents[i].key, o->ents[i].val);
            return out;
        }
    }

    if (V_IS_SYM(r)) {
        if (is_name(name, "<=>")) return V_FIX(carm_val_cmp(r, x));
    }
    if (is_name(name, "is_a?")) return carm_rt_is_a(r, need_int(x));
    if (is_name(name, "==")) return carm_rt_eq(r, x);
    if (is_name(name, "<=>")) return V_FIX(carm_val_cmp(r, x));
    no_method(name);
    return V_NIL;
}

VALUE carm_rt_send2(VALUE r, VALUE sym, VALUE x, VALUE y) {
    if (V_TYPE(r) == T_OBJECT) {
        VALUE args[2];
        args[0] = x;
        args[1] = y;
        return carm_rt_sendv(r, sym, 2, args);
    }
    if (V_TYPE(r) == T_CLASS) {
        VALUE args[2];
        args[0] = x;
        args[1] = y;
        return carm_rt_sendv(r, sym, 2, args);
    }
    const char *name = carm_sym_name(sym, NULL);
    carm_str *s = carm_str_of(r);
    if (s) {
        if (is_name(name, "ljust")) return str_pad(s, need_int(x), need_str(y), 0);
        if (is_name(name, "rjust")) return str_pad(s, need_int(x), need_str(y), 1);
        if (is_name(name, "center")) return str_pad(s, need_int(x), need_str(y), 2);
    }
    carm_hash *h = carm_hash_of(r);
    if (h) {
        if (is_name(name, "fetch")) {
            if (carm_rt_hash_has_key(r, x) == V_FALSE) return y;
            return carm_rt_hash_get(r, x);
        }
        if (is_name(name, "store")) return carm_rt_hash_set(r, x, y);
    }
    carm_arr *a = carm_arr_of(r);
    if (a) {
        if (is_name(name, "insert")) {
            int64_t i = need_int(x);
            if (i < 0) i += a->len + 1;
            if (i < 0) carm_die("IndexError: index out of range");
            while (a->len < i) carm_rt_arr_push(r, V_NIL);
            carm_rt_arr_push(r, V_NIL);
            for (int64_t k = a->len - 1; k > i; k--) a->p[k] = a->p[k - 1];
            a->p[i] = y;
            return r;
        }
    }
    if (V_IS_FIX(r)) {
        if (is_name(name, "between?")) {
            int64_t i = V_UNFIX(r);
            if (i < need_int(x)) return V_FALSE;
            return V_BOOL(i <= need_int(y));
        }
        if (is_name(name, "clamp")) {
            int64_t i = V_UNFIX(r), lo = need_int(x), hi = need_int(y);
            if (i < lo) return x;
            if (i > hi) return y;
            return r;
        }
    }
    no_method(name);
    return V_NIL;
}

/* class codes: 1 Integer, 2 Numeric, 3 String, 4 Array, 5 Hash, 6 Symbol, 7 NilClass, 8 TrueClass,
 * 9 FalseClass, 10 Object, 11 Comparable, 12 Enumerable */
VALUE carm_rt_is_a(VALUE v, int64_t cls) {
    switch (cls) {
    case 1: case 2: return V_BOOL(V_IS_FIX(v));
    case 3: return V_BOOL(carm_str_of(v) != NULL);
    case 4: return V_BOOL(carm_arr_of(v) != NULL);
    case 5: return V_BOOL(carm_hash_of(v) != NULL);
    case 6: return V_BOOL(V_IS_SYM(v));
    case 7: return V_BOOL(v == V_NIL);
    case 8: return V_BOOL(v == V_TRUE);
    case 9: return V_BOOL(v == V_FALSE);
    case 10: return V_TRUE;
    case 11: return V_BOOL(V_IS_FIX(v) || carm_str_of(v) != NULL);
    case 12: return V_BOOL(carm_arr_of(v) != NULL || carm_hash_of(v) != NULL);
    default: return V_FALSE;
    }
}

VALUE carm_rt_array_new_n(VALUE n, VALUE fill) {
    int64_t k = need_int(n);
    if (k < 0) carm_die("ArgumentError: negative array size");
    VALUE a = carm_rt_arr_new(k);
    for (int64_t i = 0; i < k; i++) carm_rt_arr_push(a, fill);
    return a;
}

VALUE carm_rt_range_a(VALUE lo, VALUE hi, int64_t exclusive) {
    int64_t a = need_int(lo), b = need_int(hi);
    if (exclusive) b--;
    VALUE r = carm_rt_arr_new(b >= a ? b - a + 1 : 0);
    for (int64_t i = a; i <= b; i++) carm_rt_arr_push(r, V_FIX(i));
    return r;
}

typedef struct {
    VALUE key, val;
    int64_t pos;
} keyed;

static int cmp_keyed(const void *x, const void *y) {
    const keyed *p = x, *q = y;
    int c = carm_val_cmp(p->key, q->key);
    if (c != 0) return c;
    if (p->pos < q->pos) return -1;
    if (p->pos > q->pos) return 1;
    return 0;
}

static keyed *keyed_of(VALUE elems, VALUE keys, int64_t *n) {
    carm_arr *e = carm_arr_of(elems), *k = carm_arr_of(keys);
    *n = e->len;
    keyed *t = malloc((size_t)(e->len ? e->len : 1) * sizeof *t);
    if (!t) carm_die("carm: out of memory");
    for (int64_t i = 0; i < e->len; i++) {
        t[i].key = k->p[i];
        t[i].val = e->p[i];
        t[i].pos = i;
    }
    return t;
}

VALUE carm_rt_sort_by(VALUE elems, VALUE keys) {
    int64_t n;
    keyed *t = keyed_of(elems, keys, &n);
    if (n > 1) qsort(t, (size_t)n, sizeof *t, cmp_keyed);
    VALUE out = carm_rt_arr_new(n);
    for (int64_t i = 0; i < n; i++) carm_rt_arr_push(out, t[i].val);
    free(t);
    return out;
}

VALUE carm_rt_minmax_by(VALUE elems, VALUE keys, int64_t want_max) {
    carm_arr *e = carm_arr_of(elems), *k = carm_arr_of(keys);
    if (e->len == 0) return V_NIL;
    int64_t best = 0;
    for (int64_t i = 1; i < e->len; i++) {
        int c = carm_val_cmp(k->p[i], k->p[best]);
        if (want_max) { if (c > 0) best = i; }
        else { if (c < 0) best = i; }
    }
    return e->p[best];
}

VALUE carm_rt_group_by(VALUE elems, VALUE keys) {
    carm_arr *e = carm_arr_of(elems), *k = carm_arr_of(keys);
    VALUE h = carm_rt_hash_new();
    for (int64_t i = 0; i < e->len; i++) {
        VALUE cur = carm_rt_hash_get(h, k->p[i]);
        if (cur == V_NIL) {
            cur = carm_rt_arr_new(4);
            carm_rt_hash_set(h, k->p[i], cur);
        }
        carm_rt_arr_push(cur, e->p[i]);
    }
    return h;
}

/* Range#=== for Integer ranges: false for anything that is not an Integer */
VALUE carm_rt_range_eqq(VALUE v, VALUE lo, VALUE hi, int64_t exclusive) {
    if (!V_IS_FIX(v)) return V_FALSE;
    int64_t x = V_UNFIX(v), a = V_UNFIX(lo), b = V_UNFIX(hi);
    if (x < a) return V_FALSE;
    if (exclusive) return V_BOOL(x < b);
    return V_BOOL(x <= b);
}
