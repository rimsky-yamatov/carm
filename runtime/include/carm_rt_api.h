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

#endif
