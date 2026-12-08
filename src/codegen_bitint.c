/* MiniCC direct i386 code generator - wide `_BitInt(N)` values (Milestone M10c).
 *
 * 100% original MIT code.  Widths above 64 bits are address-valued exactly
 * like aggregates: evaluating an expression leaves the address of a stack
 * temporary in EAX, arguments are copied onto the cdecl stack, and returns
 * use the hidden sret pointer at [ebp+8].  All arithmetic is delegated to the
 * MIT runtime helpers exported by c/minicc/rt/rt_bitint.c.
 */
#include "minicc.h"
#include "codegen_x86.h"
#include "codegen_internal.h"

/* ------------------------------------------------------------------ */
/* Small encoders (the shared ones live in codegen_x86.c)              */
/* ------------------------------------------------------------------ */

static void b_push_imm(CgGen *g, unsigned int v)
{
    emit8(g, 0x68);
    emit32(g, v);
}

static void b_add_esp(CgGen *g, int n)
{
    emit8(g, 0x81);
    emit8(g, 0xC4);
    emit32(g, (unsigned int)n);
}

static void b_sub_esp(CgGen *g, int n)
{
    emit8(g, 0x81);
    emit8(g, 0xEC);
    emit32(g, (unsigned int)n);
}

/* mov dword [ebp+disp32], imm32 */
static void b_mov_ebp_imm(CgGen *g, int disp, unsigned int v)
{
    emit8(g, 0xC7);
    emit8(g, 0x85);
    emit32(g, (unsigned int)disp);
    emit32(g, v);
}

/* mov edx, [eax+disp32] */
static void b_load_edx(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x90);
    emit32(g, (unsigned int)disp);
}

/* mov [ecx+disp32], edx */
static void b_store_edx_ecx(CgGen *g, int disp)
{
    emit8(g, 0x89);
    emit8(g, 0x91);
    emit32(g, (unsigned int)disp);
}

/* mov [ebp+disp32], edx */
static void b_store_edx_ebp(CgGen *g, int disp)
{
    emit8(g, 0x89);
    emit8(g, 0x95);
    emit32(g, (unsigned int)disp);
}

