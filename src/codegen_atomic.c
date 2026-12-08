/* MiniCC direct i386 code generator - C11 atomics (Milestone M8d).
 *
 * 100% original MIT code.  All operations use i586 hardware primitives; no
 * SSE2 `mfence`/`lfence` is emitted.  The generated sequences are:
 *
 *   1/2/4-byte load     : ordinary aligned mov (x86 TSO)
 *   1/2/4-byte store    : xchg [ecx], r8/r16/r32 (implicit LOCK)
 *   1/2/4-byte exchange : xchg [ecx], r8/r16/r32
 *   1/2/4-byte add/sub  : lock xadd [ecx], r8/r16/r32
 *   bitwise read-modify : lock cmpxchg CAS loop
 *   8-byte              : lock cmpxchg8b [edi]
 *   thread fence        : lock add dword ptr [esp], 0
 *   signal fence        : compiler barrier only
 *
 * The 64-bit sequences save and restore the callee-saved EBX/ESI/EDI
 * registers.  EDX:EAX carries 64-bit values, EAX carries 32-bit values.
 */
#include "minicc.h"
#include "codegen_x86.h"
#include "codegen_internal.h"

/* ------------------------------------------------------------------ */
/* Tiny encoding helpers                                               */
/* ------------------------------------------------------------------ */

static void at_push_eax(CgGen *g) { emit8(g, 0x50); }
static void at_pop_eax(CgGen *g)  { emit8(g, 0x58); }
static void at_pop_ecx(CgGen *g)  { emit8(g, 0x59); }
static void at_push_edx(CgGen *g) { emit8(g, 0x52); }
static void at_pop_edx(CgGen *g)  { emit8(g, 0x5A); }

static void at_mov_eax_imm(CgGen *g, unsigned int v)
{
    emit8(g, 0xB8);
    emit32(g, v);
}

static void at_mov_ecx_eax(CgGen *g) { emit8(g, 0x89); emit8(g, 0xC1); }
static void at_mov_edx_eax(CgGen *g) { emit8(g, 0x89); emit8(g, 0xC2); }
static void at_mov_ecx_edx(CgGen *g) { emit8(g, 0x89); emit8(g, 0xD1); }
static void at_mov_ebx_eax(CgGen *g) { emit8(g, 0x89); emit8(g, 0xC3); }
static void at_mov_eax_ebx(CgGen *g) { emit8(g, 0x89); emit8(g, 0xD8); }
static void at_mov_edx_ecx(CgGen *g) { emit8(g, 0x89); emit8(g, 0xCA); }
static void at_mov_edi_eax(CgGen *g) { emit8(g, 0x89); emit8(g, 0xC7); }
static void at_mov_esi_eax(CgGen *g) { emit8(g, 0x89); emit8(g, 0xC6); }

static void at_xor_eax_eax(CgGen *g) { emit8(g, 0x31); emit8(g, 0xC0); }
static void at_xor_edx_edx(CgGen *g) { emit8(g, 0x31); emit8(g, 0xD2); }
static void at_xor_ebx_ebx(CgGen *g) { emit8(g, 0x31); emit8(g, 0xDB); }
static void at_xor_ecx_ecx(CgGen *g) { emit8(g, 0x31); emit8(g, 0xC9); }

static void at_add_esp_imm(CgGen *g, int v)
{
    emit8(g, 0x83);
    emit8(g, 0xC4);
    emit8(g, (unsigned int)v);
}

static void at_mov_ecx_esp_disp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x4C);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void at_mov_ebx_esp_disp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x5C);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void at_push_ebx(CgGen *g) { emit8(g, 0x53); }
static void at_push_esi(CgGen *g) { emit8(g, 0x56); }
static void at_push_edi(CgGen *g) { emit8(g, 0x57); }
static void at_pop_ebx(CgGen *g) { emit8(g, 0x5B); }
static void at_pop_esi(CgGen *g) { emit8(g, 0x5E); }
static void at_pop_edi(CgGen *g) { emit8(g, 0x5F); }

static void at_save_callee64(CgGen *g)
{
    at_push_ebx(g);
    at_push_esi(g);
    at_push_edi(g);
}

static void at_restore_callee64(CgGen *g)
{
    at_pop_edi(g);
    at_pop_esi(g);
    at_pop_ebx(g);
}

static void at_cmpxchg8b_edi(CgGen *g)
{
    emit8(g, 0xF0);
    emit8(g, 0x0F);
    emit8(g, 0xC7);
    emit8(g, 0x0F);             /* lock cmpxchg8b [edi] */
}

