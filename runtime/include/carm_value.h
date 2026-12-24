/*
 * carm runtime: value representation.
 *
 * VALUE is a 64-bit word:
 *   xxx1        Integer (63-bit, shifted left by one)
 *   0x00        false
 *   0x08        nil
 *   0x10        true
 *   id<<8|0x0c  Symbol (interned; the id indexes the symbol table)
 *   >= 0x1000   pointer to a heap object (8-byte aligned), starting with a carm_hdr
 *
 * Generated code and the runtime exchange VALUEs as plain i64.
 */
#ifndef CARM_VALUE_H
#define CARM_VALUE_H

#include <stddef.h>
#include <stdint.h>

typedef int64_t VALUE;

#define V_FALSE ((VALUE)0x00)
#define V_NIL ((VALUE)0x08)
#define V_TRUE ((VALUE)0x10)
#define V_UNDEF ((VALUE)0x18) /* a missing optional argument; never visible to programs */

#define V_IS_FIX(v) (((v) & 1) != 0)
#define V_IS_SYM(v) (((v) & 0xff) == 0x0c)
#define V_SYM_ID(v) ((int64_t)((uint64_t)(v) >> 8))
#define V_MKSYM(id) ((VALUE)(((uint64_t)(id) << 8) | 0x0c))
#define V_IS_HEAP(v) ((((v) & 7) == 0) && (uint64_t)(v) >= 0x1000)
#define V_FIX(i) ((VALUE)((uint64_t)(i) << 1 | 1))
#define V_UNFIX(v) ((int64_t)(v) >> 1)
#define V_BOOL(b) ((b) ? V_TRUE : V_FALSE)
#define V_TRUTHY(v) ((v) != V_FALSE && (v) != V_NIL)

#define FIX_MAX ((int64_t)0x3fffffffffffffffLL)
#define FIX_MIN (-FIX_MAX - 1)

enum { T_STRING = 1, T_ARRAY = 2, T_HASH = 3, T_OBJECT = 4, T_CLASS = 5 };

typedef struct carm_hdr {
    uint8_t type;
    uint8_t mark;
} carm_hdr;

typedef struct {
    carm_hdr h;
    int64_t len, cap;
    char *p;
} carm_str;

typedef struct {
    carm_hdr h;
    int64_t len, cap;
    VALUE *p;
} carm_arr;

typedef struct {
    VALUE key, val;
    uint64_t hash;
} carm_ent;

/* insertion-ordered hash table: entries in order, plus an open-addressing index into them */
typedef struct {
    carm_hdr h;
    int64_t len, cap;
    carm_ent *ents;
    int64_t *idx;
    int64_t icap;
    VALUE def; /* default value for missing keys */
} carm_hash;

/* user-defined methods: compiled functions taking (self, args...) as VALUEs, or attribute accessors */
typedef struct {
    VALUE name; /* symbol */
    int kind;   /* 1 compiled function, 2 attr_reader, 3 attr_writer */
    void *fn;
    int min_args, max_args;
    int64_t ivar;
} carm_method;

typedef struct carm_class {
    carm_hdr h;
    char *name;
    struct carm_class *super;
    carm_method *methods;
    int64_t nmethods, cmethods;
    carm_method *smethods; /* singleton (class-level) methods */
    int64_t nsmethods, csmethods;
    struct carm_class *inc[8]; /* included modules, in include order */
    int ninc, is_module;
} carm_class;

typedef struct {
    carm_hdr h;
    carm_class *cls;
    int64_t n, cap;
    int64_t *ids;
    VALUE *vals;
} carm_obj;

#define V_PTR(v) ((carm_hdr *)(uintptr_t)(v))
#define V_TYPE(v) (V_IS_HEAP(v) ? V_PTR(v)->type : 0)

static inline carm_str *carm_str_of(VALUE v) { return (V_TYPE(v) == T_STRING) ? (carm_str *)V_PTR(v) : NULL; }
static inline carm_arr *carm_arr_of(VALUE v) { return (V_TYPE(v) == T_ARRAY) ? (carm_arr *)V_PTR(v) : NULL; }
static inline carm_obj *carm_obj_of(VALUE v) { return (V_TYPE(v) == T_OBJECT) ? (carm_obj *)V_PTR(v) : NULL; }
static inline carm_class *carm_class_of_v(VALUE v) { return (V_TYPE(v) == T_CLASS) ? (carm_class *)V_PTR(v) : NULL; }
static inline carm_hash *carm_hash_of(VALUE v) { return (V_TYPE(v) == T_HASH) ? (carm_hash *)V_PTR(v) : NULL; }

/* gc.c */
void carm_rt_init(void *stack_base);
void *carm_alloc_obj(int type, size_t size);
void carm_die(const char *msg) __attribute__((noreturn));
void carm_om_roots(void (*mark)(VALUE));

#endif
