/* MiniCC direct i386 code generator - x87 hardware floating point (M6e).
 *
 * 100% original MIT code.  This backend implements `float`, `double` and
 * `long double` (which MiniCC maps to `double`, see minicc.h) with i586-safe
 * x87 instructions only: no SSE and no i686-only `fcomip`/`fucomip`.
 *
 * Value invariant
 * ---------------
 * Every TY_FLOAT / TY_DOUBLE expression leaves exactly one result on x87
 * ST(0) (x87 depth +1) and discards it explicitly when the value is unused.
 * Intermediates are never kept on the 8-deep x87 stack across a nested
 * sub-expression or a call: the left operand of a binary operator is spilled
 * with `fstp qword [esp]` (depth back to 0) before the right operand is
 * evaluated.  This keeps arbitrarily deep C expressions safe.
 *
 * Binary operators (lhs spilled at [esp], rhs in ST(0)):
 *   +  fadd  qword [esp]   DC 04 24
 *   -  fsubr qword [esp]   DC 2C 24   ([esp] - ST(0) = lhs - rhs)
 *   *  fmul  qword [esp]   DC 0C 24
 *   /  fdivr qword [esp]   DC 3C 24   ([esp] / ST(0) = lhs / rhs)
 * (Intel encodes FDIVR m64fp as DC /7 = DC 3C 24; DC 34 24 would be FDIV.)
 */
#include "minicc.h"
#include "codegen_x86.h"
#include "codegen_internal.h"

#include <stdlib.h>

/* ------------------------------------------------------------------ */
/* Small encoders                                                      */
/* ------------------------------------------------------------------ */

static void fp_sub_esp(CgGen *g, int n)
{
    if (n <= 0)
        return;
    if (n < 128) {
        emit8(g, 0x83);
        emit8(g, 0xEC);
        emit8(g, (unsigned int)n);
    } else {
        emit8(g, 0x81);
        emit8(g, 0xEC);
        emit32(g, (unsigned int)n);
    }
}

static void fp_add_esp(CgGen *g, int n)
{
    if (n <= 0)
        return;
    if (n < 128) {
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, (unsigned int)n);
    } else {
        emit8(g, 0x81);
        emit8(g, 0xC4);
        emit32(g, (unsigned int)n);
    }
}

/* [esp+disp] addressing with a disp8 (all spill slots are tiny). */
static void fp_modrm_esp(CgGen *g, unsigned int reg, int disp)
{
    emit8(g, (unsigned int)(0x44u | ((reg & 7u) << 3)));
    emit8(g, 0x24);
    emit8(g, (unsigned int)(disp & 0xFF));
}

static void fp_fld_dword_esp(CgGen *g, int disp)  { emit8(g, 0xD9); fp_modrm_esp(g, 0, disp); }
static void fp_fld_qword_esp(CgGen *g, int disp)  { emit8(g, 0xDD); fp_modrm_esp(g, 0, disp); }
static void fp_fstp_dword_esp(CgGen *g, int disp) { emit8(g, 0xD9); fp_modrm_esp(g, 3, disp); }
static void fp_fstp_qword_esp(CgGen *g, int disp) { emit8(g, 0xDD); fp_modrm_esp(g, 3, disp); }
static void fp_fild_dword_esp(CgGen *g, int disp) { emit8(g, 0xDB); fp_modrm_esp(g, 0, disp); }
static void fp_fild_qword_esp(CgGen *g, int disp) { emit8(g, 0xDF); fp_modrm_esp(g, 5, disp); }
static void fp_fistp_dword_esp(CgGen *g, int disp){ emit8(g, 0xDB); fp_modrm_esp(g, 3, disp); }
static void fp_fistp_qword_esp(CgGen *g, int disp){ emit8(g, 0xDF); fp_modrm_esp(g, 7, disp); }
static void fp_fnstcw_esp(CgGen *g, int disp)     { emit8(g, 0xD9); fp_modrm_esp(g, 7, disp); }
static void fp_fldcw_esp(CgGen *g, int disp)      { emit8(g, 0xD9); fp_modrm_esp(g, 5, disp); }
static void fp_fadd_qword_esp(CgGen *g, int disp) { emit8(g, 0xDC); fp_modrm_esp(g, 0, disp); }
static void fp_fmul_qword_esp(CgGen *g, int disp) { emit8(g, 0xDC); fp_modrm_esp(g, 1, disp); }
static void fp_fsubr_qword_esp(CgGen *g, int disp){ emit8(g, 0xDC); fp_modrm_esp(g, 5, disp); }
static void fp_fdivr_qword_esp(CgGen *g, int disp){ emit8(g, 0xDC); fp_modrm_esp(g, 7, disp); }

static void fp_mov_eax_esp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    fp_modrm_esp(g, 0, disp);
}

static void fp_mov_edx_esp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    fp_modrm_esp(g, 2, disp);
}

/* ------------------------------------------------------------------ */
/* Type predicate                                                      */
/* ------------------------------------------------------------------ */

int cg_fp_type(Type *t)
{
    return t && (t->kind == TY_FLOAT || t->kind == TY_DOUBLE);
}

/* ------------------------------------------------------------------ */
/* .rodata constant pool (8-byte aligned, deduplicated)                */
/* ------------------------------------------------------------------ */

static int fp_const_off(CgGen *g, uint64_t bits, int size)
{
    CgFpConst *c;
    int off;
    int i;

    for (c = g->fp_consts; c; c = c->next) {
        if (c->bits == bits && c->size == size)
            return c->off;
    }
    c = (CgFpConst *)malloc(sizeof(CgFpConst));
    if (!c) {
        g->failed = 1;
        return 0;
    }
    off = cc_align_up(g->out->rodata.len, 8);
    while (g->out->rodata.len < off)
        buf_putc(&g->out->rodata, 0);
    for (i = 0; i < size; i++)
        buf_putc(&g->out->rodata, (int)((bits >> (8 * i)) & 0xFFu));
    c->bits = bits;
    c->size = size;
    c->off = off;
    c->next = g->fp_consts;
    g->fp_consts = c;
    return off;
}

/* Append a disp32 absolute .rodata relocation at the current text offset. */
static void fp_rodata_disp32(CgGen *g, int ro_off)
{
    int patch = g->out->text.len;
    emit32(g, 0);
    cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_ABS32, CG_TGT_RODATA,
               ro_off, 0, NULL, 0);
}

static int fp_const_double_off(CgGen *g, double v)
{
    union {
        double d;
        uint64_t u;
    } b;
    b.d = v;
    return fp_const_off(g, b.u, 8);
}

static int fp_const_float_off(CgGen *g, double v)
{
    union {
        float f;
        uint32_t u;
    } b;
    b.f = (float)v;
    return fp_const_off(g, (uint64_t)b.u, 4);
}

static void fp_load_double_const(CgGen *g, double v)
{
    emit8(g, 0xDD);
    emit8(g, 0x05);
    fp_rodata_disp32(g, fp_const_double_off(g, v));
}

static void fp_load_float_const(CgGen *g, double v)
{
    emit8(g, 0xD9);
    emit8(g, 0x05);
    fp_rodata_disp32(g, fp_const_float_off(g, v));
}

/* fadd qword [abs32] */
static void fp_fadd_double_const(CgGen *g, double v)
{
    emit8(g, 0xDC);
    emit8(g, 0x05);
    fp_rodata_disp32(g, fp_const_double_off(g, v));
}

/* fsub qword [abs32] */
static void fp_fsub_double_const(CgGen *g, double v)
{
    emit8(g, 0xDC);
    emit8(g, 0x25);
    fp_rodata_disp32(g, fp_const_double_off(g, v));
}

/* ------------------------------------------------------------------ */
/* Basic x87 operations                                                */
/* ------------------------------------------------------------------ */

static void fp_drop(CgGen *g)       { emit8(g, 0xDD); emit8(g, 0xD8); } /* fstp st(0) */
static void fp_fchs(CgGen *g)       { emit8(g, 0xD9); emit8(g, 0xE0); }
static void fp_fldz(CgGen *g)       { emit8(g, 0xD9); emit8(g, 0xEE); }
static void fp_fld1(CgGen *g)       { emit8(g, 0xD9); emit8(g, 0xE8); }
static void fp_fucompp(CgGen *g)    { emit8(g, 0xDA); emit8(g, 0xE9); }
static void fp_fnstsw_ax(CgGen *g)  { emit8(g, 0xDF); emit8(g, 0xE0); }
static void fp_sahf(CgGen *g)       { emit8(g, 0x9E); }

/* Round ST(0) to IEEE-754 binary32 (x87 runs in 53-bit precision mode). */
static void fp_round_float(CgGen *g)
{
    fp_sub_esp(g, 4);
    fp_fstp_dword_esp(g, 0);
    fp_fld_dword_esp(g, 0);
    fp_add_esp(g, 4);
}

/* ST(0) != 0.0 as an integer in EAX.  NaN is true, +/-0.0 are false.
 * `fucompp` is a Pentium-class (i586) instruction; no i686 compare needed. */