static void at_extend(CgGen *g, Type *vt)
{
    cg_convert_to(g, vt, vt);
}

/* xchg [ecx], al/ax/eax - implicitly locked, old value ends in EAX. */
static void at_xchg_ecx(CgGen *g, Type *vt)
{
    if (vt->size == 1) {
        emit8(g, 0x86);
        emit8(g, 0x01);
    } else if (vt->size == 2) {
        emit8(g, 0x66);
        emit8(g, 0x87);
        emit8(g, 0x01);
    } else {
        emit8(g, 0x87);
        emit8(g, 0x01);
    }
}

/* lock xadd [ecx], al/ax/eax - EAX holds the delta and receives the old
 * value. */
static void at_xadd_ecx(CgGen *g, Type *vt)
{
    if (vt->size == 1) {
        emit8(g, 0xF0);
        emit8(g, 0x0F);
        emit8(g, 0xC0);
        emit8(g, 0x01);
    } else if (vt->size == 2) {
        emit8(g, 0x66);
        emit8(g, 0xF0);
        emit8(g, 0x0F);
        emit8(g, 0xC1);
        emit8(g, 0x01);
    } else {
        emit8(g, 0xF0);
        emit8(g, 0x0F);
        emit8(g, 0xC1);
        emit8(g, 0x01);
    }
}

/* lock cmpxchg [ecx], dl/dx/edx */
static void at_cmpxchg_ecx(CgGen *g, Type *vt)
{
    if (vt->size == 1) {
        emit8(g, 0xF0);
        emit8(g, 0x0F);
        emit8(g, 0xB0);
        emit8(g, 0x11);
    } else if (vt->size == 2) {
        emit8(g, 0x66);
        emit8(g, 0xF0);
        emit8(g, 0x0F);
        emit8(g, 0xB1);
        emit8(g, 0x11);
    } else {
        emit8(g, 0xF0);
        emit8(g, 0x0F);
        emit8(g, 0xB1);
        emit8(g, 0x11);
    }
}

static void at_imul_eax_eax_imm(CgGen *g, int v)
{
    if (v >= -128 && v <= 127) {
        emit8(g, 0x6B);
        emit8(g, 0xC0);
        emit8(g, (unsigned int)(v & 0xFF));
    } else {
        emit8(g, 0x69);
        emit8(g, 0xC0);
        emit32(g, (unsigned int)v);
    }
}

static void at_neg_eax(CgGen *g)
{
    emit8(g, 0xF7);
    emit8(g, 0xD8);
}

/* ------------------------------------------------------------------ */
/* Type helpers                                                        */
/* ------------------------------------------------------------------ */

int cg_atomic_lvalue(Node *n)
{
    Type *t;

    if (!n || !n->type || !n->type->is_atomic)
        return 0;
    if (cg_bf_lvalue(n))
        return 0;
    t = n->type;
    if (!cc_is_scalar(t))
        return 0;
    switch (n->kind) {
    case ND_VAR:
    case ND_MEMBER:
    case ND_INDEX:
    case ND_COMPOUND:
        return 1;
    case ND_UN:
        return n->op == OP_DEREF;
    default:
        return 0;
    }
}

int cg_atomic_load_needed(Node *n)
{
    return cg_atomic_lvalue(n) && n->type && n->type->size == 8;
}

/* ------------------------------------------------------------------ */
/* 1/2/4-byte primitives                                               */
/* ------------------------------------------------------------------ */

/* Store EAX into [ECX], atomically, and leave the stored value in EAX. */
static void at_store32(CgGen *g, Type *vt)
{
    at_push_eax(g);
    at_xchg_ecx(g, vt);
    at_pop_eax(g);
    at_extend(g, vt);
}

/* Exchange: EAX = new value, ECX = address; leave the previous value in EAX. */
static void at_exchange32(CgGen *g, Type *vt)
{
    at_xchg_ecx(g, vt);
    at_extend(g, vt);
}

/* ------------------------------------------------------------------ */
/* 64-bit primitives (address in EDI)                                  */
/* ------------------------------------------------------------------ */

/* Atomic load [EDI] -> EDX:EAX without modifying memory.  The zero expected
 * value makes cmpxchg8b either store the same zero (when memory is zero) or
 * load the current contents on mismatch. */
static void at_load64_edi(CgGen *g)
{
    at_xor_eax_eax(g);
    at_xor_edx_edx(g);
    at_xor_ebx_ebx(g);
    at_xor_ecx_ecx(g);
    at_cmpxchg8b_edi(g);
}