/* push dword [esp+disp8] */
static void b_push_esp(CgGen *g, int disp)
{
    emit8(g, 0xFF);
    emit8(g, 0x74);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void b_push_ecx(CgGen *g)
{
    emit8(g, 0x51);
}

static void b_push_frame(CgGen *g, int off)
{
    emit_lea_eax_ebp(g, off);
    emit_push_eax(g);
}

static void b_call_rt(CgGen *g, const char *name, Node *n)
{
    if (!g->out->obj_mode && !rt_find_export(name)) {
        cg_err(g, n, "missing _BitInt runtime helper '%s'", name);
        return;
    }
    cg_emit_call_name(g, name, n);
}

static int bi_words(Type *t)
{
    int n;
    if (!t)
        return 1;
    n = (t->size + 3) / 4;
    if (n < 1)
        n = 1;
    if (n > CC_BITINT_MAXWORDS)
        n = CC_BITINT_MAXWORDS;
    return n;
}

static int bi_same_type(Type *a, Type *b)
{
    if (!a || !b || a->kind != TY_BITINT || b->kind != TY_BITINT)
        return 0;
    return a->bitint_width == b->bitint_width &&
           (a->is_unsigned ? 1 : 0) == (b->is_unsigned ? 1 : 0);
}

/* Copy `nw` words from [eax] to [ecx]. */
static void b_copy_words(CgGen *g, int nw)
{
    int i;
    for (i = 0; i < nw; i++) {
        b_load_edx(g, i * 4);
        b_store_edx_ecx(g, i * 4);
    }
}

/* ------------------------------------------------------------------ */
/* Conversions                                                         */
/* ------------------------------------------------------------------ */

/* Convert a wide expression to a narrow scalar result in EAX/EDX. */
static void bi_ecx_to_fp(CgGen *g, Type *src, Type *target)
{
    int nw = bi_words(src);
    int i;

    if (src->is_unsigned) {
        emit8(g, 0x6A);
        emit8(g, 0x00);                 /* push 0 (high dword) */
        emit8(g, 0xFF);
        emit8(g, 0xB1);
        emit32(g, (unsigned int)((nw - 1) * 4)); /* push [ecx+disp] */
        emit8(g, 0xDF);
        emit8(g, 0x2C);
        emit8(g, 0x24);                 /* fild qword [esp] */
        b_add_esp(g, 8);
    } else {
        emit8(g, 0xFF);
        emit8(g, 0xB1);
        emit32(g, (unsigned int)((nw - 1) * 4)); /* push dword [ecx+disp] */
        emit8(g, 0xDB);
        emit8(g, 0x04);
        emit8(g, 0x24);                 /* fild dword [esp] (signed) */
        b_add_esp(g, 4);
    }
    for (i = nw - 2; i >= 0; i--) {
        emit8(g, 0x6A);
        emit8(g, 0x20);                 /* push 32 */
        emit8(g, 0xDB);
        emit8(g, 0x04);
        emit8(g, 0x24);                 /* fild dword [esp] */
        b_add_esp(g, 4);
        emit8(g, 0xD9);
        emit8(g, 0xC9);                 /* fxch st(1) */
        emit8(g, 0xD9);
        emit8(g, 0xFD);                 /* fscale (acc *= 2^32) */
        emit8(g, 0xDD);
        emit8(g, 0xD9);                 /* fstp st(1) */
        emit8(g, 0x6A);
        emit8(g, 0x00);                 /* push 0 (high dword) */
        emit8(g, 0xFF);
        emit8(g, 0xB1);
        emit32(g, (unsigned int)(i * 4)); /* push [ecx+disp] */
        emit8(g, 0xDF);
        emit8(g, 0x2C);
        emit8(g, 0x24);                 /* fild qword [esp] */
        b_add_esp(g, 8);
        emit8(g, 0xDE);
        emit8(g, 0xC1);                 /* faddp st(1), st */
    }
    if (target->kind == TY_FLOAT) {
        b_sub_esp(g, 8);
        emit8(g, 0xD9);
        emit8(g, 0x1C);
        emit8(g, 0x24);                 /* fstp dword [esp] */
        emit8(g, 0xD9);
        emit8(g, 0x04);
        emit8(g, 0x24);                 /* fld dword [esp] */
        b_add_esp(g, 8);
    } else if (target->kind == TY_DOUBLE) {
        b_sub_esp(g, 8);
        emit8(g, 0xDD);
        emit8(g, 0x1C);
        emit8(g, 0x24);                 /* fstp qword [esp] */
        emit8(g, 0xDD);
        emit8(g, 0x04);
        emit8(g, 0x24);                 /* fld qword [esp] */
        b_add_esp(g, 8);
    }
}

static void bi_ecx_to_scalar(CgGen *g, Type *src, Type *target)
{
    if (!target || !src)
        return;
    if (target->kind == TY_BOOL) {
        b_push_imm(g, src->bitint_width);
        emit8(g, 0x51);                 /* push ecx (source address) */
        b_call_rt(g, "__bi_is_zero", NULL);
        b_add_esp(g, 8);
        emit8(g, 0x85);
        emit8(g, 0xC0);                 /* test eax, eax */
        emit8(g, 0x0F);
        emit8(g, 0x94);
        emit8(g, 0xC0);                 /* sete al (is_zero == 0) */
        emit8(g, 0x0F);
        emit8(g, 0xB6);
        emit8(g, 0xC0);                 /* movzx eax, al */
        return;
    }

    if (cg_fp_type(target) && src->bitint_width > 64) {
        bi_ecx_to_fp(g, src, target);
        return;
    }

    if (cg_fp_type(target) && src->bitint_width <= 32) {
        /* Only EAX is meaningful for widths that fit in one limb. */
        emit8(g, 0x8B);
        emit8(g, 0x01);                 /* mov eax, [ecx] */
        if (!src->is_unsigned) {
            emit8(g, 0xC1);
            emit8(g, 0xE0);
            emit8(g, (unsigned int)(32 - src->bitint_width)); /* shl eax */
            emit8(g, 0xC1);
            emit8(g, 0xF8);
            emit8(g, (unsigned int)(32 - src->bitint_width)); /* sar eax */
        }
        cg_convert_to(g, target, src->is_unsigned ? g->cc->ty_uint
                                                  : g->cc->ty_int);
        return;
    }

    emit8(g, 0x8B);
    emit8(g, 0x01);                     /* mov eax, [ecx] */
    emit8(g, 0x8B);
    emit8(g, 0x51);
    emit8(g, 0x04);                     /* mov edx, [ecx+4] */
    if (cg_fp_type(target) && src->is_unsigned)
        cg_convert_to(g, target, g->cc->ty_ullong);
    else
        cg_convert_to(g, target, g->cc->ty_llong);
}

void cg_bi_to_scalar(CgGen *g, Node *n, Type *target)
{
    if (!target)
        return;
    if (!n || !n->type || !cc_bitint_wide(n->type)) {
        cg_gen_expr(g, n);
        cg_convert_to(g, target, n ? n->type : NULL);
        return;
    }
    cg_bi_gen_expr(g, n);               /* address in EAX */
    emit8(g, 0x89);
    emit8(g, 0xC1);                     /* mov ecx, eax */
    bi_ecx_to_scalar(g, n->type, target);
}

void cg_bi_load_addr_to_scalar(CgGen *g, Type *src, Type *target)
{
    emit8(g, 0x89);
    emit8(g, 0xC1);                     /* mov ecx, eax (address) */
    bi_ecx_to_scalar(g, src, target);
}

/* [esp] = destination pointer, EAX/EDX = source scalar value.  Convert the
 * value to `target` and store it; returns the destination address in EAX.
 * The caller owns the [esp] slot and must add esp,4 afterwards. */
void cg_bi_store_int_to_ptr(CgGen *g, Type *src, Type *target)
{
    if (!src || !target)
        return;
    b_push_imm(g, (src->is_unsigned || src->kind == TY_BOOL ||
                   src->kind == TY_PTR) ? 1 : 0);
    emit8(g, 0x52);                     /* push edx (source hi) */
    emit8(g, 0x50);                     /* push eax (source lo) */
    b_push_imm(g, target->is_unsigned ? 1 : 0);
    b_push_imm(g, target->bitint_width);
    emit8(g, 0xFF);
    emit8(g, 0x74);
    emit8(g, 0x24);
    emit8(g, 20);                       /* push dword [esp+20] (dest) */
    b_call_rt(g, "__bi_from_i64", NULL);
    b_add_esp(g, 24);
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                     /* mov eax, [esp] (dest) */
}

void cg_bi_load_addr_to_fp(CgGen *g, Type *src, Type *target)
{
    emit8(g, 0x89);
    emit8(g, 0xC1);                     /* mov ecx, eax (address) */
    bi_ecx_to_fp(g, src, target);
}

void cg_bi_store_fp_to_ptr(CgGen *g, Type *target)
{
    /* [esp] = destination; ST(0) = value */
    b_sub_esp(g, 8);
    emit8(g, 0xDD);
    emit8(g, 0x1C);
    emit8(g, 0x24);                     /* fstp qword [esp] -> lo, hi */
    b_push_imm(g, target->is_unsigned ? 1 : 0);
    b_push_imm(g, target->bitint_width);
    b_push_esp(g, 16);                  /* destination pointer */
    b_call_rt(g, "__bi_from_f64", NULL);
    b_add_esp(g, 20);
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                     /* mov eax, [esp] (destination) */
}

/* Store `n` converted to `target` through the destination pointer on the
 * stack.  Leaves the destination address in EAX. */
void cg_bi_eval_to_ptr(CgGen *g, Node *n, Type *target)
{
    if (!target)
        return;

    if (target->kind == TY_BITINT && target->bitint_width > 64) {
        if (n && n->type && bi_same_type(n->type, target)) {
            cg_bi_gen_expr(g, n);       /* source address in EAX */
            emit8(g, 0x8B);
            emit8(g, 0x0C);
            emit8(g, 0x24);             /* mov ecx, [esp] (destination) */
            b_copy_words(g, bi_words(target));
            emit8(g, 0x8B);
            emit8(g, 0x04);
            emit8(g, 0x24);             /* mov eax, [esp] */
            return;
        }
        if (n && n->type && cc_bitint_wide(n->type)) {
            cg_bi_gen_expr(g, n);       /* source address in EAX */
            /* __bi_from_bi(d, dbits, duns, s, sbits, suns) */
            b_push_imm(g, n->type->is_unsigned ? 1 : 0);
            b_push_imm(g, n->type->bitint_width);
            emit_push_eax(g);
            b_push_imm(g, target->is_unsigned ? 1 : 0);
            b_push_imm(g, target->bitint_width);
            b_push_esp(g, 20);
            b_call_rt(g, "__bi_from_bi", n);
            b_add_esp(g, 24);
            emit8(g, 0x8B);
            emit8(g, 0x04);
            emit8(g, 0x24);             /* mov eax, [esp] */
            return;
        }
        if (n && n->type && (cg_fp_type(n->type) || cg_cx_type(n->type))) {
            if (cg_cx_type(n->type)) {
                cg_gen_expr(g, n);      /* address of {re, im} in EAX */
                if (n->type->kind == TY_CFLOAT) {
                    emit8(g, 0xD9);
                    emit8(g, 0x00);     /* fld dword [eax] */
                } else {
                    emit8(g, 0xDD);
                    emit8(g, 0x00);     /* fld qword [eax] */
                }
            } else {
                cg_gen_expr(g, n);      /* float/double in ST(0) */
            }
            /* __bi_from_f64(d, bits, uns, lo, hi) */
            b_sub_esp(g, 8);
            emit8(g, 0xDD);
            emit8(g, 0x1C);
            emit8(g, 0x24);             /* fstp qword [esp] -> lo, hi */
            b_push_imm(g, target->is_unsigned ? 1 : 0);
            b_push_imm(g, target->bitint_width);
            b_push_esp(g, 16);          /* d = saved destination ptr */
            b_call_rt(g, "__bi_from_f64", n);
            b_add_esp(g, 20);
            emit8(g, 0x8B);
            emit8(g, 0x04);
            emit8(g, 0x24);             /* mov eax, [esp] */
            return;
        }
        /* Narrow source: materialize it in EDX:EAX first. */
        cg_i64_eval_any(g, n);
        b_push_imm(g, n && n->type && (n->type->is_unsigned ||
                                       n->type->kind == TY_PTR ||
                                       n->type->kind == TY_BOOL) ? 1 : 0);
        emit8(g, 0x52);                 /* push edx (high) */
        emit8(g, 0x50);                 /* push eax (low) */
        b_push_imm(g, target->is_unsigned ? 1 : 0);
        b_push_imm(g, target->bitint_width);
        b_push_esp(g, 20);
        b_call_rt(g, "__bi_from_i64", n);
        b_add_esp(g, 24);
        emit8(g, 0x8B);
        emit8(g, 0x04);
        emit8(g, 0x24);                 /* mov eax, [esp] */
        return;
    }

    if (target->kind == TY_BOOL) {
        if (n && n->type && cc_bitint_wide(n->type)) {
            cg_bi_to_scalar(g, n, target);
        } else {
            cg_gen_expr(g, n);
            cg_convert_to(g, target, n ? n->type : NULL);
        }
        emit8(g, 0x8B);
        emit8(g, 0x0C);
        emit8(g, 0x24);                 /* mov ecx, [esp] */
        cg_store_ecx(g, target);
        emit8(g, 0x8B);
        emit8(g, 0x04);
        emit8(g, 0x24);
        return;
    }

    if (n && n->type && cc_bitint_wide(n->type)) {
        cg_bi_to_scalar(g, n, target);
    } else {
        cg_gen_expr(g, n);
        cg_convert_to(g, target, n ? n->type : NULL);
    }
    emit8(g, 0x8B);
    emit8(g, 0x0C);
    emit8(g, 0x24);                     /* mov ecx, [esp] */
    cg_store_ecx(g, target);
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                     /* mov eax, [esp] */
}

void cg_bi_gen_cast(CgGen *g, Node *n)
{
    Type *t;

    if (!n)
        return;
    t = n->cast_ty ? n->cast_ty : n->type;
    if (!t) {
        emit_xor_eax_eax(g);
        return;
    }
    if (cc_bitint_wide(t)) {
        if (n->bi_off == 0) {
            cg_err(g, n, "internal error: wide cast without a temporary");
            emit_xor_eax_eax(g);
            return;
        }
        b_push_frame(g, n->bi_off);
        cg_bi_eval_to_ptr(g, n->lhs, t);
        b_add_esp(g, 4);
        return;
    }
    cg_bi_to_scalar(g, n->lhs, t);
}

/* ------------------------------------------------------------------ */
/* Arguments                                                           */
/* ------------------------------------------------------------------ */

void cg_bi_push_arg(CgGen *g, Node *arg, Type *ty)
{
    int padded = cc_align_up(ty ? ty->size : 0, 4);

    if (padded <= 0)
        padded = 4;
    b_sub_esp(g, padded);
    emit8(g, 0x89);
    emit8(g, 0xE0);                     /* mov eax, esp */
    emit_push_eax(g);
    cg_bi_eval_to_ptr(g, arg, ty);
    b_add_esp(g, 4);
}

/* ------------------------------------------------------------------ */
/* Truthiness and comparisons                                          */
/* ------------------------------------------------------------------ */

void cg_bi_test_truth(CgGen *g, Type *t)
{
    b_push_imm(g, t ? t->bitint_width : 64);
    emit_push_eax(g);                   /* value address */
    b_call_rt(g, "__bi_is_zero", NULL);
    b_add_esp(g, 8);
    emit8(g, 0x83);
    emit8(g, 0xF0);
    emit8(g, 0x01);                     /* xor eax, 1 */
    emit8(g, 0x85);
    emit8(g, 0xC0);                     /* test eax, eax */
}

void cg_bi_gen_compare(CgGen *g, Node *n)
{
    Type *ot;
    int uns;
    int true_lab;
    int end_lab;

    if (!n || !n->lhs || !n->rhs)
        return;
    ot = n->cast_ty ? n->cast_ty : n->lhs->type;
    uns = (ot && ot->is_unsigned) ? 1 : 0;
    cg_bi_gen_expr(g, n->lhs);
    emit_push_eax(g);
    cg_bi_gen_expr(g, n->rhs);          /* b in EAX */
    emit8(g, 0x89);
    emit8(g, 0xC1);                     /* mov ecx, eax */
    emit_pop_eax(g);                    /* a in EAX */
    b_push_imm(g, uns);
    b_push_imm(g, ot ? ot->bitint_width : 64);
    b_push_ecx(g);
    emit_push_eax(g);
    b_call_rt(g, "__bi_cmp", n);
    b_add_esp(g, 16);
    emit8(g, 0x85);
    emit8(g, 0xC0);                     /* test eax, eax */

    true_lab = cg_new_label(g);
    end_lab = cg_new_label(g);
    switch (n->op) {
    case OP_EQ:
        emit_jcc_label(g, 0x4, true_lab);       /* je */
        break;
    case OP_NE:
        emit_jcc_label(g, 0x5, true_lab);       /* jne */
        break;
    case OP_LT:
        emit_jcc_label(g, 0xC, true_lab);       /* jl */
        break;
    case OP_LE:
        emit_jcc_label(g, 0xE, true_lab);       /* jle */
        break;
    case OP_GT:
        emit_jcc_label(g, 0xF, true_lab);       /* jg */
        break;
    default:
        emit_jcc_label(g, 0xD, true_lab);       /* jge */
        break;
    }
    emit_xor_eax_eax(g);
    emit_jmp_label(g, end_lab);
    cg_place_label(g, true_lab);
    emit_mov_eax_imm(g, 1);
    cg_place_label(g, end_lab);
}

/* ------------------------------------------------------------------ */
/* Assignment, compound assignment and ++/--                            */
/* ------------------------------------------------------------------ */

static void bi_one_temp(CgGen *g, int off, int nw)
{
    int i;
    for (i = 0; i < nw; i++)
        b_mov_ebp_imm(g, off + i * 4, i == 0 ? 1u : 0u);
}

/* Save the lhs address in EAX for a single-evaluation compound assignment:
 * into the EBP-relative destination slot when the parser allocated one,
 * otherwise on the stack (released again by bi_dst_eax). */
static void bi_save_dst(CgGen *g, Node *n)
{
    if (n->assign_off)
        emit_mov_ebp_disp_eax(g, n->assign_off);
    else
        emit_push_eax(g);
}

/* Load the saved lhs address into ECX.  `depth` is the number of 4-byte
 * slots pushed above a stack-saved address (ignored for EBP slots). */
static void bi_dst_ecx(CgGen *g, Node *n, int depth)
{
    if (n->assign_off) {
        emit8(g, 0x8B);
        emit8(g, 0x8D);
        emit32(g, (unsigned int)n->assign_off); /* mov ecx, [ebp+disp32] */
    } else {
        emit8(g, 0x8B);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, (unsigned int)depth);  /* mov ecx, [esp+depth] */
    }
}

