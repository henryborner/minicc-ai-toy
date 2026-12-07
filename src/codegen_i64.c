/* MiniCC direct i386 code generator - 64-bit integers (Milestone M6c).
 *
 * 100% original MIT code.  64-bit values live in the EDX:EAX pair following
 * the i386 System V convention (EAX = low 32 bits, EDX = high 32 bits).
 * Only EAX/ECX/EDX and the stack are used here; the callee-saved registers
 * EBX/ESI/EDI are never touched.  Division, modulo and variable shifts call
 * the existing MIT runtime helpers (__divdi3, __udivdi3, ...).
 */
#include "minicc.h"
#include "codegen_x86.h"
#include "codegen_internal.h"

/* ------------------------------------------------------------------ */
/* Small encoding helpers                                              */
/* ------------------------------------------------------------------ */

static void i64_add_esp(CgGen *g, int n)
{
    emit8(g, 0x83);
    emit8(g, 0xC4);
    emit8(g, (unsigned int)n);
}

static void i64_push_edx_eax(CgGen *g)
{
    emit8(g, 0x52);             /* push edx */
    emit8(g, 0x50);             /* push eax */
}

static void i64_pop_eax_edx(CgGen *g)
{
    emit8(g, 0x58);             /* pop eax */
    emit8(g, 0x5A);             /* pop edx */
}

static void i64_mov_eax_esp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x44);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void i64_mov_edx_esp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x54);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void i64_mov_ecx_esp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    emit8(g, 0x4C);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void i64_mov_ecx_ebp(CgGen *g, int off)
{
    emit8(g, 0x8B);
    emit8(g, 0x8D);
    emit32(g, (unsigned int)off);
}

static void i64_mov_esp_ecx(CgGen *g, int disp)
{
    emit8(g, 0x89);
    emit8(g, 0x4C);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void i64_mov_esp_eax(CgGen *g, int disp)
{
    emit8(g, 0x89);
    emit8(g, 0x44);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void i64_mov_esp_edx(CgGen *g, int disp)
{
    emit8(g, 0x89);
    emit8(g, 0x54);
    emit8(g, 0x24);
    emit8(g, (unsigned int)disp);
}

static void i64_mov_ecx_eax(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xC1);
}

static void i64_mov_ecx_edx(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xD1);
}

static void i64_load_ecx(CgGen *g)
{
    emit8(g, 0x8B);
    emit8(g, 0x01);             /* mov eax, [ecx] */
    emit8(g, 0x8B);
    emit8(g, 0x51);
    emit8(g, 0x04);             /* mov edx, [ecx+4] */
}

static void i64_store_ecx(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0x01);             /* mov [ecx], eax */
    emit8(g, 0x89);
    emit8(g, 0x51);
    emit8(g, 0x04);             /* mov [ecx+4], edx */
}

static int i64_source_unsigned(Type *t)
{
    if (!t)
        return 0;
    if (t->kind == TY_PTR || t->kind == TY_ARRAY || t->kind == TY_FUNC)
        return 1;
    return t->is_unsigned ? 1 : 0;
}

int cg_i64_type(Type *t)
{
    if (!t)
        return 0;
    if (t->kind == TY_LLONG)
        return 1;
    /* ISO C23 `_BitInt(33..64)` uses the same EDX:EAX representation
     * (M10c); wider widths are address-valued and handled elsewhere. */
    if (t->kind == TY_BITINT)
        return t->bitint_width > 32 && t->bitint_width <= 64;
    /* C23 fixed-underlying 64-bit enums use the full EDX:EAX path (M10a). */
    return t->kind == TY_ENUM && t->size == 8;
}

/* Materialize any scalar expression as a 64-bit value in EDX:EAX, honouring
 * the signedness of `target` (so `double -> unsigned long long` and `_BitInt`
 * targets convert correctly). */
