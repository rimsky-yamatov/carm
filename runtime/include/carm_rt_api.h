/* Functions the generated code calls (all arguments and results are i64 / VALUE / pointers). */
#ifndef CARM_RT_API_H
#define CARM_RT_API_H
#include "carm_value.h"

VALUE carm_rt_box(int64_t i);
int64_t carm_rt_unbox(VALUE v);

VALUE carm_rt_str_new(const char *p, int64_t len);
VALUE carm_rt_str_cat_bytes(VALUE s, const char *p, int64_t len);
VALUE carm_rt_str_cat_value(VALUE s, VALUE v);
VALUE carm_rt_arr_new(int64_t cap);
VALUE carm_rt_arr_push(VALUE a, VALUE v);

int64_t carm_rt_len(VALUE v);
VALUE carm_rt_empty_p(VALUE v);
VALUE carm_rt_index(VALUE r, VALUE i);
VALUE carm_rt_index_set(VALUE r, VALUE i, VALUE v);
VALUE carm_rt_push(VALUE r, VALUE v);

VALUE carm_rt_add(VALUE a, VALUE b);
VALUE carm_rt_sub(VALUE a, VALUE b);
VALUE carm_rt_mul(VALUE a, VALUE b);
VALUE carm_rt_div(VALUE a, VALUE b);
VALUE carm_rt_mod(VALUE a, VALUE b);
VALUE carm_rt_eq(VALUE a, VALUE b);
VALUE carm_rt_ne(VALUE a, VALUE b);
VALUE carm_rt_lt(VALUE a, VALUE b);
VALUE carm_rt_le(VALUE a, VALUE b);
VALUE carm_rt_gt(VALUE a, VALUE b);
VALUE carm_rt_ge(VALUE a, VALUE b);

VALUE carm_rt_puts(VALUE v);
VALUE carm_rt_print(VALUE v);
VALUE carm_rt_p(VALUE v);
VALUE carm_rt_to_s(VALUE v);
VALUE carm_rt_inspect(VALUE v);


/* symbols */
VALUE carm_rt_sym(const char *p, int64_t len);
const char *carm_sym_name(VALUE sym, int64_t *len);

/* hashes */
VALUE carm_rt_hash_new(void);
VALUE carm_rt_hash_new_default(VALUE def);
VALUE carm_rt_hash_set(VALUE h, VALUE k, VALUE v);
VALUE carm_rt_hash_get(VALUE h, VALUE k);
VALUE carm_rt_hash_key_at(VALUE h, int64_t i);
VALUE carm_rt_hash_value_at(VALUE h, int64_t i);
VALUE carm_rt_hash_pair_at(VALUE h, int64_t i);
VALUE carm_rt_hash_delete(VALUE h, VALUE k);
VALUE carm_rt_hash_has_key(VALUE h, VALUE k);
VALUE carm_rt_keys(VALUE h);
VALUE carm_rt_values(VALUE h);
int carm_val_eq(VALUE a, VALUE b);
int carm_val_cmp(VALUE a, VALUE b);
uint64_t carm_val_hash(VALUE v);
void carm_inspect_into(VALUE out, VALUE v);

/* generic iteration (arrays and hashes) */
int64_t carm_rt_iter_len(VALUE r);
VALUE carm_rt_iter_at(VALUE r, int64_t i);
VALUE carm_rt_splat(VALUE e, int64_t idx);
VALUE carm_rt_new_like(VALUE r);
VALUE carm_rt_collect(VALUE res, VALUE e);

/* dynamic method calls on builtin types */
VALUE carm_rt_send0(VALUE recv, VALUE name);
VALUE carm_rt_send1(VALUE recv, VALUE name, VALUE a);
VALUE carm_rt_send2(VALUE recv, VALUE name, VALUE a, VALUE b);
VALUE carm_rt_is_a(VALUE v, int64_t cls);
VALUE carm_rt_array_new_n(VALUE n, VALUE fill);
VALUE carm_rt_pow(VALUE a, VALUE b);
VALUE carm_rt_range_a(VALUE lo, VALUE hi, int64_t exclusive);
VALUE carm_rt_range_eqq(VALUE v, VALUE lo, VALUE hi, int64_t exclusive);
VALUE carm_rt_sort_by(VALUE elems, VALUE keys);
VALUE carm_rt_minmax_by(VALUE elems, VALUE keys, int64_t want_max);
VALUE carm_rt_group_by(VALUE elems, VALUE keys);


/* classes and objects */
VALUE carm_rt_class_open(VALUE name, VALUE super);
VALUE carm_rt_def_method(VALUE cls, VALUE name, void *fn, int64_t min_args, int64_t max_args);
VALUE carm_rt_def_smethod(VALUE cls, VALUE name, void *fn, int64_t min_args, int64_t max_args);
VALUE carm_rt_attr(VALUE cls, VALUE name, int64_t kind, int64_t ivar);
VALUE carm_rt_ivar_get(VALUE self, int64_t id);
VALUE carm_rt_ivar_set(VALUE self, int64_t id, VALUE v);
VALUE carm_rt_const_get(VALUE name);
VALUE carm_rt_const_set(VALUE name, VALUE v);
VALUE carm_rt_new(VALUE cls, int64_t argc, VALUE *argv);
VALUE carm_rt_sendv(VALUE recv, VALUE name, int64_t argc, VALUE *argv);
VALUE carm_rt_super(VALUE owner, VALUE self, VALUE name, int64_t argc, VALUE *argv);
VALUE carm_rt_is_a_class(VALUE v, VALUE cls);
VALUE carm_rt_class_of(VALUE v);
VALUE carm_om_to_s(VALUE v);
void carm_om_inspect_into(VALUE out, VALUE v);
int carm_om_user_eq(VALUE a, VALUE b, int *result);
int carm_om_user_cmp(VALUE a, VALUE b, int *result);
int carm_om_respond(VALUE v, const char *name);
VALUE carm_om_call(VALUE v, const char *name, int64_t argc, VALUE *argv);

#endif