/* Load the saved lhs address into EAX without releasing a stack slot. */
static void bi_dst_eax_peek(CgGen *g, Node *n)
{
    if (n->assign_off) {
        emit_mov_eax_ebp_disp(g, n->assign_off);
    } else {
        emit8(g, 0x8B);
        emit8(g, 0x44);
        emit8(g, 0x24);
        emit8(g, 0x00);                 /* mov eax, [esp] */
    }
}

/* Leave the saved lhs address in EAX and release a stack slot if used. */
static void bi_dst_eax(CgGen *g, Node *n)
{
    bi_dst_eax_peek(g, n);
    if (!n->assign_off)
        b_add_esp(g, 4);
}

void bi_gen_assign(CgGen *g, Node *n)
{
    Type *lt = n->lhs->type;

    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);
        cg_bi_eval_to_ptr(g, n->rhs, lt);
        b_add_esp(g, 4);
        return;
    }

    if (n->rhs && n->rhs->type && cg_cx_type(n->rhs->type)) {
        cg_cx_gen_bi_assign(g, n);
        return;
    }

    if (n->op == OP_SHL_ASSIGN || n->op == OP_SHR_ASSIGN) {
        cg_gen_expr(g, n->rhs);
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
            emit8(g, 0x8B);
            emit8(g, 0x00);             /* mov eax, [eax] */
        }
        emit_push_eax(g);               /* count */
        cg_gen_addr(g, n->lhs);         /* EAX = address (once) */
        bi_save_dst(g, n);
        b_push_imm(g, lt->is_unsigned ? 1 : 0);
        b_push_imm(g, lt->bitint_width);
        if (n->assign_off) {
            b_push_esp(g, 8);           /* shift count */
            bi_dst_ecx(g, n, 0);
            b_push_ecx(g);              /* a */
            b_push_ecx(g);              /* d */
        } else {
            b_push_esp(g, 12);          /* shift count */
            b_push_esp(g, 12);          /* a */
            b_push_esp(g, 16);          /* d */
        }
        b_call_rt(g, n->op == OP_SHL_ASSIGN ? "__bi_shl" : "__bi_shr", n);
        if (n->assign_off) {
            b_add_esp(g, 24);           /* 5 args (20) + count (4) */
            emit_mov_eax_ebp_disp(g, n->assign_off);
        } else {
            b_add_esp(g, 20);           /* 5 args (20); [esp] = saved address */
            emit8(g, 0x8B);
            emit8(g, 0x44);
            emit8(g, 0x24);
            emit8(g, 0x00);             /* mov eax, [esp] (saved address) */
            b_add_esp(g, 8);            /* saved address + count */
        }
        return;
    }

    if (n->rhs && n->rhs->type && cg_fp_type(n->rhs->type)) {
        /* Wide _BitInt LHS with floating-point RHS: compute in the RHS float
         * or double type and convert back via __bi_from_f64 (ISO C 6.5.16.2). */
        int is_f32 = (n->rhs->type->kind == TY_FLOAT);
        Type *ft = is_f32 ? g->cc->ty_float : g->cc->ty_double;
        cg_gen_addr(g, n->lhs);         /* EAX = lhs address (once) */
        bi_save_dst(g, n);
        emit8(g, 0x89);
        emit8(g, 0xC1);                 /* mov ecx, eax */
        bi_ecx_to_fp(g, lt, ft);
        b_sub_esp(g, 8);
        if (is_f32) {
            emit8(g, 0xD9); emit8(g, 0x1C); emit8(g, 0x24); /* fstp dword [esp] */
        } else {
            emit8(g, 0xDD); emit8(g, 0x1C); emit8(g, 0x24); /* fstp qword [esp] */
        }
        cg_gen_expr(g, n->rhs);
        cg_fp_convert(g, ft, n->rhs->type);
        emit8(g, is_f32 ? 0xD8 : 0xDC);
        if (n->op == OP_ADD_ASSIGN)      emit8(g, 0x04); /* fadd [esp] */
        else if (n->op == OP_SUB_ASSIGN) emit8(g, 0x2C); /* fsubr [esp] */
        else if (n->op == OP_MUL_ASSIGN) emit8(g, 0x0C); /* fmul [esp] */
        else                             emit8(g, 0x3C); /* fdivr [esp] */
        emit8(g, 0x24);
        if (is_f32) {
            emit8(g, 0xD9); emit8(g, 0x1C); emit8(g, 0x24); /* fstp dword [esp] */
            emit8(g, 0xD9); emit8(g, 0x04); emit8(g, 0x24); /* fld dword [esp] */
        }
        emit8(g, 0xDD);
        emit8(g, 0x1C);
        emit8(g, 0x24);                 /* fstp qword [esp] -> lo, hi */
        b_push_imm(g, lt->is_unsigned ? 1 : 0);
        b_push_imm(g, lt->bitint_width);
        if (n->assign_off) {
            bi_dst_ecx(g, n, 0);
            b_push_ecx(g);
        } else {
            b_push_esp(g, 16);
        }
        b_call_rt(g, "__bi_from_f64", n);
        b_add_esp(g, 20);
        bi_dst_eax(g, n);
        return;
    }

    /* Convert the right operand into bi_tmp1. */
    b_push_frame(g, n->bi_tmp1);
    cg_bi_eval_to_ptr(g, n->rhs, lt);
    b_add_esp(g, 4);
    cg_gen_addr(g, n->lhs);             /* EAX = lhs address (once) */
    bi_save_dst(g, n);

    if (n->op == OP_DIV_ASSIGN || n->op == OP_MOD_ASSIGN) {
        b_push_imm(g, lt->is_unsigned ? 1 : 0);
        b_push_imm(g, lt->bitint_width);
        b_push_frame(g, n->bi_tmp1);    /* b */
        if (n->assign_off) {
            bi_dst_ecx(g, n, 0);
            b_push_ecx(g);              /* a = lhs */
            if (n->op == OP_DIV_ASSIGN) {
                emit8(g, 0x6A);
                emit8(g, 0x00);         /* push 0 (remainder) */
                b_push_ecx(g);          /* q = lhs */
            } else {
                b_push_ecx(g);          /* r = lhs */
                emit8(g, 0x6A);
                emit8(g, 0x00);         /* push 0 (quotient) */
            }
        } else {
            b_push_esp(g, 12);          /* a = saved lhs address */
            if (n->op == OP_DIV_ASSIGN) {
                emit8(g, 0x6A);
                emit8(g, 0x00);         /* push 0 (remainder) */
                b_push_esp(g, 20);      /* q = saved lhs address */
            } else {
                b_push_esp(g, 16);      /* r = saved lhs address */
                emit8(g, 0x6A);
                emit8(g, 0x00);         /* push 0 (quotient) */
            }
        }
        b_call_rt(g, "__bi_divmod", n);
        b_add_esp(g, 24);
        bi_dst_eax(g, n);
        return;
    }

    {
        const char *name;
        switch (n->op) {
        case OP_ADD_ASSIGN: name = "__bi_add"; break;
        case OP_SUB_ASSIGN: name = "__bi_sub"; break;
        case OP_MUL_ASSIGN: name = "__bi_mul"; break;
        case OP_AND_ASSIGN: name = "__bi_and"; break;
        case OP_OR_ASSIGN:  name = "__bi_or";  break;
        case OP_XOR_ASSIGN: name = "__bi_xor"; break;
        default:
            cg_err(g, n, "unsupported _BitInt compound assignment");
            bi_dst_eax(g, n);
            return;
        }
        b_push_imm(g, lt->is_unsigned ? 1 : 0);
        b_push_imm(g, lt->bitint_width);
        b_push_frame(g, n->bi_tmp1);
        if (n->assign_off) {
            bi_dst_ecx(g, n, 0);
            b_push_ecx(g);              /* a */
            b_push_ecx(g);              /* d */
        } else {
            b_push_esp(g, 12);          /* a = saved lhs address */
            b_push_esp(g, 16);          /* d = saved lhs address */
        }
        b_call_rt(g, name, n);
        b_add_esp(g, 20);
    }
    bi_dst_eax(g, n);
}