/* ------------------------------------------------------------------ */
/* Builtin and direct-operation generators                             */
/* ------------------------------------------------------------------ */

static Type *atomic_value_of(Node *n)
{
    return n && n->cast_ty ? n->cast_ty : (n ? n->type : NULL);
}

/* Evaluate a pointer expression (obj_is_ptr) or an lvalue address. */
static void at_eval_addr(CgGen *g, Node *obj, int obj_is_ptr)
{
    if (obj_is_ptr)
        cg_gen_expr(g, obj);
    else
        cg_gen_addr(g, obj);
}

static void at_eval_bits(CgGen *g, Node *val, Type *vt);

/* 1/2/4-byte fetch_add / fetch_sub / compound add / inc / dec. */
static void at_addsub32(CgGen *g, Node *obj, int obj_is_ptr, Node *val,
                        long const_delta, Type *vt, int sub, int want_new)
{
    if (vt && vt->kind == TY_BITINT && vt->bitint_width < vt->size * 8) {
        int top;
        at_eval_addr(g, obj, obj_is_ptr);
        at_push_eax(g);
        if (val) {
            at_eval_bits(g, val, vt);
        } else {
            at_mov_eax_imm(g, (unsigned int)const_delta);
        }
        if (sub)
            at_neg_eax(g);
        at_push_eax(g);                          /* delta at [esp] */
        at_mov_ecx_esp_disp(g, 4);               /* ecx = address */
        top = cg_new_label(g);
        cg_place_label(g, top);
        cg_load_ecx(g, vt);                      /* eax = old (normalized) */
        at_mov_edx_eax(g);                       /* edx = old */
        emit8(g, 0x03);
        emit8(g, 0x14);
        emit8(g, 0x24);                          /* add edx, [esp] */
        emit8(g, 0x92);                          /* xchg eax, edx */
        cg_bitint_norm(g, vt);                   /* normalize new in EAX */
        emit8(g, 0x92);                          /* xchg eax, edx (EAX=old, EDX=new) */
        at_cmpxchg_ecx(g, vt);
        emit_jcc_label(g, 0x5, top);             /* jne retry */
        if (want_new) {
            emit8(g, 0x89);
            emit8(g, 0xD0);                      /* mov eax, edx */
        }
        at_add_esp_imm(g, 8);
        at_extend(g, vt);
        return;
    }
    at_eval_addr(g, obj, obj_is_ptr);
    at_push_eax(g);
    if (val) {
        cg_gen_expr(g, val);
        cg_convert_to(g, vt, val->type);
    } else {
        at_mov_eax_imm(g, (unsigned int)const_delta);
    }
    if (sub)
        at_neg_eax(g);
    at_push_eax(g);                              /* delta at [esp] */
    at_mov_ecx_esp_disp(g, 4);                   /* ecx = address */
    at_xadd_ecx(g, vt);                          /* eax = old value */
    if (want_new) {
        emit8(g, 0x03);
        emit8(g, 0x04);
        emit8(g, 0x24);                          /* add eax, [esp] */
    }
    at_add_esp_imm(g, 8);                        /* discard delta + address */
    at_extend(g, vt);
}

/* 1/2/4-byte bitwise read-modify-write via a cmpxchg CAS loop. */
static void at_bitwise32(CgGen *g, Node *obj, int obj_is_ptr, Node *val,
                         Type *vt, Op op, int want_new)
{
    int top;

    at_eval_addr(g, obj, obj_is_ptr);
    at_push_eax(g);                              /* address */
    at_eval_bits(g, val, vt);
    at_push_eax(g);                              /* operand at [esp] */
    at_mov_ecx_esp_disp(g, 4);                   /* ecx = address */
    top = cg_new_label(g);
    cg_place_label(g, top);
    cg_load_ecx(g, vt);                          /* eax = old value */
    at_mov_edx_eax(g);                           /* edx = old */
    if (op == OP_AND) {
        emit8(g, 0x23);
        emit8(g, 0x14);
        emit8(g, 0x24);                          /* and edx, [esp] */
    } else if (op == OP_OR) {
        emit8(g, 0x0B);
        emit8(g, 0x14);
        emit8(g, 0x24);                          /* or edx, [esp] */
    } else {
        emit8(g, 0x33);
        emit8(g, 0x14);
        emit8(g, 0x24);                          /* xor edx, [esp] */
    }
    if (vt && vt->kind == TY_BITINT && vt->bitint_width < vt->size * 8) {
        emit8(g, 0x92);                          /* xchg eax, edx */
        cg_bitint_norm(g, vt);
        emit8(g, 0x92);                          /* xchg eax, edx */
    }
    at_cmpxchg_ecx(g, vt);
    emit_jcc_label(g, 0x5, top);                 /* jne retry */
    if (want_new) {
        emit8(g, 0x89);
        emit8(g, 0xD0);                          /* mov eax, edx */
    }
    at_add_esp_imm(g, 8);
    at_extend(g, vt);
}