static void fp_truth_eax(CgGen *g)
{
    fp_fldz(g);
    fp_fucompp(g);
    fp_fnstsw_ax(g);
    fp_sahf(g);
    emit8(g, 0x0F);
    emit8(g, 0x95);
    emit8(g, 0xC0);             /* setne al   : ZF == 0 (ordered non-zero) */
    emit8(g, 0x0F);
    emit8(g, 0x9A);
    emit8(g, 0xC2);             /* setp  dl   : PF == 1 (unordered/NaN)   */
    emit8(g, 0x08);
    emit8(g, 0xD0);             /* or    al, dl */
    emit8(g, 0x0F);
    emit8(g, 0xB6);
    emit8(g, 0xC0);             /* movzx eax, al */
}

static void fp_movzx_al(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xB6);
    emit8(g, 0xC0);
}

static void fp_movsx_al(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xBE);
    emit8(g, 0xC0);
}

static void fp_movzx_ax(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xB7);
    emit8(g, 0xC0);
}

static void fp_movsx_ax(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xBF);
    emit8(g, 0xC0);
}

/* ------------------------------------------------------------------ */
/* Integer -> floating point                                           */
/* ------------------------------------------------------------------ */

/* Consume the integer in EAX (EDX:EAX for 64-bit) and push it on ST(0). */
static void fp_int_to_fp(CgGen *g, Type *t)
{
    if (t && t->kind == TY_BITINT)
        cg_bitint_norm(g, t);
    if (t && ((t->kind == TY_LLONG) ||
              (t->kind == TY_ENUM && t->size == 8) ||
              (t->kind == TY_BITINT && t->bitint_width > 32))) {
        int uns = t->is_unsigned;
        emit8(g, 0x52);                 /* push edx */
        emit8(g, 0x50);                 /* push eax */
        fp_fild_qword_esp(g, 0);        /* fild qword [esp] */
        fp_add_esp(g, 8);
        if (uns) {
            /* Values with bit 63 set: signed fild loaded value - 2^64. */
            emit8(g, 0x85);
            emit8(g, 0xD2);             /* test edx, edx */
            emit8(g, 0x79);
            emit8(g, 0x06);             /* jns +6 (skip the fadd) */
            fp_fadd_double_const(g, 18446744073709551616.0);
        }
        return;
    }
    if (t && t->is_unsigned) {
        emit8(g, 0x6A);
        emit8(g, 0x00);                 /* push 0 */
        emit8(g, 0x50);                 /* push eax */
        fp_fild_qword_esp(g, 0);        /* fild qword [esp] */
        fp_add_esp(g, 8);
        return;
    }
    emit8(g, 0x50);                     /* push eax */
    fp_fild_dword_esp(g, 0);            /* fild dword [esp] */
    fp_add_esp(g, 4);
}

/* ------------------------------------------------------------------ */
/* Floating point -> integer (truncation toward zero, C99 6.3.1.4)     */
/* ------------------------------------------------------------------ */

/* Set the x87 rounding control to 11b (truncate) for the live `fistp` and
 * remember the caller's control word in the frame. */
static void fp_trunc_begin(CgGen *g, int frame)
{
    fp_sub_esp(g, frame);
    fp_fnstcw_esp(g, 0);                /* fnstcw word [esp] */
    emit8(g, 0x66);
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                     /* mov ax, [esp] */
    emit8(g, 0x66);
    emit8(g, 0x0D);
    emit8(g, 0x00);
    emit8(g, 0x0C);                     /* or ax, 0x0C00 */
    emit8(g, 0x66);
    emit8(g, 0x89);
    emit8(g, 0x44);
    emit8(g, 0x24);
    emit8(g, 0x02);                     /* mov [esp+2], ax */
    fp_fldcw_esp(g, 2);                 /* fldcw [esp+2] */
}

static void fp_trunc_restore(CgGen *g)
{
    fp_fldcw_esp(g, 0);                 /* fldcw [esp] */
}

/* ST(0) -> signed 32-bit in EAX (truncated). */
static void fp_to_i32(CgGen *g)
{
    fp_trunc_begin(g, 8);
    fp_fistp_dword_esp(g, 4);           /* fistp dword [esp+4] */
    fp_trunc_restore(g);
    fp_mov_eax_esp(g, 4);               /* mov eax, [esp+4] */
    fp_add_esp(g, 8);
}

/* ST(0) -> signed 64-bit in EDX:EAX (truncated). */
static void fp_to_i64(CgGen *g)
{
    fp_trunc_begin(g, 16);
    fp_fistp_qword_esp(g, 4);           /* fistp qword [esp+4] */
    fp_trunc_restore(g);
    fp_mov_eax_esp(g, 4);
    fp_mov_edx_esp(g, 8);
    fp_add_esp(g, 16);
}

/* ST(0) -> unsigned 64-bit in EDX:EAX (truncated).
 *
 * Layout: [esp] original CW, [esp+2] truncate CW, [esp+4] saved value,
 * [esp+12] integer result.  The "value >= 2^63" decision is made from the
 * IEEE-754 exponent bits of the saved double (pure integer code), which is
 * exact for every finite non-negative double and does not depend on x87
 * status-word flag plumbing:
 *   sign bit set          -> negative, use the signed path
 *   exponent <  0x43E     -> value < 2^63
 *   exponent >= 0x43E     -> value >= 2^63 (>= 2^64 is outside the range) */
static void fp_to_u64(CgGen *g)
{
    int small_lab = cg_new_label(g);
    int done_lab = cg_new_label(g);

    fp_trunc_begin(g, 24);
    fp_fstp_qword_esp(g, 4);            /* save value, depth back to 0 */

    fp_mov_eax_esp(g, 8);               /* high dword of the double */
    emit8(g, 0xA9);                     /* test eax, 0x80000000 */
    emit8(g, 0x00);
    emit8(g, 0x00);
    emit8(g, 0x00);
    emit8(g, 0x80);
    emit_jcc_label(g, 0x5, small_lab);  /* jnz: negative value */
    emit8(g, 0x89);
    emit8(g, 0xC1);                     /* mov ecx, eax */
    emit8(g, 0xC1);
    emit8(g, 0xE9);
    emit8(g, 0x14);                     /* shr ecx, 20 */
    emit8(g, 0x81);
    emit8(g, 0xE1);
    emit8(g, 0xFF);
    emit8(g, 0x07);
    emit8(g, 0x00);
    emit8(g, 0x00);                     /* and ecx, 0x7FF */
    emit8(g, 0x81);
    emit8(g, 0xF9);
    emit8(g, 0x3E);
    emit8(g, 0x04);
    emit8(g, 0x00);
    emit8(g, 0x00);                     /* cmp ecx, 0x43E (2^63) */
    emit_jcc_label(g, 0x2, small_lab);  /* jb: exponent below 2^63 */

    fp_fld_qword_esp(g, 4);
    fp_fsub_double_const(g, 9223372036854775808.0);
    fp_fistp_qword_esp(g, 12);
    fp_trunc_restore(g);
    fp_mov_eax_esp(g, 12);
    fp_mov_edx_esp(g, 16);
    emit8(g, 0x81);
    emit8(g, 0xCA);
    emit8(g, 0x00);
    emit8(g, 0x00);
    emit8(g, 0x00);
    emit8(g, 0x80);                     /* or edx, 0x80000000 */
    emit_jmp_label(g, done_lab);

    cg_place_label(g, small_lab);
    fp_fld_qword_esp(g, 4);
    fp_fistp_qword_esp(g, 12);
    fp_trunc_restore(g);
    fp_mov_eax_esp(g, 12);
    fp_mov_edx_esp(g, 16);
    cg_place_label(g, done_lab);
    fp_add_esp(g, 24);
}

/* ST(0) -> _Bool in EAX. */
static void fp_to_bool(CgGen *g)
{
    fp_truth_eax(g);
}

/* Apply C narrowing after a 32-bit integer result. */
static void fp_narrow(CgGen *g, Type *t)
{
    if (!t)
        return;
    if (t->kind == TY_CHAR ||
        (t->kind == TY_ENUM && t->size == 1 &&
         !(t->enum_under && t->enum_under->kind == TY_BOOL))) {
        if (t->is_unsigned)
            fp_movzx_al(g);
        else
            fp_movsx_al(g);
    } else if (t->kind == TY_SHORT ||
               (t->kind == TY_ENUM && t->size == 2)) {
        if (t->is_unsigned)
            fp_movzx_ax(g);
        else
            fp_movsx_ax(g);
    }
}

/* ------------------------------------------------------------------ */
/* Conversions (all pairs)                                             */
/* ------------------------------------------------------------------ */