/* ISO C23 6.5.16.2: `x /= w` / `x %= w` with a wide _BitInt(>64) right
 * operand must perform the operation in the usual-arithmetic common type and
 * only then convert back to the narrow LHS type.  Truncating the divisor to
 * the LHS width first is wrong (e.g. 2^40 becomes 0, and an unsigned divisor
 * that does not fit the signed LHS changes the quotient). */
void cg_bi_gen_narrow_assign(CgGen *g, Node *n)
{
    Type *lt = n->lhs ? n->lhs->type : NULL;
    Type *ct = n->cast_ty;
    int is_div = (n->op == OP_DIV_ASSIGN);

    if (!lt || !ct || ct->kind != TY_BITINT || ct->bitint_width <= 64 ||
        n->bi_tmp1 == 0 || n->bi_tmp2 == 0) {
        cg_err(g, n,
               "internal error: missing wide temporary for compound assignment");
        emit_xor_eax_eax(g);
        return;
    }

    /* Evaluate the lvalue exactly once and keep its address on the stack. */
    cg_gen_addr(g, n->lhs);
    emit_push_eax(g);                   /* [esp] = destination address */
    emit_mov_ecx_eax(g);
    cg_load_ecx(g, lt);                 /* old LHS in EDX:EAX (or EAX) */
    if (!cg_i64_type(lt)) {
        if (lt->is_unsigned || lt->kind == TY_BOOL || lt->kind == TY_PTR)
            emit8(g, 0x31), emit8(g, 0xD2); /* xor edx, edx */
        else
            emit8(g, 0x99);             /* cdq */
    }

    /* tmp1 = (common type)lhs */
    b_push_imm(g, (lt->is_unsigned || lt->kind == TY_BOOL ||
                   lt->kind == TY_PTR) ? 1 : 0);
    emit8(g, 0x52);                     /* push edx */
    emit8(g, 0x50);                     /* push eax */
    b_push_imm(g, ct->is_unsigned ? 1 : 0);
    b_push_imm(g, ct->bitint_width);
    emit_lea_eax_ebp(g, n->bi_tmp1);
    emit_push_eax(g);
    b_call_rt(g, "__bi_from_i64", n);
    b_add_esp(g, 24);

    /* tmp2 = (common type)rhs */
    emit_lea_eax_ebp(g, n->bi_tmp2);
    emit_push_eax(g);
    cg_bi_eval_to_ptr(g, n->rhs, ct);
    b_add_esp(g, 4);

    /* __bi_divmod(q, r, a, b, bits, uns).  Outputs may alias the inputs; the
     * runtime copies a and b before writing the results. */
    b_push_imm(g, ct->is_unsigned ? 1 : 0);
    b_push_imm(g, ct->bitint_width);
    b_push_frame(g, n->bi_tmp2);        /* b */
    b_push_frame(g, n->bi_tmp1);        /* a */
    if (is_div) {
        emit8(g, 0x6A);
        emit8(g, 0x00);                 /* push 0 (no remainder output) */
        b_push_frame(g, n->bi_tmp1);    /* q = tmp1 */
    } else {
        b_push_frame(g, n->bi_tmp2);    /* r = tmp2 */
        emit8(g, 0x6A);
        emit8(g, 0x00);                 /* push 0 (no quotient output) */
    }
    b_call_rt(g, "__bi_divmod", n);
    b_add_esp(g, 24);

    /* The low bits are the correct truncation to the LHS type. */
    emit8(g, 0x8B);
    emit8(g, 0x0C);
    emit8(g, 0x24);                     /* mov ecx, [esp] (destination) */
    emit_lea_eax_ebp(g, is_div ? n->bi_tmp1 : n->bi_tmp2);
    cg_load(g, lt);
    cg_convert_to(g, lt, lt);           /* normalizes _Bool / narrow _BitInt */
    cg_store_ecx(g, lt);
    b_add_esp(g, 4);                    /* drop destination address */
}