/* 64-bit CAS loop.  op is 0=add, 1=sub, 2=and, 3=or, 4=xor.  The delta is
 * pushed as [esp]=lo, [esp+4]=hi before the loop.  On success EDX:EAX holds
 * the old value (or the new value when want_new is set). */
static void at_cas64_loop(CgGen *g, int op, Type *vt, int want_new)
{
    int top = cg_new_label(g);

    at_load64_edi(g);                            /* edx:eax = current */
    cg_place_label(g, top);
    at_mov_ebx_eax(g);                           /* ebx = old lo */
    at_mov_ecx_edx(g);                           /* ecx = old hi */
    switch (op) {
    case 0:
        emit8(g, 0x03);
        emit8(g, 0x1C);
        emit8(g, 0x24);                          /* add ebx, [esp] */
        emit8(g, 0x13);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, 0x04);                          /* adc ecx, [esp+4] */
        break;
    case 1:
        emit8(g, 0x2B);
        emit8(g, 0x1C);
        emit8(g, 0x24);                          /* sub ebx, [esp] */
        emit8(g, 0x1B);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, 0x04);                          /* sbb ecx, [esp+4] */
        break;
    case 2:
        emit8(g, 0x23);
        emit8(g, 0x1C);
        emit8(g, 0x24);                          /* and ebx, [esp] */
        emit8(g, 0x23);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, 0x04);
        break;
    case 3:
        emit8(g, 0x0B);
        emit8(g, 0x1C);
        emit8(g, 0x24);                          /* or ebx, [esp] */
        emit8(g, 0x0B);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, 0x04);
        break;
    default:
        emit8(g, 0x33);
        emit8(g, 0x1C);
        emit8(g, 0x24);                          /* xor ebx, [esp] */
        emit8(g, 0x33);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, 0x04);
        break;
    }
    if (vt && vt->kind == TY_BITINT && vt->bitint_width > 32 &&
        vt->bitint_width < 64) {
        int w = vt->bitint_width;
        if (vt->is_unsigned) {
            emit8(g, 0x81);
            emit8(g, 0xE1);                      /* and ecx, imm32 */
            emit32(g, ((unsigned int)1 << (w - 32)) - 1u);
        } else {
            int sh = 64 - w;
            emit8(g, 0xC1); emit8(g, 0xE1); emit8(g, (unsigned int)sh); /* shl ecx, sh */
            emit8(g, 0xC1); emit8(g, 0xF9); emit8(g, (unsigned int)sh); /* sar ecx, sh */
        }
    }
    at_cmpxchg8b_edi(g);
    emit_jcc_label(g, 0x5, top);                 /* jne retry */
    if (want_new) {
        at_mov_eax_ebx(g);
        at_mov_edx_ecx(g);
    }
}

/* 64-bit add/sub/bitwise fetch or compound operation.
 * `val` may be NULL, in which case the constant delta in (chi:clo) is used. */
static void at_rmw64(CgGen *g, Node *obj, int obj_is_ptr, Node *val,
                     uint64_t clo, uint64_t chi, Type *vt, int op,
                     int want_new)
{
    at_eval_addr(g, obj, obj_is_ptr);
    at_save_callee64(g);
    at_mov_edi_eax(g);
    if (val) {
        cg_i64_eval_to(g, val, vt);
    } else {
        emit8(g, 0xB8);
        emit32(g, (unsigned int)clo);
        emit8(g, 0xBA);
        emit32(g, (unsigned int)chi);
    }
    at_push_edx(g);
    at_push_eax(g);                              /* delta at [esp] */
    at_cas64_loop(g, op, vt, want_new);
    at_add_esp_imm(g, 8);
    at_restore_callee64(g);
}

/* 64-bit store / exchange.  EDI = address, value is in EDX:EAX on entry to
 * the helper (saved on the stack by the caller).  When `want_value` is set
 * the desired value is returned in EDX:EAX, otherwise the old value. */