void cg_i64_eval_to(CgGen *g, Node *n, Type *target)
{
    Type *dst = target;

    /* `_BitInt(33..64)` targets map onto the matching 64-bit integer type. */
    if (dst && dst->kind == TY_BITINT)
        dst = dst->is_unsigned ? g->cc->ty_ullong : g->cc->ty_llong;
    if (!dst)
        dst = g->cc->ty_llong;

    if (!n) {
        emit8(g, 0x31);
        emit8(g, 0xC0);         /* xor eax, eax */
        emit8(g, 0x31);
        emit8(g, 0xD2);         /* xor edx, edx */
        return;
    }
    if (n->type && cc_bitint_wide(n->type)) {
        /* Convert a wide `_BitInt` expression to a 64-bit scalar (M10c). */
        cg_bi_to_scalar(g, n, dst);
        cg_bitint_norm(g, target);
        return;
    }
    if (cg_cx_type(n->type)) {
        /* `_Complex` real part to a scalar `target`. */
        cg_cx_to_scalar(g, n, dst);
        cg_bitint_norm(g, target);
        return;
    }
    if (cg_i64_type(n->type)) {
        cg_i64_gen_expr(g, n);
        cg_bitint_norm(g, target);
        return;
    }
    if (cg_fp_type(n->type)) {
        cg_gen_expr(g, n);
        cg_fp_convert(g, dst, n->type);
        cg_bitint_norm(g, target);
        return;
    }
    cg_gen_expr(g, n);
    if (i64_source_unsigned(n->type)) {
        emit8(g, 0x31);
        emit8(g, 0xD2);         /* xor edx, edx */
    } else {
        emit8(g, 0x99);         /* cdq */
    }
    cg_bitint_norm(g, target);
}

/* Materialize any scalar expression as a 64-bit value in EDX:EAX. */
void cg_i64_eval_any(CgGen *g, Node *n)
{
    cg_i64_eval_to(g, n, g->cc->ty_llong);
}

/* ------------------------------------------------------------------ */
/* Truthiness                                                          */
/* ------------------------------------------------------------------ */

void cg_test_truth(CgGen *g, Type *t)
{
    if (cg_fp_type(t)) {
        cg_fp_test_truth(g, t);
        return;
    }
    if (cg_cx_type(t)) {
        cg_cx_test_truth(g, t);
        return;
    }
    if (cc_bitint_wide(t)) {
        cg_bi_test_truth(g, t);
        return;
    }
    if (cg_i64_type(t)) {
        emit8(g, 0x09);
        emit8(g, 0xD0);         /* or eax, edx */
    }
    emit8(g, 0x85);
    emit8(g, 0xC0);             /* test eax, eax */
}

/* ------------------------------------------------------------------ */
/* 64-bit comparison                                                   */
/* ------------------------------------------------------------------ */

static int i64_int_width(Type *t)
{
    if (!t)
        return 32;
    if (t->kind == TY_BOOL)
        return 1;
    if (t->kind == TY_BITINT)
        return t->bitint_width;
    if (t->kind == TY_ENUM) {
        if (t->has_fixed_under && t->enum_under)
            return i64_int_width(t->enum_under);
        return t->size == 8 ? 64 : 32;
    }
    if (t->kind == TY_LLONG || t->size == 8)
        return 64;
    return 32;
}

/* ISO C23 6.3.1.8 common integer type for a 64-bit comparison. */
static Type *i64_cmp_type(CcState *cc, Node *n)
{
    Type *lt;
    Type *rt;
    int lw;
    int rw;
    int lu;
    int ru;

    if (n && n->cast_ty && cg_i64_type(n->cast_ty))
        return n->cast_ty;
    lt = n && n->lhs ? n->lhs->type : NULL;
    rt = n && n->rhs ? n->rhs->type : NULL;
    lw = i64_int_width(lt);
    rw = i64_int_width(rt);
    lu = (lt && lt->is_unsigned && (lt->kind == TY_BITINT || lw >= 32)) ? 1 : 0;
    ru = (rt && rt->is_unsigned && (rt->kind == TY_BITINT || rw >= 32)) ? 1 : 0;

    if (lw > rw)
        return (lt && lt->kind == TY_BITINT && lw < 64)
                   ? lt
                   : (lu ? cc->ty_ullong : cc->ty_llong);
    if (rw > lw)
        return (rt && rt->kind == TY_BITINT && rw < 64)
                   ? rt
                   : (ru ? cc->ty_ullong : cc->ty_llong);
    if (lw > 32 && lw < 64) {
        if (lu && lt && lt->kind == TY_BITINT)
            return lt;
        if (ru && rt && rt->kind == TY_BITINT)
            return rt;
        return (lt && lt->kind == TY_BITINT) ? lt : rt;
    }
    return (lu || ru) ? cc->ty_ullong : cc->ty_llong;
}