/* Bit-field lvalues cannot go through cg_bi_gen_narrow_assign because they
 * have no plain object address.  Read the storage unit through the bit-field
 * helpers, divide in the wide common type, then store the low bits back. */
void cg_bi_gen_bf_narrow_assign(CgGen *g, Node *n)
{
    Member *m = n->lhs ? n->lhs->member : NULL;
    Type *ct = n->cast_ty;
    int ub;
    int src_uns;
    int is_div = (n->op == OP_DIV_ASSIGN);

    if (!m || !ct || ct->kind != TY_BITINT || ct->bitint_width <= 64 ||
        n->bi_tmp1 == 0 || n->bi_tmp2 == 0) {
        cg_err(g, n,
               "internal error: missing wide temporary for bit-field assignment");
        emit_xor_eax_eax(g);
        return;
    }
    ub = m->bf_unit_size;
    if (ub < 1)
        ub = 1;
    if (ub > 8)
        ub = 8;
    src_uns = (m->type && (m->type->is_unsigned ||
                           m->type->kind == TY_BOOL)) ? 1 : 0;

    cg_gen_addr(g, n->lhs);             /* unit base address */
    emit_push_eax(g);                   /* [esp] = unit address */
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                     /* mov eax, [esp] */
    cg_bf_read_unit(g, m);              /* old value in EAX or EDX:EAX */
    if (ub <= 4) {
        if (src_uns)
            emit8(g, 0x31), emit8(g, 0xD2); /* xor edx, edx */
        else
            emit8(g, 0x99);             /* cdq */
    }

    /* tmp1 = (common type)old member value */
    b_push_imm(g, src_uns);
    emit8(g, 0x52);                     /* push edx */
    emit8(g, 0x50);                     /* push eax */
    b_push_imm(g, ct->is_unsigned ? 1 : 0);
    b_push_imm(g, ct->bitint_width);
    emit_lea_eax_ebp(g, n->bi_tmp1);
    emit_push_eax(g);
    b_call_rt(g, "__bi_from_i64", n);
    b_add_esp(g, 24);

    /* tmp2 = (common type)rhs */
    emit_lea_eax_ebp(g, n->bi_tmp2);
    emit_push_eax(g);
    cg_bi_eval_to_ptr(g, n->rhs, ct);
    b_add_esp(g, 4);

    b_push_imm(g, ct->is_unsigned ? 1 : 0);
    b_push_imm(g, ct->bitint_width);
    b_push_frame(g, n->bi_tmp2);        /* b */
    b_push_frame(g, n->bi_tmp1);        /* a */
    if (is_div) {
        emit8(g, 0x6A);
        emit8(g, 0x00);                 /* push 0 (no remainder output) */
        b_push_frame(g, n->bi_tmp1);    /* q = tmp1 */
    } else {
        b_push_frame(g, n->bi_tmp2);    /* r = tmp2 */
        emit8(g, 0x6A);
        emit8(g, 0x00);                 /* push 0 (no quotient output) */
    }
    b_call_rt(g, "__bi_divmod", n);
    b_add_esp(g, 24);

    emit8(g, 0x8B);
    emit8(g, 0x0C);
    emit8(g, 0x24);                     /* mov ecx, [esp] (unit address) */
    emit_lea_eax_ebp(g, is_div ? n->bi_tmp1 : n->bi_tmp2);
    if (ub > 4) {
        emit8(g, 0x8B);
        emit8(g, 0x50);
        emit8(g, 0x04);                 /* mov edx, [eax+4] */
    }
    emit8(g, 0x8B);
    emit8(g, 0x00);                     /* mov eax, [eax] */
    b_add_esp(g, 4);                    /* drop unit address */
    cg_bf_store_unit(g, m);             /* masks to bit width, leaves value */
}