static void at_eval_bits(CgGen *g, Node *val, Type *vt);
static void at_st0_to_gp(CgGen *g, Type *vt);
static void at_gp_to_st0(CgGen *g, Type *vt);

static void at_store64_value(CgGen *g, Node *obj, int obj_is_ptr, Node *val,
                             Type *vt, int want_old)
{
    at_eval_addr(g, obj, obj_is_ptr);
    at_save_callee64(g);
    at_mov_edi_eax(g);
    at_eval_bits(g, val, vt);
    at_push_edx(g);
    at_push_eax(g);                              /* desired at [esp] */
    at_xor_eax_eax(g);
    at_xor_edx_edx(g);
    at_xor_ebx_ebx(g);
    at_xor_ecx_ecx(g);
    at_cmpxchg8b_edi(g);                         /* edx:eax = current */
    {
        int top = cg_new_label(g);
        cg_place_label(g, top);
        at_mov_ecx_esp_disp(g, 4);
        at_mov_ebx_esp_disp(g, 0);
        at_cmpxchg8b_edi(g);
        emit_jcc_label(g, 0x5, top);
    }
    if (want_old) {
        at_add_esp_imm(g, 8);
    } else {
        at_pop_eax(g);
        at_pop_edx(g);
    }
    at_restore_callee64(g);
    (void)vt;
}

/* 64-bit compare_exchange: EDI = object, ESI = expected pointer. */
static void at_cmpxchg64(CgGen *g, Node *obj, Node *expected, Node *desired,
                         Type *vt)
{
    int fail = cg_new_label(g);
    int end = cg_new_label(g);

    at_eval_addr(g, obj, 1);
    at_save_callee64(g);
    at_mov_edi_eax(g);
    cg_gen_expr(g, expected);
    at_mov_esi_eax(g);
    emit8(g, 0x8B);
    emit8(g, 0x06);                              /* eax = *expected lo */
    emit8(g, 0x8B);
    emit8(g, 0x56);
    emit8(g, 0x04);                              /* edx = expected[1] */
    at_push_edx(g);
    at_push_eax(g);                              /* expected saved */
    at_eval_bits(g, desired, vt);
    at_mov_ebx_eax(g);
    at_mov_ecx_edx(g);
    at_pop_eax(g);
    at_pop_edx(g);
    at_cmpxchg8b_edi(g);
    emit_jcc_label(g, 0x5, fail);                /* jne mismatch */
    at_mov_eax_imm(g, 1);
    emit_jmp_label(g, end);
    cg_place_label(g, fail);
    emit8(g, 0x89);
    emit8(g, 0x06);                              /* *expected = actual lo */
    emit8(g, 0x89);
    emit8(g, 0x56);
    emit8(g, 0x04);                              /* expected[1] = actual hi */
    at_xor_eax_eax(g);
    cg_place_label(g, end);
    at_restore_callee64(g);
    (void)vt;
}

/* 1/2/4-byte compare_exchange. */
static void at_cmpxchg32(CgGen *g, Node *obj, Node *expected, Node *desired,
                         Type *vt)
{
    int fail = cg_new_label(g);
    int end = cg_new_label(g);

    at_eval_addr(g, obj, 1);
    at_push_eax(g);                              /* object address */
    cg_gen_expr(g, expected);
    at_push_eax(g);                              /* expected pointer */
    at_eval_bits(g, desired, vt);
    at_mov_edx_eax(g);                           /* edx = desired */
    at_pop_eax(g);                               /* eax = expected ptr */
    at_mov_ecx_eax(g);
    cg_load_ecx(g, vt);                          /* eax = expected value */
    /* ECX still holds expected_ptr; swap it with the object address that is
     * waiting on the stack.  The failure path swaps them back. */
    emit8(g, 0x87);
    emit8(g, 0x0C);
    emit8(g, 0x24);                              /* xchg ecx, [esp] */
    at_cmpxchg_ecx(g, vt);
    emit_jcc_label(g, 0x5, fail);
    at_add_esp_imm(g, 4);                        /* discard expected ptr */
    at_mov_eax_imm(g, 1);
    emit_jmp_label(g, end);
    cg_place_label(g, fail);
    emit8(g, 0x87);
    emit8(g, 0x0C);
    emit8(g, 0x24);                              /* xchg ecx, [esp] */
    cg_store_ecx(g, vt);                         /* *expected = actual */
    at_add_esp_imm(g, 4);                        /* discard object address */
    at_xor_eax_eax(g);
    cg_place_label(g, end);
}