void cg_fp_convert(CgGen *g, Type *t, Type *from)
{
    int to_fp = cg_fp_type(t);
    int from_fp = cg_fp_type(from);

    if (!t)
        return;

    if (to_fp && from_fp) {
        /* double -> float rounds; everything else is exact. */
        if (t->kind == TY_FLOAT && from->kind != TY_FLOAT)
            fp_round_float(g);
        return;
    }
    if (to_fp) {
        fp_int_to_fp(g, from);
        if (t->kind == TY_FLOAT)
            fp_round_float(g);
        return;
    }
    if (from_fp) {
        switch (t->kind) {
        case TY_BOOL:
            fp_to_bool(g);
            return;
        case TY_LLONG:
            if (t->is_unsigned)
                fp_to_u64(g);
            else
                fp_to_i64(g);
            return;
        case TY_BITINT:
            if (t->bitint_width > 32) {
                if (t->is_unsigned)
                    fp_to_u64(g);
                else
                    fp_to_i64(g);
            } else if (t->is_unsigned) {
                fp_to_i64(g);       /* truncated int64, low half in EAX */
            } else {
                fp_to_i32(g);
            }
            cg_bitint_norm(g, t);
            return;
        case TY_CHAR:
        case TY_SHORT:
        case TY_INT:
        case TY_LONG:
        case TY_ENUM:
            if (t->enum_under && t->enum_under->kind == TY_BOOL) {
                fp_to_bool(g);
                return;
            }
            if (t->size == 8) {
                if (t->is_unsigned)
                    fp_to_u64(g);
                else
                    fp_to_i64(g);
                return;
            }
            if (t->is_unsigned)
                fp_to_i64(g);       /* truncated int64, low half in EAX */
            else
                fp_to_i32(g);
            fp_narrow(g, t);
            return;
        default:
            /* Pointers: truncate to 32 bits like an unsigned int. */
            fp_to_i64(g);
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Load / store helpers used by codegen_x86.c                          */
/* ------------------------------------------------------------------ */

void cg_fp_load_eax(CgGen *g, Type *t)
{
    if (t && t->kind == TY_FLOAT) {
        emit8(g, 0xD9);
        emit8(g, 0x00);                 /* fld dword [eax] */
    } else {
        emit8(g, 0xDD);
        emit8(g, 0x00);                 /* fld qword [eax] */
    }
}

void cg_fp_load_ecx(CgGen *g, Type *t)
{
    if (t && t->kind == TY_FLOAT) {
        emit8(g, 0xD9);
        emit8(g, 0x01);                 /* fld dword [ecx] */
    } else {
        emit8(g, 0xDD);
        emit8(g, 0x01);                 /* fld qword [ecx] */
    }
}

void cg_fp_store_ecx(CgGen *g, Type *t)
{
    if (t && t->kind == TY_FLOAT) {
        emit8(g, 0xD9);
        emit8(g, 0x19);                 /* fstp dword [ecx] */
    } else {
        emit8(g, 0xDD);
        emit8(g, 0x19);                 /* fstp qword [ecx] */
    }
}

/* Store ST(0) without popping (assignment result stays live). */
static void fp_store_keep_ecx(CgGen *g, Type *t)
{
    if (t && t->kind == TY_FLOAT) {
        emit8(g, 0xD9);
        emit8(g, 0x11);                 /* fst dword [ecx] */
    } else {
        emit8(g, 0xDD);
        emit8(g, 0x11);                 /* fst qword [ecx] */
    }
}

void cg_fp_store_keep_ecx(CgGen *g, Type *t)
{
    fp_store_keep_ecx(g, t);
}

/* cdecl argument push: ST(0) -> [esp], popping the x87 stack. */
void cg_fp_push_arg(CgGen *g, Type *t)
{
    if (t && t->kind == TY_FLOAT) {
        fp_sub_esp(g, 4);
        fp_fstp_dword_esp(g, 0);
    } else {
        fp_sub_esp(g, 8);
        fp_fstp_qword_esp(g, 0);
    }
}

/* ------------------------------------------------------------------ */
/* Discard / truthiness                                                */
/* ------------------------------------------------------------------ */

void cg_fp_discard(CgGen *g, Type *t)
{
    if (cg_fp_type(t))
        fp_drop(g);                     /* fstp st(0) */
}

void cg_fp_test_truth(CgGen *g, Type *t)
{
    (void)t;
    fp_truth_eax(g);
    emit8(g, 0x85);
    emit8(g, 0xC0);                     /* test eax, eax */
}

/* ------------------------------------------------------------------ */
/* Expression helpers                                                  */
/* ------------------------------------------------------------------ */

/* Evaluate any scalar expression and leave it on ST(0), converting plain
 * integers to double when needed. */
static void fp_eval(CgGen *g, Node *n)
{
    if (n && n->type && cc_bitint_wide(n->type)) {
        cg_bi_to_scalar(g, n, g->cc->ty_double);
        return;
    }
    cg_gen_expr(g, n);
    if (!n || !cg_fp_type(n->type))
        fp_int_to_fp(g, n ? n->type : NULL);
}

void cg_fp_gen_cast(CgGen *g, Node *n)
{
    Type *to = n ? n->cast_ty : NULL;
    Type *from = n && n->lhs ? n->lhs->type : NULL;

    if (from && cc_bitint_wide(from)) {
        if (!to || to->kind == TY_VOID) {
            cg_bi_gen_expr(g, n->lhs);
            return;
        }
        cg_bi_to_scalar(g, n->lhs, to);
        return;
    }
    cg_gen_expr(g, n ? n->lhs : NULL);
    if (!to || to->kind == TY_VOID) {
        cg_fp_discard(g, from);
        return;
    }
    if (cg_fp_type(to) || cg_fp_type(from)) {
        cg_fp_convert(g, to, from);
        return;
    }
    cg_convert_to(g, to, from);
}

void cg_fp_gen_compare(CgGen *g, Node *n)
{
    Op op = n->op;

    fp_eval(g, n->lhs);
    fp_sub_esp(g, 8);
    fp_fstp_qword_esp(g, 0);            /* depth back to 0 */
    fp_eval(g, n->rhs);
    fp_fld_qword_esp(g, 0);             /* ST0 = lhs, ST1 = rhs */
    fp_add_esp(g, 8);
    fp_fucompp(g);                      /* lhs ? rhs, pops both */
    fp_fnstsw_ax(g);
    fp_sahf(g);

    switch (op) {
    case OP_EQ:
        emit8(g, 0x0F); emit8(g, 0x94); emit8(g, 0xC0); /* sete  al */
        break;
    case OP_NE:
        emit8(g, 0x0F); emit8(g, 0x95); emit8(g, 0xC0); /* setne al */
        break;
    case OP_LT:
        emit8(g, 0x0F); emit8(g, 0x92); emit8(g, 0xC0); /* setb  al */
        break;
    case OP_LE:
        emit8(g, 0x0F); emit8(g, 0x96); emit8(g, 0xC0); /* setbe al */
        break;
    case OP_GT:
        emit8(g, 0x0F); emit8(g, 0x97); emit8(g, 0xC0); /* seta  al */
        break;
    default:
        emit8(g, 0x0F); emit8(g, 0x93); emit8(g, 0xC0); /* setae al */
        break;
    }
    if (op == OP_NE) {
        emit8(g, 0x0F); emit8(g, 0x9A); emit8(g, 0xC2); /* setp dl */
        emit8(g, 0x08); emit8(g, 0xD0);                 /* or al, dl */
    } else {
        emit8(g, 0x0F); emit8(g, 0x9B); emit8(g, 0xC2); /* setnp dl */
        emit8(g, 0x20); emit8(g, 0xD0);                 /* and al, dl */
    }
    fp_movzx_al(g);
}

void cg_fp_gen_assign(CgGen *g, Node *n)
{
    Type *lt = n->lhs ? n->lhs->type : NULL;
    Type *rt = n->rhs ? n->rhs->type : NULL;

    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        if (n->assign_off)
            emit_mov_ebp_disp_eax(g, n->assign_off);
        else
            emit8(g, 0x50);             /* push eax (address) */
        if (rt && cc_bitint_wide(rt)) {
            cg_bi_to_scalar(g, n->rhs, lt);
        } else {
            cg_gen_expr(g, n->rhs);
            cg_fp_convert(g, lt, rt);
        }
        if (n->assign_off) {
            emit8(g, 0x8B);
            emit8(g, 0x8D);             /* mov ecx, [ebp+disp32] */
            emit32(g, (unsigned int)n->assign_off);
        } else {
            emit8(g, 0x59);             /* pop ecx (address) */
        }
        fp_store_keep_ecx(g, lt);
        return;
    }

    {
        Op bop = OP_NONE;
        switch (n->op) {
        case OP_ADD_ASSIGN: bop = OP_ADD; break;
        case OP_SUB_ASSIGN: bop = OP_SUB; break;
        case OP_MUL_ASSIGN: bop = OP_MUL; break;
        case OP_DIV_ASSIGN: bop = OP_DIV; break;
        default:
            cg_err(g, n, "unsupported floating-point compound assignment");
            fp_load_double_const(g, 0.0);
            return;
        }

        cg_gen_addr(g, n->lhs);
        fp_sub_esp(g, 16);              /* [esp] = address, [esp+8..] lhs */
        emit8(g, 0x89);
        emit8(g, 0x04);
        emit8(g, 0x24);                 /* mov [esp], eax */
        cg_fp_load_eax(g, lt);          /* old value -> ST(0) */
        fp_sub_esp(g, 8);
        fp_fstp_qword_esp(g, 0);        /* force double intermediate */
        if (rt && cc_bitint_wide(rt)) {
            /* Convert the wide integer to the operation's common type: for a
             * `float` LHS that is float, so do not round through double first
             * (avoids a double-rounding step; cf. cg_gen_assign). */
            Type *rt_conv = (n->cast_ty && cg_fp_type(n->cast_ty))
                                ? n->cast_ty
                                : ((lt && lt->kind == TY_FLOAT)
                                       ? g->cc->ty_float
                                       : g->cc->ty_double);
            cg_bi_to_scalar(g, n->rhs, rt_conv);
        } else {
            cg_gen_expr(g, n->rhs);
            if (!cg_fp_type(rt))
                fp_int_to_fp(g, rt);
        }
        switch (bop) {
        case OP_ADD: fp_fadd_qword_esp(g, 0); break;
        case OP_SUB: fp_fsubr_qword_esp(g, 0); break;
        case OP_MUL: fp_fmul_qword_esp(g, 0); break;
        default:     fp_fdivr_qword_esp(g, 0); break;
        }
        fp_add_esp(g, 8);
        if (lt && lt->kind == TY_FLOAT)
            fp_round_float(g);
        emit8(g, 0x59);                 /* pop ecx (address) */
        fp_store_keep_ecx(g, lt);
        fp_add_esp(g, 12);
    }
}

void cg_fp_gen_incdec(CgGen *g, Node *n)
{
    Type *t = n->lhs ? n->lhs->type : NULL;
    int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);
    int dec = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC);

    cg_gen_addr(g, n->lhs);
    emit8(g, 0x50);                     /* push eax (address) */
    cg_fp_load_eax(g, t);               /* old -> ST(0) */
    emit8(g, 0xD9);
    emit8(g, 0xC0);                     /* fld st(0): keep old */
    fp_fld1(g);                         /* ST0 = 1.0 */
    if (dec) {
        emit8(g, 0xDE);
        emit8(g, 0xE9);                 /* fsubp st(1), st(0) */
    } else {
        emit8(g, 0xDE);
        emit8(g, 0xC1);                 /* faddp st(1), st(0) */
    }
    if (t && t->kind == TY_FLOAT)
        fp_round_float(g);              /* ST0 = new, ST1 = old */
    emit8(g, 0x8B);
    emit8(g, 0x0C);
    emit8(g, 0x24);                     /* mov ecx, [esp] */
    fp_store_keep_ecx(g, t);
    if (post) {
        emit8(g, 0xD9);
        emit8(g, 0xC9);                 /* fxch st(1): ST0 = old */
    }
    emit8(g, 0xDD);
    emit8(g, 0xD9);                     /* fstp st(1) */
    fp_add_esp(g, 4);
}