static void bi_gen_incdec(CgGen *g, Node *n)
{
    Type *t = n->lhs->type;
    int nw = bi_words(t);
    int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);
    int dec = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC);

    bi_one_temp(g, n->bi_tmp1, nw);
    cg_gen_addr(g, n->lhs);             /* evaluated exactly once */
    bi_save_dst(g, n);
    if (post) {
        int i;
        bi_dst_eax_peek(g, n);          /* b_load_edx reads [eax+disp] */
        for (i = 0; i < nw; i++) {
            b_load_edx(g, i * 4);
            b_store_edx_ebp(g, n->bi_off + i * 4);
        }
    }
    b_push_imm(g, t->is_unsigned ? 1 : 0);
    b_push_imm(g, t->bitint_width);
    b_push_frame(g, n->bi_tmp1);
    if (n->assign_off) {
        bi_dst_ecx(g, n, 0);
        b_push_ecx(g);                  /* a */
        b_push_ecx(g);                  /* d */
    } else {
        b_push_esp(g, 12);              /* a = saved lhs address */
        b_push_esp(g, 16);              /* d = saved lhs address */
    }
    b_call_rt(g, dec ? "__bi_sub" : "__bi_add", n);
    b_add_esp(g, 20);

    if (post) {
        if (!n->assign_off)
            b_add_esp(g, 4);
        emit_lea_eax_ebp(g, n->bi_off);
    } else {
        bi_dst_eax(g, n);
    }
}

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