/* ------------------------------------------------------------------ */
/* IEEE-754 bit shuttles: ST(0) <-> EDX:EAX                            */
/* ------------------------------------------------------------------ */

/* Pop ST(0) as raw bits into EAX (4-byte float) or EDX:EAX (8-byte
 * double / long double).  The x87 stack is left one slot shallower; the
 * temporary stack slot is always balanced by the matching pop. */
static void at_st0_to_gp(CgGen *g, Type *vt)
{
    if (vt->size == 4) {
        emit8(g, 0x83);
        emit8(g, 0xEC);
        emit8(g, 0x04);                          /* sub esp, 4 */
        emit8(g, 0xD9);
        emit8(g, 0x1C);
        emit8(g, 0x24);                          /* fstps [esp] */
        emit8(g, 0x58);                          /* pop eax */
    } else {
        emit8(g, 0x83);
        emit8(g, 0xEC);
        emit8(g, 0x08);                          /* sub esp, 8 */
        emit8(g, 0xDD);
        emit8(g, 0x1C);
        emit8(g, 0x24);                          /* fstpl [esp] */
        emit8(g, 0x58);                          /* pop eax */
        emit8(g, 0x5A);                          /* pop edx */
    }
}

/* Push raw bits from EAX (4-byte) or EDX:EAX (8-byte) onto ST(0). */
static void at_gp_to_st0(CgGen *g, Type *vt)
{
    if (vt->size == 4) {
        emit8(g, 0x50);                          /* push eax */
        emit8(g, 0xD9);
        emit8(g, 0x04);
        emit8(g, 0x24);                          /* flds [esp] */
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 0x04);                          /* add esp, 4 */
    } else {
        emit8(g, 0x52);                          /* push edx */
        emit8(g, 0x50);                          /* push eax */
        emit8(g, 0xDD);
        emit8(g, 0x04);
        emit8(g, 0x24);                          /* fldl [esp] */
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 0x08);                          /* add esp, 8 */
    }
}

/* Evaluate `val`, convert it to `vt` and leave its raw bits in EDX:EAX.
 * Floating point values travel through ST(0), never through the integer
 * conversion helpers (which would truncate them). */
static void at_eval_bits(CgGen *g, Node *val, Type *vt)
{
    if (cg_fp_type(vt)) {
        if (val && val->type && cc_bitint_wide(val->type)) {
            cg_bi_to_scalar(g, val, vt);
        } else if (val && val->type && cg_cx_type(val->type)) {
            cg_cx_to_scalar(g, val, vt);
        } else {
            cg_gen_expr(g, val);
            cg_fp_convert(g, vt, val ? val->type : NULL);
        }
        at_st0_to_gp(g, vt);
    } else if (val && val->type && cg_cx_type(val->type)) {
        cg_cx_to_scalar(g, val, vt);
    } else if (val && val->type && cc_bitint_wide(val->type)) {
        cg_bi_to_scalar(g, val, vt);
    } else if (vt && vt->size == 8) {
        cg_i64_eval_to(g, val, vt);
    } else {
        cg_gen_expr(g, val);
        cg_convert_to(g, vt, val ? val->type : NULL);
    }
    if (vt && vt->kind == TY_BITINT)
        cg_bitint_norm(g, vt);
}

/* ------------------------------------------------------------------ */
/* Public entry points                                                 */
/* ------------------------------------------------------------------ */

void cg_gen_atomic_load(CgGen *g, Node *n)
{
    Type *vt = n->type;
    int saved = 0;

    if (cg_atomic_load_needed(n)) {
        cg_gen_addr(g, n);
        at_save_callee64(g);
        at_mov_edi_eax(g);
        at_load64_edi(g);
        at_restore_callee64(g);
        if (cg_fp_type(vt))
            at_gp_to_st0(g, vt);
        else if (vt && vt->kind == TY_BITINT)
            cg_bitint_norm(g, vt);
        return;
    }
    cg_gen_addr(g, n);
    at_mov_ecx_eax(g);
    cg_load_ecx(g, vt);
    if (vt && vt->kind == TY_BITINT)
        cg_bitint_norm(g, vt);
    (void)saved;
}