/* Emit an unsigned low-word conditional jump to `label`. */
static void i64_jcc_low(CgGen *g, Op op, int label)
{
    switch (op) {
    case OP_LT:
        emit_jcc_label(g, 0x2, label);   /* jb  */
        break;
    case OP_LE:
        emit_jcc_label(g, 0x6, label);   /* jbe */
        break;
    case OP_GT:
        emit_jcc_label(g, 0x7, label);   /* ja  */
        break;
    default:
        emit_jcc_label(g, 0x3, label);   /* jae (GE) */
        break;
    }
}

void cg_i64_gen_compare(CgGen *g, Node *n)
{
    Type *cmp_ty = i64_cmp_type(g->cc, n);
    int uns = (cmp_ty && cmp_ty->is_unsigned) ? 1 : 0;
    int true_lab = cg_new_label(g);
    int false_lab = cg_new_label(g);
    int end_lab = cg_new_label(g);
    Op op = n->op;

    cg_i64_eval_to(g, n->lhs, cmp_ty);
    i64_push_edx_eax(g);
    cg_i64_eval_to(g, n->rhs, cmp_ty);

    /* cmp [esp+4], edx : high half of lhs minus high half of rhs. */
    emit8(g, 0x39);
    emit8(g, 0x54);
    emit8(g, 0x24);
    emit8(g, 0x04);

    if (op == OP_EQ || op == OP_NE) {
        emit_jcc_label(g, 0x5, op == OP_EQ ? false_lab : true_lab);
        /* cmp [esp], eax : low halves. */
        emit8(g, 0x39);
        emit8(g, 0x04);
        emit8(g, 0x24);
        emit_jcc_label(g, 0x5, op == OP_EQ ? false_lab : true_lab);
        emit_jmp_label(g, op == OP_EQ ? true_lab : false_lab);
    } else {
        int high_less = uns ? 0x2 : 0xC;   /* jb / jl  */
        int high_greater = uns ? 0x7 : 0xF; /* ja / jg */
        if (op == OP_LT || op == OP_LE) {
            emit_jcc_label(g, high_less, true_lab);
            emit_jcc_label(g, high_greater, false_lab);
        } else {
            emit_jcc_label(g, high_greater, true_lab);
            emit_jcc_label(g, high_less, false_lab);
        }
        /* Equal high words: the low-word comparison is always unsigned. */
        emit8(g, 0x39);
        emit8(g, 0x04);
        emit8(g, 0x24);
        i64_jcc_low(g, op, true_lab);
        emit_jmp_label(g, false_lab);
    }

    cg_place_label(g, true_lab);
    i64_add_esp(g, 8);
    emit8(g, 0xB8);
    emit32(g, 1);               /* mov eax, 1 */
    emit_jmp_label(g, end_lab);

    cg_place_label(g, false_lab);
    i64_add_esp(g, 8);
    emit8(g, 0x31);
    emit8(g, 0xC0);             /* xor eax, eax */

    cg_place_label(g, end_lab);
}

void cg_i64_gen_not(CgGen *g, Node *n)
{
    cg_i64_eval_any(g, n->lhs);
    emit8(g, 0x09);
    emit8(g, 0xD0);             /* or eax, edx */
    emit8(g, 0x0F);
    emit8(g, 0x94);
    emit8(g, 0xC0);             /* sete al */
    emit8(g, 0x0F);
    emit8(g, 0xB6);
    emit8(g, 0xC0);             /* movzx eax, al */
}

/* ------------------------------------------------------------------ */
/* Binary operators: lhs on stack [esp]=lo,[esp+4]=hi, rhs in EDX:EAX   */
/* ------------------------------------------------------------------ */

static Op i64_base_op(Op op)
{
    switch (op) {
    case OP_ADD_ASSIGN: return OP_ADD;
    case OP_SUB_ASSIGN: return OP_SUB;
    case OP_MUL_ASSIGN: return OP_MUL;
    case OP_DIV_ASSIGN: return OP_DIV;
    case OP_MOD_ASSIGN: return OP_MOD;
    case OP_AND_ASSIGN: return OP_AND;
    case OP_OR_ASSIGN:  return OP_OR;
    case OP_XOR_ASSIGN: return OP_XOR;
    case OP_SHL_ASSIGN: return OP_SHL;
    case OP_SHR_ASSIGN: return OP_SHR;
    default:            return op;
    }
}

static void i64_call_rt(CgGen *g, const char *name, Node *n)
{
    if (!g->out->obj_mode && !rt_find_export(name)) {
        cg_err(g, n, "missing 64-bit runtime helper '%s'", name);
        return;
    }
    cg_emit_call_name(g, name, n);
}