/* ------------------------------------------------------------------ */
/* Top-level floating-point expression generator                       */
/* ------------------------------------------------------------------ */

void cg_fp_gen_expr(CgGen *g, Node *n)
{
    if (!n) {
        fp_load_double_const(g, 0.0);
        return;
    }

    switch (n->kind) {
    case ND_FNUM:
        if (n->type && n->type->kind == TY_FLOAT)
            fp_load_float_const(g, n->fval);
        else
            fp_load_double_const(g, n->fval);
        return;

    case ND_VAR:
    case ND_COMPOUND:
        cg_gen_addr(g, n);
        cg_fp_load_eax(g, n->type);
        return;

    case ND_MEMBER:
    case ND_INDEX:
        cg_gen_addr(g, n);
        cg_fp_load_eax(g, n->type);
        return;

    case ND_UN:
        switch (n->op) {
        case OP_DEREF:
            cg_gen_addr(g, n);
            cg_fp_load_eax(g, n->type);
            return;
        case OP_NEG:
            fp_eval(g, n->lhs);
            fp_fchs(g);
            return;
        case OP_POS:
            fp_eval(g, n->lhs);
            return;
        case OP_PRE_INC:
        case OP_PRE_DEC:
        case OP_POST_INC:
        case OP_POST_DEC:
            cg_fp_gen_incdec(g, n);
            return;
        default:
            cg_err(g, n, "unsupported floating-point unary operator");
            fp_load_double_const(g, 0.0);
            return;
        }

    case ND_BIN:
        if (n->op != OP_ADD && n->op != OP_SUB && n->op != OP_MUL &&
            n->op != OP_DIV) {
            cg_err(g, n, "unsupported floating-point binary operator");
            fp_load_double_const(g, 0.0);
            return;
        }
        fp_eval(g, n->lhs);
        fp_sub_esp(g, 8);
        fp_fstp_qword_esp(g, 0);        /* x87 depth back to 0 */
        fp_eval(g, n->rhs);
        switch (n->op) {
        case OP_ADD: fp_fadd_qword_esp(g, 0); break;
        case OP_SUB: fp_fsubr_qword_esp(g, 0); break;
        case OP_MUL: fp_fmul_qword_esp(g, 0); break;
        default:     fp_fdivr_qword_esp(g, 0); break;
        }
        fp_add_esp(g, 8);
        if (n->type && n->type->kind == TY_FLOAT)
            fp_round_float(g);
        return;

    case ND_ASSIGN:
        cg_gen_assign_unified(g, n);
        return;

    case ND_COND: {
        int else_lab = cg_new_label(g);
        int end_lab = cg_new_label(g);
        cg_gen_expr(g, n->cond);
        cg_test_truth(g, n->cond ? n->cond->type : NULL);
        emit_jcc_label(g, 0x4, else_lab);
        cg_gen_expr(g, n->then);
        cg_fp_convert(g, n->type, n->then ? n->then->type : NULL);
        emit_jmp_label(g, end_lab);
        cg_place_label(g, else_lab);
        cg_gen_expr(g, n->els);
        cg_fp_convert(g, n->type, n->els ? n->els->type : NULL);
        cg_place_label(g, end_lab);
        return;
    }

    case ND_COMMA:
        cg_gen_expr(g, n->lhs);
        cg_fp_discard(g, n->lhs ? n->lhs->type : NULL);
        cg_gen_expr(g, n->rhs);
        cg_fp_convert(g, n->type, n->rhs ? n->rhs->type : NULL);
        return;

    case ND_CALL:
        cg_gen_call(g, n);
        return;

    case ND_CAST:
        cg_fp_gen_cast(g, n);
        return;

    case ND_NUM:
        emit8(g, 0xB8);
        emit32(g, (unsigned int)n->ival);
        fp_int_to_fp(g, n->type);
        if (n->type && n->type->kind == TY_FLOAT)
            fp_round_float(g);
        return;

    case ND_SIZEOF:
        emit8(g, 0xB8);
        emit32(g, n->type ? (unsigned int)n->type->size : 0);
        fp_int_to_fp(g, NULL);
        return;

    default:
        cg_err(g, n, "unsupported floating-point expression node");
        fp_load_double_const(g, 0.0);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* ISO C23 `_Complex` backend (M15d)                                   */
/*                                                                     */
/* A complex value is represented exactly like an aggregate: every      */
/* expression leaves the address of its 8-byte (float complex) or       */
/* 16-byte (double complex) value in EAX.  The layout is the ISO C23    */
/* 6.2.5p16 `float[2]` / `double[2]` form: real component first, then   */
/* the imaginary component.                                             */
/* ------------------------------------------------------------------ */

int cg_cx_type(Type *t)
{
    return t && (t->kind == TY_CFLOAT || t->kind == TY_CDOUBLE);
}

static int cx_elem_size(Type *t)
{
    return (t && t->kind == TY_CFLOAT) ? 4 : 8;
}

/* ModRM with mod=10 (disp32): rm 0=EAX, 1=ECX, 5=EBP. */
static void cx_modrm(CgGen *g, int reg, int rm, int disp)
{
    emit8(g, (unsigned int)(0x80u | ((reg & 7) << 3) | (rm & 7)));
    emit32(g, (unsigned int)disp);
}

static void cx_fld(CgGen *g, int base, int reg, int disp, int size)
{
    emit8(g, size == 4 ? 0xD9 : 0xDD);
    cx_modrm(g, 0, base, disp);
    (void)reg;
}

static void cx_fstp(CgGen *g, int base, int disp, int size)
{
    emit8(g, size == 4 ? 0xD9 : 0xDD);
    cx_modrm(g, 3, base, disp);
}

static void cx_fld_ebp(CgGen *g, int disp, int size)  { cx_fld(g, 5, 0, disp, size); }
static void cx_fstp_ebp(CgGen *g, int disp, int size) { cx_fstp(g, 5, disp, size); }
static void cx_fld_eax(CgGen *g, int disp, int size)  { cx_fld(g, 0, 0, disp, size); }
static void cx_fstp_eax(CgGen *g, int disp, int size) { cx_fstp(g, 0, disp, size); }
static void cx_fstp_ecx(CgGen *g, int disp, int size) { cx_fstp(g, 1, disp, size); }

/* ST(0) = ST(0) op [ebp+disp]. */
static void cx_fadd_ebp(CgGen *g, int disp, int size)
{
    emit8(g, size == 4 ? 0xD8 : 0xDC);
    cx_modrm(g, 0, 5, disp);
}
static void cx_fsub_ebp(CgGen *g, int disp, int size)
{
    emit8(g, size == 4 ? 0xD8 : 0xDC);
    cx_modrm(g, 4, 5, disp);
}

/* mov ecx, [eax+disp] / mov [ebp+disp], ecx / mov [eax+disp], edx */
static void cx_mov_ecx_eax(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    cx_modrm(g, 1, 0, disp);
}
static void cx_mov_ebp_ecx(CgGen *g, int disp)
{
    emit8(g, 0x89);
    cx_modrm(g, 1, 5, disp);
}
static void cx_mov_ecx_ebp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    cx_modrm(g, 1, 5, disp);
}
static void cx_mov_edx_eax(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    cx_modrm(g, 2, 0, disp);
}
static void cx_mov_ecx_edx(CgGen *g, int disp)
{
    emit8(g, 0x89);
    cx_modrm(g, 2, 1, disp);
}
static void cx_mov_eax_esp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x84);
    emit8(g, 0x24);
    emit32(g, (unsigned int)disp);
}
static void cx_mov_ecx_esp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x8C);
    emit8(g, 0x24);
    emit32(g, (unsigned int)disp);
}
static void cx_lea_eax_ebp(CgGen *g, int disp)
{
    emit8(g, 0x8D);
    cx_modrm(g, 0, 5, disp);
}
static void cx_mov_eax_ebp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    cx_modrm(g, 0, 5, disp);
}
static void cx_mov_ebp_eax(CgGen *g, int disp)
{
    emit8(g, 0x89);
    cx_modrm(g, 0, 5, disp);
}