static void bi_gen_bin(CgGen *g, Node *n)
{
    Type *t = n->type;

    if (n->op == OP_SHL || n->op == OP_SHR) {
        b_push_frame(g, n->bi_tmp1);
        cg_bi_eval_to_ptr(g, n->lhs, t);
        b_add_esp(g, 4);
        cg_gen_expr(g, n->rhs);
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
            emit8(g, 0x8B);
            emit8(g, 0x00);             /* mov eax, [eax] */
        }
        emit_push_eax(g);               /* count */
        b_push_imm(g, t->is_unsigned ? 1 : 0);
        b_push_imm(g, t->bitint_width);
        b_push_esp(g, 8);
        b_push_frame(g, n->bi_tmp1);
        b_push_frame(g, n->bi_off);
        b_call_rt(g, n->op == OP_SHL ? "__bi_shl" : "__bi_shr", n);
        b_add_esp(g, 20);
        b_add_esp(g, 4);
        emit_lea_eax_ebp(g, n->bi_off);
        return;
    }

    b_push_frame(g, n->bi_tmp1);
    cg_bi_eval_to_ptr(g, n->lhs, t);
    b_add_esp(g, 4);
    b_push_frame(g, n->bi_tmp2);
    cg_bi_eval_to_ptr(g, n->rhs, t);
    b_add_esp(g, 4);

    if (n->op == OP_DIV || n->op == OP_MOD) {
        b_push_imm(g, t->is_unsigned ? 1 : 0);
        b_push_imm(g, t->bitint_width);
        b_push_frame(g, n->bi_tmp2);
        b_push_frame(g, n->bi_tmp1);
        if (n->op == OP_DIV) {
            emit8(g, 0x6A);
            emit8(g, 0x00);             /* remainder = NULL */
            b_push_frame(g, n->bi_off);
        } else {
            b_push_frame(g, n->bi_off); /* remainder */
            emit8(g, 0x6A);
            emit8(g, 0x00);             /* quotient = NULL */
        }
        b_call_rt(g, "__bi_divmod", n);
        b_add_esp(g, 24);
        emit_lea_eax_ebp(g, n->bi_off);
        return;
    }

    {
        const char *name;
        switch (n->op) {
        case OP_ADD: name = "__bi_add"; break;
        case OP_SUB: name = "__bi_sub"; break;
        case OP_MUL: name = "__bi_mul"; break;
        case OP_AND: name = "__bi_and"; break;
        case OP_OR:  name = "__bi_or";  break;
        case OP_XOR: name = "__bi_xor"; break;
        default:
            cg_err(g, n, "unsupported wide _BitInt binary operator");
            emit_xor_eax_eax(g);
            return;
        }
        b_push_imm(g, t->is_unsigned ? 1 : 0);
        b_push_imm(g, t->bitint_width);
        b_push_frame(g, n->bi_tmp2);
        b_push_frame(g, n->bi_tmp1);
        b_push_frame(g, n->bi_off);
        b_call_rt(g, name, n);
        b_add_esp(g, 20);
    }
    emit_lea_eax_ebp(g, n->bi_off);
}

