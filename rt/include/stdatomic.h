#ifndef MINICC_RT_STDATOMIC_H
#define MINICC_RT_STDATOMIC_H

#define __STDC_VERSION_STDATOMIC_H__ 202311L

/* C11 7.17 <stdatomic.h>: all operations compile to i586 hardware atomics
 * (xchg / lock xadd / lock cmpxchg / lock cmpxchg8b). */

#include <stddef.h>
#include <stdint.h>
#include <uchar.h>

typedef enum memory_order {
    memory_order_relaxed,
    memory_order_consume,
    memory_order_acquire,
    memory_order_release,
    memory_order_acq_rel,
    memory_order_seq_cst
} memory_order;

#define ATOMIC_BOOL_LOCK_FREE     2
#define ATOMIC_CHAR_LOCK_FREE     2
#define ATOMIC_CHAR8_T_LOCK_FREE  2
#define ATOMIC_CHAR16_T_LOCK_FREE 2
#define ATOMIC_CHAR32_T_LOCK_FREE 2
#define ATOMIC_WCHAR_T_LOCK_FREE  2
#define ATOMIC_SHORT_LOCK_FREE    2
#define ATOMIC_INT_LOCK_FREE      2
#define ATOMIC_LONG_LOCK_FREE     2
#define ATOMIC_LLONG_LOCK_FREE    2
#define ATOMIC_POINTER_LOCK_FREE  2

typedef _Atomic _Bool atomic_bool;
typedef _Atomic char atomic_char;
typedef _Atomic signed char atomic_schar;
typedef _Atomic unsigned char atomic_uchar;
typedef _Atomic short atomic_short;
typedef _Atomic unsigned short atomic_ushort;
typedef _Atomic int atomic_int;
typedef _Atomic unsigned int atomic_uint;
typedef _Atomic long atomic_long;
typedef _Atomic unsigned long atomic_ulong;
typedef _Atomic long long atomic_llong;
typedef _Atomic unsigned long long atomic_ullong;
typedef _Atomic unsigned char atomic_char8_t;
typedef _Atomic char16_t atomic_char16_t;
typedef _Atomic char32_t atomic_char32_t;
typedef _Atomic wchar_t atomic_wchar_t;
typedef _Atomic intptr_t atomic_intptr_t;
typedef _Atomic uintptr_t atomic_uintptr_t;
typedef _Atomic size_t atomic_size_t;
typedef _Atomic ptrdiff_t atomic_ptrdiff_t;
typedef _Atomic intmax_t atomic_intmax_t;
typedef _Atomic uintmax_t atomic_uintmax_t;

typedef _Atomic int_least8_t atomic_int_least8_t;
typedef _Atomic uint_least8_t atomic_uint_least8_t;
typedef _Atomic int_least16_t atomic_int_least16_t;
typedef _Atomic uint_least16_t atomic_uint_least16_t;
typedef _Atomic int_least32_t atomic_int_least32_t;
typedef _Atomic uint_least32_t atomic_uint_least32_t;
typedef _Atomic int_least64_t atomic_int_least64_t;
typedef _Atomic uint_least64_t atomic_uint_least64_t;

typedef _Atomic int_fast8_t atomic_int_fast8_t;
typedef _Atomic uint_fast8_t atomic_uint_fast8_t;
typedef _Atomic int_fast16_t atomic_int_fast16_t;
typedef _Atomic uint_fast16_t atomic_uint_fast16_t;
typedef _Atomic int_fast32_t atomic_int_fast32_t;
typedef _Atomic uint_fast32_t atomic_uint_fast32_t;
typedef _Atomic int_fast64_t atomic_int_fast64_t;
typedef _Atomic uint_fast64_t atomic_uint_fast64_t;

#define ATOMIC_VAR_INIT(value) (value)

#define atomic_init(obj, value) __c11_atomic_init((obj), (value))
#define atomic_is_lock_free(obj) __c11_atomic_is_lock_free(sizeof(*(obj)))

#define atomic_load(obj) \
    __c11_atomic_load((obj), memory_order_seq_cst)
#define atomic_load_explicit(obj, order) \
    __c11_atomic_load((obj), (order))
#define atomic_store(obj, value) \
    __c11_atomic_store((obj), (value), memory_order_seq_cst)
#define atomic_store_explicit(obj, value, order) \
    __c11_atomic_store((obj), (value), (order))
#define atomic_exchange(obj, value) \
    __c11_atomic_exchange((obj), (value), memory_order_seq_cst)
#define atomic_exchange_explicit(obj, value, order) \
    __c11_atomic_exchange((obj), (value), (order))
#define atomic_compare_exchange_strong(obj, expected, desired) \
    __c11_atomic_compare_exchange_strong((obj), (expected), (desired), \
        memory_order_seq_cst, memory_order_seq_cst)
#define atomic_compare_exchange_weak(obj, expected, desired) \
    __c11_atomic_compare_exchange_weak((obj), (expected), (desired), \
        memory_order_seq_cst, memory_order_seq_cst)
#define atomic_compare_exchange_strong_explicit(obj, expected, desired, succ, fail) \
    __c11_atomic_compare_exchange_strong((obj), (expected), (desired), \
        (succ), (fail))
#define atomic_compare_exchange_weak_explicit(obj, expected, desired, succ, fail) \
    __c11_atomic_compare_exchange_weak((obj), (expected), (desired), \
        (succ), (fail))
#define atomic_fetch_add(obj, value) \
    __c11_atomic_fetch_add((obj), (value), memory_order_seq_cst)
#define atomic_fetch_add_explicit(obj, value, order) \
    __c11_atomic_fetch_add((obj), (value), (order))
#define atomic_fetch_sub(obj, value) \
    __c11_atomic_fetch_sub((obj), (value), memory_order_seq_cst)
#define atomic_fetch_sub_explicit(obj, value, order) \
    __c11_atomic_fetch_sub((obj), (value), (order))
#define atomic_fetch_or(obj, value) \
    __c11_atomic_fetch_or((obj), (value), memory_order_seq_cst)
#define atomic_fetch_or_explicit(obj, value, order) \
    __c11_atomic_fetch_or((obj), (value), (order))
#define atomic_fetch_xor(obj, value) \
    __c11_atomic_fetch_xor((obj), (value), memory_order_seq_cst)
#define atomic_fetch_xor_explicit(obj, value, order) \
    __c11_atomic_fetch_xor((obj), (value), (order))
#define atomic_fetch_and(obj, value) \
    __c11_atomic_fetch_and((obj), (value), memory_order_seq_cst)
#define atomic_fetch_and_explicit(obj, value, order) \
    __c11_atomic_fetch_and((obj), (value), (order))

#define atomic_thread_fence(order) __c11_atomic_thread_fence((order))
#define atomic_signal_fence(order) __c11_atomic_signal_fence((order))

#define kill_dependency(y) (y)

typedef _Atomic unsigned char atomic_flag;
#define ATOMIC_FLAG_INIT 0
#define atomic_flag_test_and_set(obj) \
    ((_Bool)__c11_atomic_exchange((obj), 1, memory_order_seq_cst))
#define atomic_flag_test_and_set_explicit(obj, order) \
    ((_Bool)__c11_atomic_exchange((obj), 1, (order)))
#define atomic_flag_clear(obj) \
    __c11_atomic_store((obj), 0, memory_order_seq_cst)
#define atomic_flag_clear_explicit(obj, order) \
    __c11_atomic_store((obj), 0, (order))

#endif /* MINICC_RT_STDATOMIC_H */