/* Copy `size` bytes from [EAX] to [EBP+off]. */
static void cx_copy_from_eax(CgGen *g, int off, int size)
{
    int i;
    for (i = 0; i + 4 <= size; i += 4) {
        cx_mov_ecx_eax(g, i);
        cx_mov_ebp_ecx(g, off + i);
    }
}

/* Copy `size` bytes from [EAX] to [ECX]. */
static void cx_copy_eax_ecx(CgGen *g, int size)
{
    int i;
    for (i = 0; i + 4 <= size; i += 4) {
        cx_mov_edx_eax(g, i);
        cx_mov_ecx_edx(g, i);
    }
}

/* Copy `size` bytes between two EBP-relative frame slots. */
static void cx_copy_frame(CgGen *g, int dst, int src, int size)
{
    int i;
    for (i = 0; i + 4 <= size; i += 4) {
        cx_mov_eax_ebp(g, src + i);
        cx_mov_ebp_eax(g, dst + i);
    }
}

/* EAX = (component at offA == component at offB) as 0/1.  This uses an
 * exact integer-bit comparison (with +0/-0 normalization and NaN
 * rejection) so it does not depend on x87 condition-code plumbing. */
static void cx_eq_eax(CgGen *g, int offA, int offB, int elem)
{
    int eq_lab = cg_new_label(g);
    int done_lab = cg_new_label(g);
    int not_lab = cg_new_label(g);
    int zero_lab = cg_new_label(g);

    /* ECX = low 32 bits of A, EDX = high 32 bits (or 0 for float). */
    emit8(g, 0x8B);
    cx_modrm(g, 1, 5, offA);            /* mov ecx, [ebp+offA] */
    if (elem == 8) {
        emit8(g, 0x8B);
        cx_modrm(g, 2, 5, offA + 4);    /* mov edx, [ebp+offA+4] */
    }
    /* Compare the raw bits. */
    emit8(g, 0x3B);
    cx_modrm(g, 1, 5, offB);            /* cmp ecx, [ebp+offB] */
    emit_jcc_label(g, 0x5, zero_lab);   /* jne try_zero */
    if (elem == 8) {
        emit8(g, 0x3B);
        cx_modrm(g, 2, 5, offB + 4);    /* cmp edx, [ebp+offB+4] */
        emit_jcc_label(g, 0x5, zero_lab);
        /* Identical bits: reject a NaN. */
        emit8(g, 0x89);
        emit8(g, 0xD0);                 /* mov eax, edx */
        emit8(g, 0x25);
        emit32(g, 0x7FF00000u);         /* and eax, 0x7FF00000 */
        emit8(g, 0x3D);
        emit32(g, 0x7FF00000u);         /* cmp eax, 0x7FF00000 */
        emit_jcc_label(g, 0x5, eq_lab); /* jne equal */
        emit8(g, 0x89);
        emit8(g, 0xD0);                 /* mov eax, edx */
        emit8(g, 0x25);
        emit32(g, 0x000FFFFFu);         /* and eax, mantissa high */
        emit8(g, 0x09);
        emit8(g, 0xC8);                 /* or eax, ecx */
        emit_jcc_label(g, 0x5, not_lab);/* jnz not_equal (NaN) */
    } else {
        emit8(g, 0x89);
        emit8(g, 0xC8);                 /* mov eax, ecx */
        emit8(g, 0x25);
        emit32(g, 0x7F800000u);         /* and eax, exponent */
        emit8(g, 0x3D);
        emit32(g, 0x7F800000u);         /* cmp eax, exponent all ones */
        emit_jcc_label(g, 0x5, eq_lab);
        emit8(g, 0x89);
        emit8(g, 0xC8);                 /* mov eax, ecx */
        emit8(g, 0x25);
        emit32(g, 0x007FFFFFu);         /* and eax, mantissa */
        emit_jcc_label(g, 0x5, not_lab);/* jnz not_equal (NaN) */
    }
    emit_jmp_label(g, eq_lab);

    cg_place_label(g, zero_lab);
    /* Different bits: equal only when both are zero (any sign). */
    if (elem == 8) {
        emit8(g, 0x89);
        emit8(g, 0xD0);                 /* mov eax, edx */
        emit8(g, 0x25);
        emit32(g, 0x7FFFFFFFu);
        emit8(g, 0x09);
        emit8(g, 0xC8);                 /* or eax, ecx */
        emit_jcc_label(g, 0x5, not_lab);
        emit8(g, 0x8B);
        cx_modrm(g, 0, 5, offB + 4);    /* mov eax, [ebp+offB+4] */
        emit8(g, 0x25);
        emit32(g, 0x7FFFFFFFu);
        emit8(g, 0x0B);
        cx_modrm(g, 0, 5, offB);        /* or eax, [ebp+offB] */
        emit_jcc_label(g, 0x5, not_lab);
    } else {
        emit8(g, 0x89);
        emit8(g, 0xC8);                 /* mov eax, ecx */
        emit8(g, 0x25);
        emit32(g, 0x7FFFFFFFu);
        emit_jcc_label(g, 0x5, not_lab);
        emit8(g, 0x8B);
        cx_modrm(g, 0, 5, offB);        /* mov eax, [ebp+offB] */
        emit8(g, 0x25);
        emit32(g, 0x7FFFFFFFu);
        emit_jcc_label(g, 0x5, not_lab);
    }

    cg_place_label(g, eq_lab);
    emit8(g, 0xB8);
    emit32(g, 1u);
    emit_jmp_label(g, done_lab);
    cg_place_label(g, not_lab);
    emit_xor_eax_eax(g);
    cg_place_label(g, done_lab);
}

/* Real part of `lhs / (re + i*im)`, with `lhs` on the stack as a double and
 * the complex RHS address in EAX.  Leaves the double result on ST(0). */
static void cx_real_div_on_st(CgGen *g, Type *rhs_ty)
{
    int is_f32 = rhs_ty && rhs_ty->kind == TY_CFLOAT;

    emit8(g, is_f32 ? 0xD9 : 0xDD);
    emit8(g, 0x00);                 /* fld dword/qword [eax] (re) */
    emit8(g, 0xD8); emit8(g, 0xC8); /* fmul st0, st0 (re^2) */
    if (is_f32) {
        emit8(g, 0xD9); emit8(g, 0x40); emit8(g, 0x04); /* fld dword [eax+4] */
    } else {
        emit8(g, 0xDD); emit8(g, 0x40); emit8(g, 0x08); /* fld qword [eax+8] */
    }
    emit8(g, 0xD8); emit8(g, 0xC8); /* fmul st0, st0 (im^2) */
    emit8(g, 0xDE); emit8(g, 0xC1); /* faddp st1, st0 (den) */
    emit8(g, 0xDD); emit8(g, 0x04); emit8(g, 0x24); /* fld qword [esp] (lhs) */
    emit8(g, is_f32 ? 0xD9 : 0xDD);
    emit8(g, 0x00);                 /* fld dword/qword [eax] (re) */
    emit8(g, 0xDE); emit8(g, 0xC9); /* fmulp st1, st0 (lhs*re) */
    emit8(g, 0xDE); emit8(g, 0xF1); /* fdivrp st1, st0 */
}