/* Perform `op` with lhs already pushed and rhs in EDX:EAX, leaving the
 * 64-bit result in EDX:EAX.  The pushed lhs is consumed. */
static void i64_binop_stack(CgGen *g, Op op, Type *result_ty, Node *n)
{
    int uns = result_ty && result_ty->is_unsigned;

    switch (op) {
    case OP_ADD:
        emit8(g, 0x03);
        emit8(g, 0x04);
        emit8(g, 0x24);             /* add eax, [esp] */
        emit8(g, 0x13);
        emit8(g, 0x54);
        emit8(g, 0x24);
        emit8(g, 0x04);             /* adc edx, [esp+4] */
        i64_add_esp(g, 8);
        return;

    case OP_SUB:
        i64_mov_ecx_eax(g);         /* mov ecx, eax (rhs lo) */
        i64_mov_eax_esp(g, 0);      /* mov eax, [esp] (lhs lo) */
        emit8(g, 0x29);
        emit8(g, 0xC8);             /* sub eax, ecx */
        i64_mov_ecx_edx(g);         /* mov ecx, edx (rhs hi) */
        i64_mov_edx_esp(g, 4);      /* mov edx, [esp+4] (lhs hi) */
        emit8(g, 0x19);
        emit8(g, 0xCA);             /* sbb edx, ecx */
        i64_add_esp(g, 8);
        return;

    case OP_AND:
        emit8(g, 0x23);
        emit8(g, 0x04);
        emit8(g, 0x24);             /* and eax, [esp] */
        emit8(g, 0x23);
        emit8(g, 0x54);
        emit8(g, 0x24);
        emit8(g, 0x04);             /* and edx, [esp+4] */
        i64_add_esp(g, 8);
        return;

    case OP_OR:
        emit8(g, 0x0B);
        emit8(g, 0x04);
        emit8(g, 0x24);             /* or eax, [esp] */
        emit8(g, 0x0B);
        emit8(g, 0x54);
        emit8(g, 0x24);
        emit8(g, 0x04);             /* or edx, [esp+4] */
        i64_add_esp(g, 8);
        return;

    case OP_XOR:
        emit8(g, 0x33);
        emit8(g, 0x04);
        emit8(g, 0x24);             /* xor eax, [esp] */
        emit8(g, 0x33);
        emit8(g, 0x54);
        emit8(g, 0x24);
        emit8(g, 0x04);             /* xor edx, [esp+4] */
        i64_add_esp(g, 8);
        return;

    case OP_MUL:
        /* hi:lo = lhs * rhs.  eax = low word, edx = high word. */
        emit8(g, 0x52);             /* push edx (rhs_hi) */
        emit8(g, 0x50);             /* push eax (rhs_lo) */
        emit8(g, 0xF7);
        emit8(g, 0x64);
        emit8(g, 0x24);
        emit8(g, 0x08);             /* mul dword [esp+8] (rhs_lo*lhs_lo) */
        i64_mov_ecx_edx(g);         /* ecx = partial high */
        i64_mov_edx_esp(g, 4);      /* edx = rhs_hi */
        emit8(g, 0x0F);
        emit8(g, 0xAF);
        emit8(g, 0x54);
        emit8(g, 0x24);
        emit8(g, 0x08);             /* imul edx, [esp+8] (rhs_hi*lhs_lo) */
        emit8(g, 0x01);
        emit8(g, 0xD1);             /* add ecx, edx */
        emit8(g, 0x8B);
        emit8(g, 0x14);
        emit8(g, 0x24);             /* mov edx, [esp] (rhs_lo) */
        emit8(g, 0x0F);
        emit8(g, 0xAF);
        emit8(g, 0x54);
        emit8(g, 0x24);
        emit8(g, 0x0C);             /* imul edx, [esp+12] (rhs_lo*lhs_hi) */
        emit8(g, 0x01);
        emit8(g, 0xCA);             /* add edx, ecx */
        i64_add_esp(g, 16);
        return;

    case OP_DIV:
    case OP_MOD:
        /* Move the pair into cdecl order: lhs_lo, lhs_hi, rhs_lo, rhs_hi. */
        emit8(g, 0x52);             /* push edx (rhs_hi) */
        emit8(g, 0x50);             /* push eax (rhs_lo) */
        i64_mov_ecx_esp(g, 8);      /* ecx = lhs_lo */
        emit8(g, 0x89);
        emit8(g, 0x0C);
        emit8(g, 0x24);             /* mov [esp], ecx */
        i64_mov_ecx_esp(g, 12);     /* ecx = lhs_hi */
        i64_mov_esp_ecx(g, 4);      /* mov [esp+4], ecx */
        i64_mov_esp_eax(g, 8);      /* mov [esp+8], eax */
        i64_mov_esp_edx(g, 12);     /* mov [esp+12], edx */
        if (op == OP_DIV)
            i64_call_rt(g, uns ? "__udivdi3" : "__divdi3", n);
        else
            i64_call_rt(g, uns ? "__umoddi3" : "__moddi3", n);
        i64_add_esp(g, 16);
        return;

    case OP_SHL:
    case OP_SHR:
        /* Helper signature: (uint64 value, int count).  Move the count
         * above the pushed value pair to form the cdecl argument order. */
        emit8(g, 0x50);             /* push eax (count) */
        i64_mov_ecx_esp(g, 4);      /* ecx = lhs_lo */
        emit8(g, 0x89);
        emit8(g, 0x0C);
        emit8(g, 0x24);             /* mov [esp], ecx */
        i64_mov_ecx_esp(g, 8);      /* ecx = lhs_hi */
        i64_mov_esp_ecx(g, 4);      /* mov [esp+4], ecx */
        i64_mov_esp_eax(g, 8);      /* mov [esp+8], eax (count) */
        if (op == OP_SHL)
            i64_call_rt(g, "__ashldi3", n);
        else if (uns)
            i64_call_rt(g, "__lshrdi3", n);
        else
            i64_call_rt(g, "__ashrdi3", n);
        i64_add_esp(g, 12);
        return;

    default:
        cg_err(g, n, "internal error: unsupported 64-bit binary operator");
        i64_add_esp(g, 8);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Assignments and increment/decrement                                 */
/* ------------------------------------------------------------------ */

/* 64-bit bit-fields (M7c): the storage unit is 8 bytes, so the value
 * register pair is EDX:EAX and the address is passed in ECX. */
static void i64_gen_bf_incdec(CgGen *g, Node *n)
{
    Member *m = n->lhs->member;
    int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);
    int dec = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC);

    cg_gen_addr(g, n->lhs);
    emit8(g, 0x50);                 /* push eax (address) */
    i64_mov_eax_esp(g, 0);
    cg_bf_read_unit(g, m);          /* old value in EDX:EAX */
    if (post)
        i64_push_edx_eax(g);        /* old value; address at [esp+8] */

    if (dec) {
        emit8(g, 0x83);
        emit8(g, 0xE8);
        emit8(g, 0x01);             /* sub eax, 1 */
        emit8(g, 0x83);
        emit8(g, 0xDA);
        emit8(g, 0x00);             /* sbb edx, 0 */
    } else {
        emit8(g, 0x83);
        emit8(g, 0xC0);
        emit8(g, 0x01);             /* add eax, 1 */
        emit8(g, 0x83);
        emit8(g, 0xD2);
        emit8(g, 0x00);             /* adc edx, 0 */
    }

    if (post) {
        i64_mov_ecx_esp(g, 8);      /* address above the saved old value */
        cg_bf_store_unit(g, m);
        i64_pop_eax_edx(g);         /* result = old value */
        i64_add_esp(g, 4);          /* discard saved address */
    } else {
        emit8(g, 0x59);             /* pop ecx (address) */
        cg_bf_store_unit(g, m);
    }
}