void cg_gen_atomic_assign(CgGen *g, Node *n)
{
    Node *lhs = n->lhs;
    Node *rhs = n->rhs;
    Type *vt = lhs ? lhs->type : NULL;
    Op bop;

    if (!vt)
        return;
    if (!cc_is_scalar(vt)) {
        cg_err(g, n, "unsupported atomic assignment type");
        return;
    }
    if (vt->kind == TY_CFLOAT || vt->kind == TY_CDOUBLE ||
        (vt->kind == TY_BITINT && vt->bitint_width > 64)) {
        cg_err(g, n, "unsupported atomic complex/wide assignment");
        return;
    }
    if (cg_fp_type(vt) && n->op != OP_ASSIGN) {
        cg_err(g, n, "unsupported atomic floating-point compound assignment");
        return;
    }

    if (n->op == OP_ASSIGN) {
        if (vt->size == 8) {
            at_store64_value(g, lhs, 0, rhs, vt, 0);
            if (cg_fp_type(vt))
                at_gp_to_st0(g, vt);
        } else {
            at_eval_addr(g, lhs, 0);
            at_push_eax(g);
            at_eval_bits(g, rhs, vt);
            at_pop_ecx(g);
            at_store32(g, vt);
            if (cg_fp_type(vt))
                at_gp_to_st0(g, vt);
        }
        return;
    }

    bop = n->op;
    if (bop == OP_ADD_ASSIGN || bop == OP_SUB_ASSIGN) {
        int sub = (bop == OP_SUB_ASSIGN);
        if (vt->size == 8) {
            at_rmw64(g, lhs, 0, rhs, 0, 0, vt, sub ? 1 : 0, 1);
        } else {
            long scale = 1;
            /* Pointer arithmetic scales the integer operand (C11 6.5.6). */
            if (vt->kind == TY_PTR && vt->base && vt->base->size > 0)
                scale = vt->base->size;
            if (scale > 1) {
                at_eval_addr(g, lhs, 0);
                at_push_eax(g);
                cg_gen_expr(g, rhs);
                cg_convert_to(g, vt, rhs ? rhs->type : NULL);
                at_imul_eax_eax_imm(g, (int)scale);
                if (sub)
                    at_neg_eax(g);
                at_push_eax(g);
                at_mov_ecx_esp_disp(g, 4);
                at_xadd_ecx(g, vt);
                emit8(g, 0x03);
                emit8(g, 0x04);
                emit8(g, 0x24);                  /* add eax, [esp] */
                at_add_esp_imm(g, 8);
                at_extend(g, vt);
            } else {
                at_addsub32(g, lhs, 0, rhs, 0, vt, sub, 1);
            }
        }
        return;
    }

    if (bop == OP_AND_ASSIGN || bop == OP_OR_ASSIGN || bop == OP_XOR_ASSIGN) {
        Op base = (bop == OP_AND_ASSIGN) ? OP_AND
                : (bop == OP_OR_ASSIGN) ? OP_OR : OP_XOR;
        if (vt->size == 8) {
            at_rmw64(g, lhs, 0, rhs, 0, 0, vt,
                     base == OP_AND ? 2 : (base == OP_OR ? 3 : 4), 1);
        } else {
            at_bitwise32(g, lhs, 0, rhs, vt, base, 1);
        }
        return;
    }

    cg_err(g, n, "unsupported atomic compound assignment");
}

void cg_gen_atomic_incdec(CgGen *g, Node *n)
{
    Node *lhs = n->lhs;
    Type *vt = lhs ? lhs->type : NULL;
    int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);
    int dec = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC);
    long delta = 1;

    if (!vt || !cc_is_scalar(vt))
        return;
    if (vt->kind == TY_PTR && vt->base && vt->base->size > 0)
        delta = vt->base->size;

    if (vt->size == 8) {
        at_rmw64(g, lhs, 0, NULL, (uint64_t)delta, 0, vt,
                 dec ? 1 : 0, post ? 0 : 1);
    } else {
        at_addsub32(g, lhs, 0, NULL, dec ? -delta : delta, vt, 0, post ? 0 : 1);
    }
}