/* Materialize a real expression on ST(0) in `target`'s real type. */
static void cx_real_on_st(CgGen *g, Node *n, Type *target)
{
    Type *from = n ? n->type : NULL;
    int elem = cx_elem_size(target);

    if (!n) {
        fp_fldz(g);
        return;
    }
    if (from && cc_bitint_wide(from)) {
        cg_bi_to_scalar(g, n, elem == 4 ? g->cc->ty_float : g->cc->ty_double);
        return;
    }
    cg_gen_expr(g, n);
    if (!cg_fp_type(from))
        fp_int_to_fp(g, from);
    if (elem == 4)
        fp_round_float(g);
}

/* Convert `n` into `target` and store it at [EBP+off]. */
void cg_cx_eval_to(CgGen *g, Node *n, Type *target, int off)
{
    Type *from;
    int elem;
    int size;

    if (!target || !cg_cx_type(target))
        return;
    elem = cx_elem_size(target);
    size = target->size;

    if (!n) {
        int i;
        emit_xor_eax_eax(g);
        for (i = 0; i < size; i += 4)
            cx_mov_ebp_eax(g, off + i);
        return;
    }

    from = n->type;
    if (cg_cx_type(from)) {
        int src_elem = cx_elem_size(from);
        if (from->kind == target->kind) {
            cg_gen_expr(g, n);
            cx_copy_from_eax(g, off, size);
            return;
        }
        cg_gen_expr(g, n);              /* EAX = source address */
        cx_fld_eax(g, 0, src_elem);     /* ST0 = re */
        cx_fld_eax(g, src_elem, src_elem); /* ST0 = im, ST1 = re */
        if (elem == 4) {
            if (src_elem == 8)
                fp_round_float(g);
            cx_fstp_ebp(g, off + 4, 4);
            if (src_elem == 8)
                fp_round_float(g);
            cx_fstp_ebp(g, off, 4);
        } else {
            cx_fstp_ebp(g, off + 8, 8);
            cx_fstp_ebp(g, off, 8);
        }
        return;
    }

    /* Real -> complex: (re = (T)value, im = +0.0). */
    cx_real_on_st(g, n, target);
    cx_fstp_ebp(g, off, elem);
    fp_fldz(g);
    cx_fstp_ebp(g, off + elem, elem);
}

/* Convert `n` into `target` through the destination pointer at [ESP].
 * Leaves the destination pointer in EAX (the caller pops it). */
void cg_cx_eval_to_ptr(CgGen *g, Node *n, Type *target)
{
    Type *from;
    int elem;
    int size;

    if (!target || !cg_cx_type(target))
        return;
    elem = cx_elem_size(target);
    size = target->size;

    if (!n) {
        emit8(g, 0x8B);
        emit8(g, 0x0C);
        emit8(g, 0x24);         /* mov ecx, [esp] */
        emit_xor_eax_eax(g);
        {
            int i;
            for (i = 0; i < size; i += 4)
                cx_mov_ecx_edx(g, i);
        }
        emit8(g, 0x8B);
        emit8(g, 0x04);
        emit8(g, 0x24);         /* mov eax, [esp] */
        return;
    }

    from = n->type;
    if (cg_cx_type(from)) {
        int src_elem = cx_elem_size(from);
        if (from->kind == target->kind) {
            cg_gen_expr(g, n);  /* EAX = source */
            emit8(g, 0x8B);
            emit8(g, 0x0C);
            emit8(g, 0x24);     /* mov ecx, [esp] (destination) */
            cx_copy_eax_ecx(g, size);
            emit8(g, 0x8B);
            emit8(g, 0x04);
            emit8(g, 0x24);
            return;
        }
        cg_gen_expr(g, n);
        emit_push_eax(g);       /* [esp]=source, [esp+4]=destination */
        cx_fld_eax(g, 0, src_elem);
        cx_fld_eax(g, src_elem, src_elem);
        cx_mov_ecx_esp(g, 4);
        if (elem == 4) {
            if (src_elem == 8)
                fp_round_float(g);
            cx_fstp_ecx(g, 4, 4);
            if (src_elem == 8)
                fp_round_float(g);
            cx_fstp_ecx(g, 0, 4);
        } else {
            cx_fstp_ecx(g, 8, 8);
            cx_fstp_ecx(g, 0, 8);
        }
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 0x04);         /* add esp, 4 (drop saved source) */
        emit8(g, 0x8B);
        emit8(g, 0x04);
        emit8(g, 0x24);         /* mov eax, [esp] */
        return;
    }

    cx_real_on_st(g, n, target);
    emit8(g, 0x8B);
    emit8(g, 0x0C);
    emit8(g, 0x24);             /* mov ecx, [esp] */
    cx_fstp_ecx(g, 0, elem);
    fp_fldz(g);
    cx_fstp_ecx(g, elem, elem);
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);
}

/* Complex -> real/integer scalar: the real component, converted. */
void cg_cx_to_scalar(CgGen *g, Node *n, Type *target)
{
    Type *from = n ? n->type : NULL;

    if (!from || !cg_cx_type(from)) {
        if (n) {
            cg_gen_expr(g, n);
            if (target)
                cg_convert_to(g, target, from);
        }
        return;
    }
    if (target && target->kind == TY_BOOL) {
        cg_gen_expr(g, n);          /* EAX = complex address */
        cg_cx_test_truth(g, from);  /* true iff re != 0 || im != 0 */
        return;
    }
    cg_gen_expr(g, n);          /* EAX = complex address */
    cx_fld_eax(g, 0, cx_elem_size(from));
    cg_fp_convert(g, target,
                  from->kind == TY_CFLOAT ? g->cc->ty_float
                                          : g->cc->ty_double);
}

/* Shared complex binary operator over frame slots. */
static void cx_binop_offsets(CgGen *g, Op op, Type *t, int a, int b, int r)
{
    int elem = cx_elem_size(t);

    if (op == OP_MUL || op == OP_DIV) {
        const char *name = (op == OP_MUL)
            ? (elem == 4 ? "__rt_cmul_f" : "__rt_cmul_d")
            : (elem == 4 ? "__rt_cdiv_f" : "__rt_cdiv_d");
        if (!g->out->obj_mode && !rt_find_export(name)) {
            cg_err(g, NULL, "missing complex runtime helper '%s'", name);
            return;
        }
        cx_lea_eax_ebp(g, r);
        emit_push_eax(g);       /* out */
        cx_lea_eax_ebp(g, b);
        emit_push_eax(g);       /* b */
        cx_lea_eax_ebp(g, a);
        emit_push_eax(g);       /* a */
        cg_emit_call_name(g, name, NULL);
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 12);
        return;
    }

    if (op != OP_ADD && op != OP_SUB) {
        cg_err(g, NULL, "unsupported complex binary operator");
        return;
    }
    cx_fld_ebp(g, a, elem);
    if (op == OP_ADD)
        cx_fadd_ebp(g, b, elem);
    else
        cx_fsub_ebp(g, b, elem);
    cx_fstp_ebp(g, r, elem);

    cx_fld_ebp(g, a + elem, elem);
    if (op == OP_ADD)
        cx_fadd_ebp(g, b + elem, elem);
    else
        cx_fsub_ebp(g, b + elem, elem);
    cx_fstp_ebp(g, r + elem, elem);
}

static void cx_gen_bin(CgGen *g, Node *n)
{
    Type *t = n->type;

    cg_cx_eval_to(g, n->lhs, t, n->cx_tmp1);
    cg_cx_eval_to(g, n->rhs, t, n->cx_tmp2);
    cx_binop_offsets(g, n->op, t, n->cx_tmp1, n->cx_tmp2, n->cx_off);
    cx_lea_eax_ebp(g, n->cx_off);
}