static void i64_gen_bf_assign(CgGen *g, Node *n)
{
    Member *m = n->lhs->member;

    if (n->op == OP_PRE_INC || n->op == OP_PRE_DEC ||
        n->op == OP_POST_INC || n->op == OP_POST_DEC) {
        i64_gen_bf_incdec(g, n);
        return;
    }
    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        emit8(g, 0x50);             /* push eax (address) */
        cg_i64_eval_to(g, n->rhs, m->type);
        emit8(g, 0x59);             /* pop ecx */
        cg_bf_store_unit(g, m);
        return;
    }

    if (n->rhs && n->rhs->type && cg_fp_type(n->rhs->type)) {
        Op bop = i64_base_op(n->op);
        int is_f32 = (n->rhs->type->kind == TY_FLOAT);
        Type *ft = is_f32 ? g->cc->ty_float : g->cc->ty_double;
        cg_gen_addr(g, n->lhs);
        emit8(g, 0x50);                 /* push eax (address) */
        i64_mov_eax_esp(g, 0);
        cg_bf_read_unit(g, m);          /* old value in EDX:EAX */
        cg_fp_convert(g, ft, m->type);
        emit8(g, 0x83); emit8(g, 0xEC); emit8(g, 0x08); /* sub esp, 8 */
        if (is_f32) {
            emit8(g, 0xD9); emit8(g, 0x1C); emit8(g, 0x24); /* fstp dword [esp] */
        } else {
            emit8(g, 0xDD); emit8(g, 0x1C); emit8(g, 0x24); /* fstp qword [esp] */
        }
        cg_gen_expr(g, n->rhs);
        cg_fp_convert(g, ft, n->rhs->type);
        emit8(g, is_f32 ? 0xD8 : 0xDC);
        if (bop == OP_ADD)      emit8(g, 0x04);         /* fadd [esp] */
        else if (bop == OP_SUB) emit8(g, 0x2C);         /* fsubr [esp] */
        else if (bop == OP_MUL) emit8(g, 0x0C);         /* fmul [esp] */
        else                    emit8(g, 0x3C);         /* fdivr [esp] */
        emit8(g, 0x24);
        if (is_f32) {
            emit8(g, 0xD9); emit8(g, 0x1C); emit8(g, 0x24); /* fstp dword [esp] */
            emit8(g, 0xD9); emit8(g, 0x04); emit8(g, 0x24); /* fld dword [esp] */
        }
        i64_add_esp(g, 8);
        cg_fp_convert(g, m->type, ft);
        emit8(g, 0x59);                 /* pop ecx (address) */
        cg_bf_store_unit(g, m);
        return;
    }

    {
        Op bop = i64_base_op(n->op);
        Type *op_ty = (bop != OP_SHL && bop != OP_SHR && n->cast_ty &&
                       cg_i64_type(n->cast_ty))
                          ? n->cast_ty
                          : n->type;
        cg_gen_addr(g, n->lhs);
        emit8(g, 0x50);                 /* push eax (address) */
        i64_mov_eax_esp(g, 0);
        cg_bf_read_unit(g, m);          /* old value in EDX:EAX */
        if (op_ty && op_ty->kind == TY_BITINT)
            cg_bitint_norm(g, op_ty);
        i64_push_edx_eax(g);            /* lhs on stack */
        if (bop == OP_SHL || bop == OP_SHR)
            cg_i64_eval_any(g, n->rhs);
        else
            cg_i64_eval_to(g, n->rhs, op_ty);
        i64_binop_stack(g, bop, op_ty, n);
        emit8(g, 0x59);                 /* pop ecx (address) */
        cg_bf_store_unit(g, m);
    }
}

