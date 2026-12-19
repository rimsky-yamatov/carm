/*
 * carm runtime: value representation.
 *
 * VALUE is a 64-bit word:
 *   xxx1        Integer (63-bit, shifted left by one)
 *   0x00        false
 *   0x08        nil
 *   0x10        true
 *   >= 0x1000   pointer to a heap object (8-byte aligned), starting with a carm_hdr
 *
 * Generated code and the runtime exchange VALUEs as plain i64.
 */
#ifndef CARM_VALUE_H
#define CARM_VALUE_H

#include <stdint.h>

typedef int64_t VALUE;

#define V_FALSE ((VALUE)0x00)
#define V_NIL ((VALUE)0x08)
#define V_TRUE ((VALUE)0x10)

#define V_IS_FIX(v) (((v) & 1) != 0)
#define V_IS_HEAP(v) ((((v) & 7) == 0) && (uint64_t)(v) >= 0x1000)
#define V_FIX(i) ((VALUE)((uint64_t)(i) << 1 | 1))
#define V_UNFIX(v) ((int64_t)(v) >> 1)
#define V_BOOL(b) ((b) ? V_TRUE : V_FALSE)
#define V_TRUTHY(v) ((v) != V_FALSE && (v) != V_NIL)

#define FIX_MAX ((int64_t)0x3fffffffffffffffLL)
#define FIX_MIN (-FIX_MAX - 1)

enum { T_STRING = 1, T_ARRAY = 2 };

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

#define V_PTR(v) ((carm_hdr *)(uintptr_t)(v))
#define V_TYPE(v) (V_IS_HEAP(v) ? V_PTR(v)->type : 0)

/* gc.c */
void carm_rt_init(void *stack_base);
void *carm_alloc_obj(int type, size_t size);
void carm_die(const char *msg) __attribute__((noreturn));

#endif