void cg_bi_gen_expr(CgGen *g, Node *n)
{
    if (!n) {
        cg_err(g, NULL, "internal error: empty wide _BitInt expression");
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
        break;
    default:
        break;
    }
    switch (n->kind) {
    case ND_NUM: {
        int nw = bi_words(n->type);
        int i;
        for (i = 0; i < nw; i++) {
            unsigned int v = 0;
            if (n->is_big_lit) {
                v = n->big_words[i];
            } else if (i == 0) {
                v = (unsigned int)(n->uval ? n->uval : (uint64_t)n->ival);
            } else if (i == 1) {
                v = (unsigned int)((n->uval ? n->uval :
                                    (uint64_t)n->ival) >> 32);
            }
            b_mov_ebp_imm(g, n->bi_off + i * 4, v);
        }
        emit_lea_eax_ebp(g, n->bi_off);
        return;
    }
    case ND_UN: {
        Type *t = n->type;
        const char *name;
        if (n->op == OP_POS) {
            cg_bi_gen_expr(g, n->lhs);
            return;
        }
        if (n->op == OP_PRE_INC || n->op == OP_PRE_DEC ||
            n->op == OP_POST_INC || n->op == OP_POST_DEC) {
            bi_gen_incdec(g, n);
            return;
        }
        if (n->op == OP_NEG)
            name = "__bi_neg";
        else if (n->op == OP_BITNOT)
            name = "__bi_not";
        else {
            cg_err(g, n, "unsupported wide _BitInt unary operator");
            emit_xor_eax_eax(g);
            return;
        }
        b_push_frame(g, n->bi_tmp1);
        cg_bi_eval_to_ptr(g, n->lhs, t);
        b_add_esp(g, 4);
        b_push_imm(g, t->is_unsigned ? 1 : 0);
        b_push_imm(g, t->bitint_width);
        b_push_frame(g, n->bi_tmp1);
        b_push_frame(g, n->bi_off);
        b_call_rt(g, name, n);
        b_add_esp(g, 16);
        emit_lea_eax_ebp(g, n->bi_off);
        return;
    }
    case ND_BIN:
        if (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
            n->op == OP_LE || n->op == OP_GT || n->op == OP_GE) {
            cg_bi_gen_compare(g, n);
            return;
        }
        bi_gen_bin(g, n);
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
        b_push_frame(g, n->bi_off);
        cg_bi_eval_to_ptr(g, n->then, n->type);
        b_add_esp(g, 4);
        emit_jmp_label(g, end_lab);
        cg_place_label(g, else_lab);
        b_push_frame(g, n->bi_off);
        cg_bi_eval_to_ptr(g, n->els, n->type);
        b_add_esp(g, 4);
        cg_place_label(g, end_lab);
        emit_lea_eax_ebp(g, n->bi_off);
        return;
    }
    case ND_COMMA:
        cg_gen_expr(g, n->lhs);
        cg_fp_discard(g, n->lhs ? n->lhs->type : NULL);
        cg_bi_gen_expr(g, n->rhs);
        return;
    case ND_CALL:
        cg_gen_call(g, n);
        return;
    case ND_CAST:
        cg_bi_gen_cast(g, n);
        return;
    default:
        cg_err(g, n, "unsupported wide _BitInt expression node");
        emit_xor_eax_eax(g);
        return;
    }
}