static void i64_gen_assign(CgGen *g, Node *n)
{
    if (cg_bf_lvalue(n->lhs)) {
        i64_gen_bf_assign(g, n);
        return;
    }
    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        /* Keep the destination address in its EBP-relative slot so it
         * survives a setjmp()/longjmp() on the right-hand side (M11b). */
        if (n->assign_off)
            emit_mov_ebp_disp_eax(g, n->assign_off);
        else
            emit8(g, 0x50);         /* push eax (address) */
        cg_i64_eval_to(g, n->rhs, n->type);
        if (n->assign_off)
            i64_mov_ecx_ebp(g, n->assign_off);
        else
            emit8(g, 0x59);         /* pop ecx */
        cg_bitint_norm(g, n->type);
        i64_store_ecx(g);
        return;
    }

    if (n->rhs && n->rhs->type && cg_fp_type(n->rhs->type)) {
        Op bop = i64_base_op(n->op);
        int is_f32 = (n->rhs->type->kind == TY_FLOAT);
        Type *ft = is_f32 ? g->cc->ty_float : g->cc->ty_double;
        cg_gen_addr(g, n->lhs);
        emit8(g, 0x50);                 /* push eax (address) */
        i64_mov_ecx_eax(g);
        i64_load_ecx(g);                /* old value in EDX:EAX */
        cg_fp_convert(g, ft, n->type);
        emit8(g, 0x83); emit8(g, 0xEC); emit8(g, 0x08); /* sub esp, 8 */
        if (is_f32) {
            emit8(g, 0xD9); emit8(g, 0x1C); emit8(g, 0x24); /* fstp dword [esp] */
        } else {
            emit8(g, 0xDD); emit8(g, 0x1C); emit8(g, 0x24); /* fstp qword [esp] */
        }
        cg_gen_expr(g, n->rhs);
        cg_fp_convert(g, ft, n->rhs->type);
        emit8(g, is_f32 ? 0xD8 : 0xDC);
        if (bop == OP_ADD)      emit8(g, 0x04);         /* fadd [esp] */
        else if (bop == OP_SUB) emit8(g, 0x2C);         /* fsubr [esp] */
        else if (bop == OP_MUL) emit8(g, 0x0C);         /* fmul [esp] */
        else                    emit8(g, 0x3C);         /* fdivr [esp] */
        emit8(g, 0x24);
        if (is_f32) {
            emit8(g, 0xD9); emit8(g, 0x1C); emit8(g, 0x24); /* fstp dword [esp] */
            emit8(g, 0xD9); emit8(g, 0x04); emit8(g, 0x24); /* fld dword [esp] */
        }
        i64_add_esp(g, 8);
        cg_fp_convert(g, n->type, ft);
        emit8(g, 0x59);                 /* pop ecx (address) */
        cg_bitint_norm(g, n->type);
        i64_store_ecx(g);
        return;
    }

    {
        Op bop = i64_base_op(n->op);
        Type *op_ty = (bop != OP_SHL && bop != OP_SHR && n->cast_ty &&
                       cg_i64_type(n->cast_ty))
                          ? n->cast_ty
                          : n->type;
        cg_gen_addr(g, n->lhs);
        emit8(g, 0x50);                 /* push eax (address) */
        i64_mov_ecx_eax(g);
        i64_load_ecx(g);                /* old value in EDX:EAX */
        if (op_ty && op_ty->kind == TY_BITINT)
            cg_bitint_norm(g, op_ty);
        i64_push_edx_eax(g);            /* lhs on stack */
        if (bop == OP_SHL || bop == OP_SHR)
            cg_i64_eval_any(g, n->rhs);
        else
            cg_i64_eval_to(g, n->rhs, op_ty); /* rhs in EDX:EAX */
        i64_binop_stack(g, bop, op_ty, n);
        emit8(g, 0x59);                 /* pop ecx (address) */
        cg_bitint_norm(g, n->type);
        i64_store_ecx(g);
    }
}