void cg_gen_atomic_expr(CgGen *g, Node *n)
{
    int op = n->atomic_op;
    Type *vt = atomic_value_of(n);
    Node *obj = n->lhs;

    switch (op) {
    case AT_INIT:
        if (!vt || !cc_is_scalar(vt))
            return;
        if (vt->size == 8) {
            at_eval_addr(g, obj, 1);
            at_push_eax(g);
            at_eval_bits(g, n->rhs, vt);
            at_pop_ecx(g);
            if (cg_fp_type(vt)) {
                emit8(g, 0x89); emit8(g, 0x01);              /* mov [ecx], eax */
                emit8(g, 0x89); emit8(g, 0x51); emit8(g, 4); /* mov [ecx+4], edx */
            } else {
                cg_store_ecx(g, vt);
            }
        } else {
            at_eval_addr(g, obj, 1);
            at_push_eax(g);
            at_eval_bits(g, n->rhs, vt);
            at_pop_ecx(g);
            if (cg_fp_type(vt)) {
                emit8(g, 0x89); emit8(g, 0x01);              /* mov [ecx], eax */
            } else {
                cg_store_ecx(g, vt);
            }
        }
        return;

    case AT_LOAD:
        if (vt->size == 8) {
            at_eval_addr(g, obj, 1);
            at_save_callee64(g);
            at_mov_edi_eax(g);
            at_load64_edi(g);
            at_restore_callee64(g);
            if (cg_fp_type(vt))
                at_gp_to_st0(g, vt);
            else if (vt && vt->kind == TY_BITINT)
                cg_bitint_norm(g, vt);
        } else {
            at_eval_addr(g, obj, 1);
            at_mov_ecx_eax(g);
            cg_load_ecx(g, vt);
            if (vt && vt->kind == TY_BITINT)
                cg_bitint_norm(g, vt);
        }
        return;

    case AT_STORE:
        if (vt->size == 8) {
            at_store64_value(g, obj, 1, n->rhs, vt, 0);
        } else {
            at_eval_addr(g, obj, 1);
            at_push_eax(g);
            at_eval_bits(g, n->rhs, vt);
            at_pop_ecx(g);
            at_store32(g, vt);
        }
        return;

    case AT_XCHG:
        if (vt->size == 8) {
            at_store64_value(g, obj, 1, n->rhs, vt, 1);
            if (cg_fp_type(vt))
                at_gp_to_st0(g, vt);
        } else {
            at_eval_addr(g, obj, 1);
            at_push_eax(g);
            at_eval_bits(g, n->rhs, vt);
            at_pop_ecx(g);
            at_exchange32(g, vt);
            if (cg_fp_type(vt))
                at_gp_to_st0(g, vt);
        }
        return;

    case AT_CMPXCHG:
        if (vt->size == 8)
            at_cmpxchg64(g, obj, n->cond, n->rhs, vt);
        else
            at_cmpxchg32(g, obj, n->cond, n->rhs, vt);
        return;

    case AT_FETCH_ADD:
    case AT_FETCH_SUB: {
        int sub = (op == AT_FETCH_SUB);
        long scale = n->scale > 0 ? n->scale : 1;
        if (vt->size == 8) {
            at_rmw64(g, obj, 1, n->rhs, 0, 0, vt, sub ? 1 : 0, 0);
        } else if (scale > 1) {
            at_eval_addr(g, obj, 1);
            at_push_eax(g);
            cg_gen_expr(g, n->rhs);
            cg_convert_to(g, vt, n->rhs ? n->rhs->type : NULL);
            at_imul_eax_eax_imm(g, (int)scale);
            if (sub)
                at_neg_eax(g);
            at_push_eax(g);
            at_mov_ecx_esp_disp(g, 4);
            at_xadd_ecx(g, vt);
            at_add_esp_imm(g, 8);
            at_extend(g, vt);
        } else {
            at_addsub32(g, obj, 1, n->rhs, 0, vt, sub, 0);
        }
        return;
    }

    case AT_FETCH_OR:
    case AT_FETCH_XOR:
    case AT_FETCH_AND: {
        Op bop = (op == AT_FETCH_OR) ? OP_OR
               : (op == AT_FETCH_XOR) ? OP_XOR : OP_AND;
        if (vt->size == 8)
            at_rmw64(g, obj, 1, n->rhs, 0, 0, vt,
                     bop == OP_OR ? 3 : (bop == OP_XOR ? 4 : 2), 0);
        else
            at_bitwise32(g, obj, 1, n->rhs, vt, bop, 0);
        return;
    }

    case AT_THREAD_FENCE:
        /* F0 83 04 24 00 : lock add dword ptr [esp], 0 */
        emit8(g, 0xF0);
        emit8(g, 0x83);
        emit8(g, 0x04);
        emit8(g, 0x24);
        emit8(g, 0x00);
        return;

    case AT_SIGNAL_FENCE:
        return;             /* compiler barrier: no instructions */

    case AT_IS_LOCK_FREE:
        at_mov_eax_imm(g, (unsigned int)n->ival);
        return;

    default:
        cg_err(g, n, "unsupported atomic builtin");
        return;
    }
}