static void cx_gen_un(CgGen *g, Node *n)
{
    Type *t = n->type;
    Type *ot = n->lhs ? n->lhs->type : NULL;

    if (n->op == OP_REAL || n->op == OP_IMAG) {
        if (cg_cx_type(ot)) {
            int elem = cx_elem_size(ot);
            cg_gen_expr(g, n->lhs);
            cx_fld_eax(g, (n->op == OP_IMAG) ? elem : 0, elem);
            return;
        }
        if (n->op == OP_REAL) {
            cg_gen_expr(g, n->lhs);
            return;
        }
        /* __imag__ of a real operand is zero of that operand's type. */
        if (cg_fp_type(t))
            fp_fldz(g);
        else
            emit_xor_eax_eax(g);
        return;
    }

    if (n->op == OP_PRE_INC || n->op == OP_PRE_DEC ||
        n->op == OP_POST_INC || n->op == OP_POST_DEC) {
        int elem = cx_elem_size(t);
        int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);
        int dec = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC);

        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);       /* destination address */
        if (post)
            cx_copy_from_eax(g, n->cx_tmp1, t->size);
        cx_fld_eax(g, 0, elem);
        fp_fld1(g);
        if (dec) {
            emit8(g, 0xDE);
            emit8(g, 0xE9);     /* fsubp st(1), st(0) */
        } else {
            emit8(g, 0xDE);
            emit8(g, 0xC1);     /* faddp st(1), st(0) */
        }
        if (elem == 4)
            fp_round_float(g);
        cx_fstp_eax(g, 0, elem);
        emit8(g, 0x58);         /* pop eax (destination) */
        if (post)
            cx_lea_eax_ebp(g, n->cx_tmp1);
        return;
    }

    if (n->op != OP_NEG && n->op != OP_POS) {
        cg_err(g, n, "unsupported complex unary operator");
        emit_xor_eax_eax(g);
        return;
    }
    cg_cx_eval_to(g, n->lhs, t, n->cx_tmp1);
    if (n->op == OP_POS) {
        cx_copy_frame(g, n->cx_off, n->cx_tmp1, t->size);
    } else {
        int elem = cx_elem_size(t);
        cx_fld_ebp(g, n->cx_tmp1, elem);
        fp_fchs(g);
        cx_fstp_ebp(g, n->cx_off, elem);
        cx_fld_ebp(g, n->cx_tmp1 + elem, elem);
        fp_fchs(g);
        cx_fstp_ebp(g, n->cx_off + elem, elem);
    }
    cx_lea_eax_ebp(g, n->cx_off);
}

static void cx_gen_cond(CgGen *g, Node *n)
{
    int else_lab = cg_new_label(g);
    int end_lab = cg_new_label(g);

    cg_gen_expr(g, n->cond);
    cg_test_truth(g, n->cond ? n->cond->type : NULL);
    emit_jcc_label(g, 0x4, else_lab);
    cg_cx_eval_to(g, n->then, n->type, n->cx_off);
    emit_jmp_label(g, end_lab);
    cg_place_label(g, else_lab);
    cg_cx_eval_to(g, n->els, n->type, n->cx_off);
    cg_place_label(g, end_lab);
    cx_lea_eax_ebp(g, n->cx_off);
}

static void cx_gen_builtin(CgGen *g, Node *n)
{
    Type *t = n->type;
    int elem = cx_elem_size(t);

    cx_real_on_st(g, n->lhs, t);
    cx_fstp_ebp(g, n->cx_off, elem);
    cx_real_on_st(g, n->rhs, t);
    cx_fstp_ebp(g, n->cx_off + elem, elem);
    cx_lea_eax_ebp(g, n->cx_off);
}

static void cx_gen_cast(CgGen *g, Node *n)
{
    Type *to = n->cast_ty ? n->cast_ty : n->type;

    if (!to)
        return;
    if (cg_cx_type(to)) {
        cg_cx_eval_to(g, n->lhs, to, n->cx_off);
        cx_lea_eax_ebp(g, n->cx_off);
        return;
    }
    if (to->kind == TY_VOID) {
        if (n->lhs)
            cg_gen_expr(g, n->lhs);
        return;
    }
    cg_cx_to_scalar(g, n->lhs, to);
}

void cg_cx_gen_compare(CgGen *g, Node *n)
{
    Type *lt = n->lhs ? n->lhs->type : NULL;
    Type *rt = n->rhs ? n->rhs->type : NULL;
    Type *common = n->cast_ty;
    int elem;

    if (!common || !cg_cx_type(common)) {
        int wide = 0;
        if (lt && (lt->kind == TY_DOUBLE || lt->kind == TY_CDOUBLE))
            wide = 1;
        if (rt && (rt->kind == TY_DOUBLE || rt->kind == TY_CDOUBLE))
            wide = 1;
        common = wide ? g->cc->ty_cdouble : g->cc->ty_cfloat;
    }
    elem = cx_elem_size(common);
    cg_cx_eval_to(g, n->lhs, common, n->cx_tmp1);
    cg_cx_eval_to(g, n->rhs, common, n->cx_tmp2);
    cx_eq_eax(g, n->cx_tmp1, n->cx_tmp2, elem);
    emit_push_eax(g);
    cx_eq_eax(g, n->cx_tmp1 + elem, n->cx_tmp2 + elem, elem);
    emit8(g, 0x59);             /* pop ecx */
    emit8(g, 0x21);
    emit8(g, 0xC8);             /* and eax, ecx */
    if (n->op == OP_NE) {
        emit8(g, 0x83);
        emit8(g, 0xF0);
        emit8(g, 0x01);         /* xor eax, 1 */
    } else if (n->op != OP_EQ) {
        cg_err(g, n, "complex ordering comparison is not allowed");
    }
}

/* EAX = (component at [EAX+off] != 0.0) as 0/1, using raw bits (NaN is
 * nonzero, +/-0 are zero). */
static void cx_truth_comp_eax(CgGen *g, int off, int elem)
{
    emit8(g, 0x8B);
    cx_modrm(g, 1, 0, off);             /* mov ecx, [eax+off] */
    if (elem == 8) {
        emit8(g, 0x8B);
        cx_modrm(g, 2, 0, off + 4);     /* mov edx, [eax+off+4] */
        emit8(g, 0x81);
        emit8(g, 0xE2);
        emit32(g, 0x7FFFFFFFu);         /* and edx, 0x7FFFFFFF */
        emit8(g, 0x09);
        emit8(g, 0xCA);                 /* or edx, ecx */
    } else {
        emit8(g, 0x81);
        emit8(g, 0xE1);
        emit32(g, 0x7FFFFFFFu);         /* and ecx, 0x7FFFFFFF */
    }
    emit8(g, 0x0F);
    emit8(g, 0x95);
    emit8(g, 0xC0);                     /* setne al */
    fp_movzx_al(g);
}

void cg_cx_test_truth(CgGen *g, Type *t)
{
    int elem = cx_elem_size(t);

    emit_push_eax(g);           /* save value address */
    cx_truth_comp_eax(g, 0, elem);
    emit_push_eax(g);           /* truth(re) */
    cx_mov_eax_esp(g, 4);       /* saved address */
    cx_truth_comp_eax(g, elem, elem);
    emit8(g, 0x59);             /* pop ecx = truth(re) */
    emit8(g, 0x09);
    emit8(g, 0xC8);             /* or eax, ecx */
    emit8(g, 0x83);
    emit8(g, 0xC4);
    emit8(g, 0x04);             /* add esp, 4 */
    emit8(g, 0x85);
    emit8(g, 0xC0);             /* test eax, eax */
}