static void i64_gen_incdec(CgGen *g, Node *n)
{
    int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);
    int dec = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC);

    if (cg_bf_lvalue(n->lhs)) {
        i64_gen_bf_incdec(g, n);
        return;
    }
    cg_gen_addr(g, n->lhs);
    emit8(g, 0x50);                 /* push eax (address) */
    i64_mov_ecx_eax(g);
    i64_load_ecx(g);                /* old value in EDX:EAX */

    if (post)
        i64_push_edx_eax(g);        /* keep old value; address at [esp+8] */

    if (dec) {
        emit8(g, 0x83);
        emit8(g, 0xE8);
        emit8(g, 0x01);             /* sub eax, 1 */
        emit8(g, 0x83);
        emit8(g, 0xDA);
        emit8(g, 0x00);             /* sbb edx, 0 */
    } else {
        emit8(g, 0x83);
        emit8(g, 0xC0);
        emit8(g, 0x01);             /* add eax, 1 */
        emit8(g, 0x83);
        emit8(g, 0xD2);
        emit8(g, 0x00);             /* adc edx, 0 */
    }

    if (post)
        i64_mov_ecx_esp(g, 8);      /* address above the saved old value */
    else
        emit8(g, 0x59);             /* pop ecx (address) */

    cg_bitint_norm(g, n->type);
    i64_store_ecx(g);

    if (post) {
        i64_pop_eax_edx(g);         /* result = old value */
        emit8(g, 0x59);             /* discard the saved address */
    }
}

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

static void i64_gen_expr_raw(CgGen *g, Node *n)
{
    if (!n) {
        emit8(g, 0x31);
        emit8(g, 0xC0);
        emit8(g, 0x31);
        emit8(g, 0xD2);
        return;
    }

    /* C11 atomic builtins returning a 64-bit value (M8d). */
    if (n->kind == ND_ATOMIC) {
        cg_gen_atomic_expr(g, n);
        return;
    }

    /* Atomic lvalues must take the hardware-atomic path even when this
     * evaluator is reached directly from another 64-bit operation (M8d). */
    if (n->kind == ND_ASSIGN && cg_atomic_lvalue(n->lhs)) {
        cg_gen_atomic_assign(g, n);
        return;
    }
    if (n->kind == ND_UN &&
        (n->op == OP_PRE_INC || n->op == OP_PRE_DEC ||
         n->op == OP_POST_INC || n->op == OP_POST_DEC) &&
        cg_atomic_lvalue(n->lhs)) {
        cg_gen_atomic_incdec(g, n);
        return;
    }
    if (cg_atomic_load_needed(n)) {
        cg_gen_atomic_load(g, n);
        return;
    }

    switch (n->kind) {
    case ND_NUM: {
        uint64_t v = n->uval ? n->uval : (uint64_t)n->ival;
        emit8(g, 0xB8);
        emit32(g, (unsigned int)v);
        emit8(g, 0xBA);
        emit32(g, (unsigned int)(v >> 32));
        return;
    }

    case ND_VAR:
    case ND_COMPOUND:
        cg_gen_addr(g, n);
        cg_load(g, n->type);
        return;

    case ND_MEMBER:
        if (n->member && n->member->is_bitfield) {
            cg_gen_bf_load(g, n);
            return;
        }
        /* fall through */
    case ND_INDEX:
        cg_gen_addr(g, n);
        cg_load(g, n->type);
        return;

    case ND_UN:
        switch (n->op) {
        case OP_DEREF:
            cg_gen_addr(g, n);
            cg_load(g, n->type);
            return;
        case OP_NEG:
            cg_i64_eval_any(g, n->lhs);
            emit8(g, 0xF7);
            emit8(g, 0xD8);         /* neg eax */
            emit8(g, 0x83);
            emit8(g, 0xD2);
            emit8(g, 0x00);         /* adc edx, 0 */
            emit8(g, 0xF7);
            emit8(g, 0xDA);         /* neg edx */
            return;
        case OP_POS:
            cg_i64_eval_any(g, n->lhs);
            return;
        case OP_BITNOT:
            cg_i64_eval_any(g, n->lhs);
            emit8(g, 0xF7);
            emit8(g, 0xD0);         /* not eax */
            emit8(g, 0xF7);
            emit8(g, 0xD2);         /* not edx */
            return;
        case OP_PRE_INC:
        case OP_PRE_DEC:
        case OP_POST_INC:
        case OP_POST_DEC:
            i64_gen_incdec(g, n);
            return;
        default:
            cg_err(g, n, "unsupported 64-bit unary operator");
            emit8(g, 0x31);
            emit8(g, 0xC0);
            emit8(g, 0x31);
            emit8(g, 0xD2);
            return;
        }

    case ND_BIN:
        if (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
            n->op == OP_LE || n->op == OP_GT || n->op == OP_GE) {
            cg_i64_gen_compare(g, n);
            return;
        }
        cg_i64_eval_to(g, n->lhs, n->type);
        i64_push_edx_eax(g);
        if (n->op == OP_SHL || n->op == OP_SHR)
            cg_i64_eval_any(g, n->rhs);
        else
            cg_i64_eval_to(g, n->rhs, n->type);
        i64_binop_stack(g, n->op, n->type, n);
        return;

    case ND_ASSIGN:
        i64_gen_assign(g, n);
        return;

    case ND_COND: {
        int else_lab = cg_new_label(g);
        int end_lab = cg_new_label(g);
        cg_gen_expr(g, n->cond);
        cg_test_truth(g, n->cond ? n->cond->type : NULL);
        emit_jcc_label(g, 0x4, else_lab);
        cg_i64_eval_to(g, n->then, n->type);
        emit_jmp_label(g, end_lab);
        cg_place_label(g, else_lab);
        cg_i64_eval_to(g, n->els, n->type);
        cg_place_label(g, end_lab);
        return;
    }

    case ND_COMMA:
        cg_gen_expr(g, n->lhs);
        if (n->lhs && n->lhs->type && cg_fp_type(n->lhs->type))
            cg_fp_discard(g, n->lhs->type);
        cg_i64_eval_to(g, n->rhs, n->type);
        return;

    case ND_CALL:
        cg_gen_call(g, n);
        return;

    case ND_CAST:
        cg_i64_eval_to(g, n->lhs, n->cast_ty ? n->cast_ty : n->type);
        return;

    default:
        cg_err(g, n, "unsupported 64-bit expression node");
        emit8(g, 0x31);
        emit8(g, 0xC0);
        emit8(g, 0x31);
        emit8(g, 0xD2);
        return;
    }
}

/* Public entry point: normalize a `_BitInt(33..64)` result to its exact
 * width after every 64-bit evaluation (M10c). */
void cg_i64_gen_expr(CgGen *g, Node *n)
{
    i64_gen_expr_raw(g, n);
    cg_bitint_norm(g, n ? n->type : NULL);
}