void cg_cx_gen_assign(CgGen *g, Node *n)
{
    Type *lt = n->lhs ? n->lhs->type : NULL;

    if (!cg_cx_type(lt)) {
        /* Real/integer destination: complex -> real conversion. */
        if (n->op == OP_ASSIGN || !n->assign_off) {
            cg_gen_addr(g, n->lhs);
            emit_push_eax(g);
            cg_cx_to_scalar(g, n->rhs, lt);
            emit8(g, 0x59);         /* pop ecx (destination) */
            if (cg_fp_type(lt))
                fp_store_keep_ecx(g, lt); /* assignment result stays in ST0 */
            else
                cg_store_ecx(g, lt);
            return;
        }
        /* Compound assignment to a real/integer object with a complex RHS
         * (ISO C23 6.3.1.7 converts the RHS by discarding its imaginary
         * part first). */
        cg_gen_addr(g, n->lhs);
        cx_mov_ebp_eax(g, n->assign_off);
        if (cg_fp_type(lt)) {
            Op bop = OP_NONE;
            cx_mov_eax_ebp(g, n->assign_off);
            emit8(g, 0x89);
            emit8(g, 0xC1);         /* mov ecx, eax */
            cg_load_ecx(g, lt);     /* old value -> ST(0) */
            fp_sub_esp(g, 8);
            fp_fstp_qword_esp(g, 0); /* force double intermediate */
            if (n->op == OP_DIV_ASSIGN) {
                /* Full complex division; keep only the real part. */
                cg_gen_expr(g, n->rhs);
                cx_real_div_on_st(g, n->rhs ? n->rhs->type : NULL);
            } else {
                cg_cx_to_scalar(g, n->rhs, lt);
                switch (n->op) {
                case OP_ADD_ASSIGN: bop = OP_ADD; break;
                case OP_SUB_ASSIGN: bop = OP_SUB; break;
                case OP_MUL_ASSIGN: bop = OP_MUL; break;
                default: break;
                }
                switch (bop) {
                case OP_ADD: fp_fadd_qword_esp(g, 0); break;
                case OP_SUB: fp_fsubr_qword_esp(g, 0); break;
                default:     fp_fmul_qword_esp(g, 0); break;
                }
            }
            fp_add_esp(g, 8);
            if (lt->kind == TY_FLOAT)
                fp_round_float(g);
            cx_mov_ecx_ebp(g, n->assign_off);
            fp_store_keep_ecx(g, lt);
            return;
        }
        /* Integer destination: compute in double (common real type) before
         * narrowing back to lt so `-=` preserves lhs - rhs and fractional
         * RHS values (e.g. `i *= 1.5`) are not truncated prematurely. */
        {
            Op bop = OP_NONE;
            cx_mov_eax_ebp(g, n->assign_off);
            emit8(g, 0x89);
            emit8(g, 0xC1);             /* mov ecx, eax */
            cg_load_ecx(g, lt);         /* old value -> EAX (or EDX:EAX) */
            fp_int_to_fp(g, lt);        /* old value -> ST(0) */
            fp_sub_esp(g, 8);
            fp_fstp_qword_esp(g, 0);    /* save old as double */
            if (n->op == OP_DIV_ASSIGN) {
                /* Full complex division; keep only the real part. */
                cg_gen_expr(g, n->rhs);
                cx_real_div_on_st(g, n->rhs ? n->rhs->type : NULL);
            } else {
                cg_cx_to_scalar(g, n->rhs, g->cc->ty_double);
                switch (n->op) {
                case OP_ADD_ASSIGN: bop = OP_ADD; break;
                case OP_SUB_ASSIGN: bop = OP_SUB; break;
                case OP_MUL_ASSIGN: bop = OP_MUL; break;
                default: break;
                }
                switch (bop) {
                case OP_ADD: fp_fadd_qword_esp(g, 0); break;
                case OP_SUB: fp_fsubr_qword_esp(g, 0); break;
                default:     fp_fmul_qword_esp(g, 0); break;
                }
            }
            fp_add_esp(g, 8);
            cg_fp_convert(g, lt, g->cc->ty_double);
            cx_mov_ecx_ebp(g, n->assign_off);
            cg_store_ecx(g, lt);
            return;
        }
    }

    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);       /* destination */
        cg_cx_eval_to_ptr(g, n->rhs, lt);
        emit8(g, 0x58);         /* pop eax (destination) */
        return;
    }

    /* Compound assignment z += w etc. */
    cg_gen_addr(g, n->lhs);
    cx_mov_ebp_eax(g, n->assign_off);
    cx_copy_from_eax(g, n->cx_tmp1, lt->size);
    cg_cx_eval_to(g, n->rhs, lt, n->cx_tmp2);
    {
        Op bop = OP_NONE;
        switch (n->op) {
        case OP_ADD_ASSIGN: bop = OP_ADD; break;
        case OP_SUB_ASSIGN: bop = OP_SUB; break;
        case OP_MUL_ASSIGN: bop = OP_MUL; break;
        case OP_DIV_ASSIGN: bop = OP_DIV; break;
        default:
            cg_err(g, n, "unsupported complex compound assignment");
            break;
        }
        cx_binop_offsets(g, bop, lt, n->cx_tmp1, n->cx_tmp2, n->cx_off);
    }
    cx_mov_eax_ebp(g, n->assign_off);
    /* Copy the result frame slot through the saved destination pointer. */
    {
        int i;
        for (i = 0; i + 4 <= lt->size; i += 4) {
            emit8(g, 0x8B);
            cx_modrm(g, 1, 5, n->cx_off + i); /* mov ecx, [ebp+off] */
            emit8(g, 0x89);
            cx_modrm(g, 1, 0, i);             /* mov [eax+i], ecx */
        }
    }
}

void cg_cx_gen_bi_assign(CgGen *g, Node *n)
{
    Type *lt = n->lhs->type;

    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);
        cg_bi_eval_to_ptr(g, n->rhs, lt);
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 0x04);             /* add esp, 4 (destination) */
        return;
    }

    cg_gen_addr(g, n->lhs);
    emit_push_eax(g);               /* [esp] = destination */
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                 /* mov eax, [esp] */
    cg_bi_load_addr_to_fp(g, lt, g->cc->ty_double);
    emit8(g, 0x83); emit8(g, 0xEC); emit8(g, 0x08);
    emit8(g, 0xDD); emit8(g, 0x1C); emit8(g, 0x24); /* fstp qword [esp] */
    if (n->op == OP_DIV_ASSIGN) {
        cg_gen_expr(g, n->rhs);
        cx_real_div_on_st(g, n->rhs ? n->rhs->type : NULL);
    } else {
        cg_cx_to_scalar(g, n->rhs, g->cc->ty_double);
        switch (n->op) {
        case OP_ADD_ASSIGN: fp_fadd_qword_esp(g, 0); break;
        case OP_SUB_ASSIGN: fp_fsubr_qword_esp(g, 0); break;
        case OP_MUL_ASSIGN: fp_fmul_qword_esp(g, 0); break;
        default:
            cg_err(g, n, "unsupported complex _BitInt compound assignment");
            break;
        }
    }
    emit8(g, 0x83); emit8(g, 0xC4); emit8(g, 0x08); /* add esp, 8 */
    cg_bi_store_fp_to_ptr(g, lt);
    emit8(g, 0x83); emit8(g, 0xC4); emit8(g, 0x04); /* drop destination */
}

void cg_cx_gen_bf_assign(CgGen *g, Node *n)
{
    Member *m = n->lhs->member;
    Type *lt = m->type;

    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);
        cg_cx_to_scalar(g, n->rhs, lt);
        cg_bf_extend_value(g, m);
        emit8(g, 0x59);             /* pop ecx (unit address) */
        cg_bf_store_unit(g, m);
        return;
    }

    /* Compound: keep the unit address on the stack, read the old member
     * value through the bit-field unit, compute in double, store back. */
    cg_gen_addr(g, n->lhs);
    emit_push_eax(g);
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                 /* mov eax, [esp] */
    cg_bf_read_unit(g, m);
    fp_int_to_fp(g, lt);
    fp_sub_esp(g, 8);
    fp_fstp_qword_esp(g, 0);
    if (n->op == OP_DIV_ASSIGN) {
        cg_gen_expr(g, n->rhs);
        cx_real_div_on_st(g, n->rhs ? n->rhs->type : NULL);
    } else {
        cg_cx_to_scalar(g, n->rhs, g->cc->ty_double);
        switch (n->op) {
        case OP_ADD_ASSIGN: fp_fadd_qword_esp(g, 0); break;
        case OP_SUB_ASSIGN: fp_fsubr_qword_esp(g, 0); break;
        case OP_MUL_ASSIGN: fp_fmul_qword_esp(g, 0); break;
        default:
            cg_err(g, n, "unsupported complex bit-field compound assignment");
            break;
        }
    }
    fp_add_esp(g, 8);
    cg_fp_convert(g, lt, g->cc->ty_double);
    cg_bitint_norm(g, lt);
    cg_bf_extend_value(g, m);
    emit8(g, 0x8B);
    emit8(g, 0x0C);
    emit8(g, 0x24);                 /* mov ecx, [esp] (unit address) */
    emit8(g, 0x83);
    emit8(g, 0xC4);
    emit8(g, 0x04);                 /* add esp, 4 */
    cg_bf_store_unit(g, m);
}

void cg_cx_gen_expr(CgGen *g, Node *n)
{
    if (!n) {
        emit_xor_eax_eax(g);
        return;
    }
    switch (n->kind) {
    case ND_VAR:
    case ND_MEMBER:
    case ND_INDEX:
    case ND_COMPOUND:
        cg_gen_addr(g, n);
        return;

    case ND_UN:
        if (n->op == OP_DEREF) {
            cg_gen_addr(g, n);
            return;
        }
        cx_gen_un(g, n);
        return;

    case ND_BIN:
        if (n->op == OP_ADD || n->op == OP_SUB ||
            n->op == OP_MUL || n->op == OP_DIV) {
            cx_gen_bin(g, n);
            return;
        }
        cg_err(g, n, "unsupported complex binary expression");
        emit_xor_eax_eax(g);
        return;

    case ND_ASSIGN:
        cg_gen_assign_unified(g, n);
        return;

    case ND_COND:
        cx_gen_cond(g, n);
        return;

    case ND_COMMA:
        cg_gen_expr(g, n->lhs);
        if (n->lhs && n->lhs->type && cg_fp_type(n->lhs->type))
            cg_fp_discard(g, n->lhs->type);
        cg_gen_expr(g, n->rhs);
        return;

    case ND_CALL:
        cg_gen_call(g, n);
        return;

    case ND_CAST:
        cx_gen_cast(g, n);
        return;

    case ND_COMPLEX:
        cx_gen_builtin(g, n);
        return;

    default:
        cg_err(g, n, "unsupported complex expression node");
        emit_xor_eax_eax(g);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Cleanup                                                             */
/* ------------------------------------------------------------------ */

void cg_fp_cleanup(CgGen *g)
{
    while (g->fp_consts) {
        CgFpConst *next = g->fp_consts->next;
        free(g->fp_consts);
        g->fp_consts = next;
    }
}
