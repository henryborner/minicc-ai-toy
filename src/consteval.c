/* MiniCC C23 `constexpr` object storage and compile-time evaluator (M10b).
 *
 * 100% original MIT code.  This module owns two responsibilities:
 *
 *   1. Materializing a `constexpr` object's initializer into a flat
 *      little-endian i386 byte image (`Sym.ce_data`).  Empty `{}` /
 *      omitted aggregate fields are zero because cc_alloc zero-fills.
 *   2. Reading scalar and arbitrarily nested aggregate subobject values
 *      out of that image for constant-expression contexts (static_assert,
 *      array bounds, case labels, enum enumerators, alignas and nested
 *      constexpr initializers).
 *
 * It deliberately avoids libc and floating-point library calls so the same
 * file compiles warning-free for the host and for freestanding i386.
 */
#include "minicc.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Little-endian helpers                                               */
/* ------------------------------------------------------------------ */

typedef struct CeRef {
    Sym *sym;
    int off;
    Type *type;
    Member *bf;         /* non-NULL when the subobject is a bit-field */
} CeRef;

static Member *ce_member_index(Type *ty, int index)
{
    Member *m;

    if (!ty || (ty->kind != TY_STRUCT && ty->kind != TY_UNION))
        return NULL;
    for (m = ty->members; m; m = m->next) {
        if (m->index == index)
            return m;
    }
    return NULL;
}

static Type *ce_child_type(Type *ty, int index)
{
    if (!ty)
        return NULL;
    if (ty->kind == TY_ARRAY)
        return ty->base;
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION)
        return ce_member_index(ty, index) ? ce_member_index(ty, index)->type
                                          : NULL;
    return NULL;
}

static int ce_read_le(const unsigned char *p, int cap, int off, int n,
                      uint64_t *out)
{
    uint64_t v = 0;
    int i;

    if (!p || !out || off < 0 || n < 0 || n > 8 || off + n > cap)
        return 0;
    for (i = 0; i < n; i++)
        v |= ((uint64_t)(unsigned char)p[off + i]) << (8 * i);
    *out = v;
    return 1;
}

static int ce_write_le(unsigned char *p, int cap, int off, int n, uint64_t v)
{
    int i;

    if (!p || off < 0 || n < 1 || n > 8 || off + n > cap)
        return 0;
    for (i = 0; i < n; i++)
        p[off + i] = (unsigned char)((v >> (8 * i)) & 0xFFu);
    return 1;
}

/* ------------------------------------------------------------------ */
/* ISO C23 wide `_BitInt` constant arithmetic (M10c)                   */
/*                                                                     */
/* A value is carried as eight little-endian 32-bit words; operations  */
/* maintain the invariant that words above the declared width are zero */
/* and that the top word is masked to the exact bit count.             */
/* ------------------------------------------------------------------ */

static int ce_w_nwords(int bits)
{
    if (bits <= 0)
        return 1;
    return (bits + 31) / 32;
}

static uint32_t ce_w_topmask(int bits)
{
    int b = bits & 31;
    if (bits <= 0)
        return 0;
    if (b == 0)
        return 0xFFFFFFFFu;
    return ((uint32_t)1 << b) - 1u;
}

static void ce_w_mask(uint32_t *w, int bits)
{
    int nw;
    int i;

    if (!w)
        return;
    if (bits <= 0) {
        for (i = 0; i < CC_BITINT_MAXWORDS; i++)
            w[i] = 0;
        return;
    }
    nw = ce_w_nwords(bits);
    if (nw > CC_BITINT_MAXWORDS)
        nw = CC_BITINT_MAXWORDS;
    if ((bits & 31) != 0)
        w[nw - 1] &= ce_w_topmask(bits);
    for (i = nw; i < CC_BITINT_MAXWORDS; i++)
        w[i] = 0;
}

static int ce_w_bit(const uint32_t *w, int i)
{
    if (i < 0 || i >= CC_BITINT_MAXWIDTH)
        return 0;
    return (int)((w[i >> 5] >> (i & 31)) & 1u);
}

static void ce_w_setbit(uint32_t *w, int i)
{
    if (i < 0 || i >= CC_BITINT_MAXWIDTH)
        return;
    w[i >> 5] |= (uint32_t)1 << (i & 31);
}

static int ce_w_is_zero(const uint32_t *w)
{
    int i;
    for (i = 0; i < CC_BITINT_MAXWORDS; i++) {
        if (w[i])
            return 0;
    }
    return 1;
}

static void ce_w_copy(uint32_t *d, const uint32_t *s)
{
    int i;
    for (i = 0; i < CC_BITINT_MAXWORDS; i++)
        d[i] = s[i];
}

static void ce_w_neg(uint32_t *w)
{
    uint64_t carry = 1;
    int i;
    for (i = 0; i < CC_BITINT_MAXWORDS; i++) {
        uint64_t t = (uint64_t)(~w[i]) + carry;
        w[i] = (uint32_t)t;
        carry = t >> 32;
    }
}

static void ce_w_add(uint32_t *d, const uint32_t *a, const uint32_t *b)
{
    uint64_t carry = 0;
    int i;
    for (i = 0; i < CC_BITINT_MAXWORDS; i++) {
        uint64_t t = (uint64_t)a[i] + (uint64_t)b[i] + carry;
        d[i] = (uint32_t)t;
        carry = t >> 32;
    }
}

static void ce_w_sub(uint32_t *d, const uint32_t *a, const uint32_t *b)
{
    uint64_t borrow = 0;
    int i;
    for (i = 0; i < CC_BITINT_MAXWORDS; i++) {
        uint64_t av = (uint64_t)a[i];
        uint64_t bv = (uint64_t)b[i] + borrow;
        d[i] = (uint32_t)(av - bv);
        borrow = (av < bv) ? 1u : 0u;
    }
}

static void ce_w_mul(uint32_t *d, const uint32_t *a, const uint32_t *b)
{
    uint32_t tmp[CC_BITINT_MAXWORDS];
    int i;
    int j;

    for (i = 0; i < CC_BITINT_MAXWORDS; i++)
        tmp[i] = 0;
    for (i = 0; i < CC_BITINT_MAXWORDS; i++) {
        uint64_t carry = 0;
        for (j = 0; i + j < CC_BITINT_MAXWORDS; j++) {
            uint64_t t = (uint64_t)a[i] * (uint64_t)b[j] +
                         (uint64_t)tmp[i + j] + carry;
            tmp[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
    }
    ce_w_copy(d, tmp);
}

static int ce_w_cmp(const uint32_t *a, const uint32_t *b, int bits, int uns)
{
    int i;
    int nw;

    if (!uns && bits > 0) {
        int sa = ce_w_bit(a, bits - 1);
        int sb = ce_w_bit(b, bits - 1);
        if (sa != sb)
            return sa ? -1 : 1;
    }
    nw = ce_w_nwords(bits);
    if (nw > CC_BITINT_MAXWORDS)
        nw = CC_BITINT_MAXWORDS;
    for (i = nw - 1; i >= 0; i--) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

/* Unsigned magnitude comparison over the full 256 bits. */
static int ce_w_cmp_mag(const uint32_t *a, const uint32_t *b)
{
    int i;
    for (i = CC_BITINT_MAXWORDS - 1; i >= 0; i--) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static void ce_w_sub_mag(uint32_t *a, const uint32_t *b)
{
    uint32_t r[CC_BITINT_MAXWORDS];
    ce_w_sub(r, a, b);
    ce_w_copy(a, r);
}

static int ce_w_divmod(uint32_t *q, uint32_t *r, const uint32_t *a,
                       const uint32_t *b, int bits, int uns)
{
    uint32_t A[CC_BITINT_MAXWORDS];
    uint32_t B[CC_BITINT_MAXWORDS];
    uint32_t Q[CC_BITINT_MAXWORDS];
    uint32_t R[CC_BITINT_MAXWORDS];
    uint32_t rem[CC_BITINT_MAXWORDS];
    int negA = 0;
    int negB = 0;
    int i;
    int nw = ce_w_nwords(bits);
    if (nw > CC_BITINT_MAXWORDS)
        nw = CC_BITINT_MAXWORDS;

    ce_w_copy(A, a);
    ce_w_copy(B, b);
    if (!uns) {
        if (ce_w_bit(A, bits - 1)) {
            negA = 1;
            ce_w_neg(A);
        }
        if (ce_w_bit(B, bits - 1)) {
            negB = 1;
            ce_w_neg(B);
        }
    }
    ce_w_mask(A, bits);
    ce_w_mask(B, bits);
    for (i = 0; i < CC_BITINT_MAXWORDS; i++) {
        Q[i] = 0;
        R[i] = 0;
        rem[i] = 0;
    }
    ce_w_mask(B, bits);
    if (ce_w_is_zero(B)) {
        if (q)
            ce_w_copy(q, Q);
        if (r)
            ce_w_copy(r, R);
        return 0;
    }
    for (i = bits - 1; i >= 0; i--) {
        int k;
        for (k = nw - 1; k > 0; k--)
            rem[k] = (rem[k] << 1) | (rem[k - 1] >> 31);
        rem[0] = (rem[0] << 1) | (uint32_t)ce_w_bit(A, i);
        if (ce_w_cmp_mag(rem, B) >= 0) {
            ce_w_sub_mag(rem, B);
            ce_w_setbit(Q, i);
        }
    }
    ce_w_copy(R, rem);
    if (!uns) {
        if (negA != negB)
            ce_w_neg(Q);
        if (negA)
            ce_w_neg(R);
    }
    ce_w_mask(Q, bits);
    ce_w_mask(R, bits);
    if (q)
        ce_w_copy(q, Q);
    if (r)
        ce_w_copy(r, R);
    return 1;
}

static void ce_w_shl(uint32_t *w, int shift, int bits)
{
    uint32_t out[CC_BITINT_MAXWORDS];
    int i;

    for (i = 0; i < CC_BITINT_MAXWORDS; i++)
        out[i] = 0;
    for (i = 0; i < bits && i < CC_BITINT_MAXWIDTH; i++) {
        int src = i - shift;
        if (src >= 0 && src < bits && ce_w_bit(w, src))
            ce_w_setbit(out, i);
    }
    ce_w_copy(w, out);
    ce_w_mask(w, bits);
}

static void ce_w_shr(uint32_t *w, int shift, int bits, int uns)
{
    uint32_t out[CC_BITINT_MAXWORDS];
    int sign = (!uns && bits > 0) ? ce_w_bit(w, bits - 1) : 0;
    int i;

    for (i = 0; i < CC_BITINT_MAXWORDS; i++)
        out[i] = 0;
    for (i = 0; i < bits && i < CC_BITINT_MAXWIDTH; i++) {
        int src = i + shift;
        int bit = (src < bits) ? ce_w_bit(w, src) : sign;
        if (bit)
            ce_w_setbit(out, i);
    }
    ce_w_copy(w, out);
    ce_w_mask(w, bits);
}

static int64_t ce_w_low64(const uint32_t *w)
{
    return (int64_t)((uint64_t)w[0] | ((uint64_t)w[1] << 32));
}

static int64_t ce_cast_int(int64_t v, Type *ty, int *uns)
{
    if (!ty) {
        *uns = 0;
        return v;
    }
    if (ty->kind == TY_BOOL) {
        *uns = 0;
        return v != 0;
    }
    if (ty->kind == TY_BITINT) {
        int w = ty->bitint_width;
        uint64_t mask;
        *uns = ty->is_unsigned ? 1 : 0;
        if (w <= 0 || w >= 64)
            return v;
        mask = ((uint64_t)1 << w) - 1;
        v = (int64_t)((uint64_t)v & mask);
        if (!ty->is_unsigned && w > 1 &&
            (v & ((int64_t)1 << (w - 1))))
            v |= (int64_t)~mask;
        return v;
    }
    if (!cc_is_integer(ty)) {
        *uns = 0;
        return v;
    }
    *uns = ty->is_unsigned ? 1 : 0;
    switch (ty->size) {
    case 1:
        return ty->is_unsigned ? (int64_t)(uint8_t)v : (int64_t)(int8_t)v;
    case 2:
        return ty->is_unsigned ? (int64_t)(uint16_t)v : (int64_t)(int16_t)v;
    case 4:
        return ty->is_unsigned ? (int64_t)(uint32_t)v : (int64_t)(int32_t)v;
    default:
        return v;
    }
}

/* Sign-extend a word image from `sbits` to `dbits` before masking. */
static void ce_w_extend(uint32_t *w, int sbits, int suns, int dbits)
{
    int sw;
    int sbit;
    uint32_t keep;
    uint32_t fill;
    int i;

    if (sbits <= 0 || sbits >= dbits || sbits >= CC_BITINT_MAXWIDTH || suns)
        return;
    {
        int sb = sbits - 1;
        sw = sb / 32;
        sbit = sb & 31;
    }
    if (sw >= CC_BITINT_MAXWORDS)
        return;
    keep = (sbit >= 31) ? 0xFFFFFFFFu
                        : (((uint32_t)1 << (sbit + 1)) - 1u);
    fill = ((w[sw] >> sbit) & 1u) ? 0xFFFFFFFFu : 0u;
    w[sw] = (w[sw] & keep) | (fill & ~keep);
    for (i = sw + 1; i < CC_BITINT_MAXWORDS; i++)
        w[i] = fill;
}

static void ce_w_type_width(Type *t, int *bits, int *uns)
{
    if (!t) {
        *bits = 32;
        *uns = 0;
        return;
    }
    if (t->kind == TY_BITINT) {
        *bits = t->bitint_width;
        *uns = t->is_unsigned ? 1 : 0;
        return;
    }
    if (t->kind == TY_BOOL) {
        *bits = 1;
        *uns = 1;
        return;
    }
    *bits = t->size * 8;
    if (*bits <= 0 || *bits > 256)
        *bits = 32;
    *uns = t->is_unsigned ? 1 : 0;
}

/* Apply a declared type to a 256-bit word value in place. */
static void ce_w_apply_type(uint32_t *w, Type *ty, int *uns)
{
    if (!ty) {
        *uns = 0;
        return;
    }
    if (ty->kind == TY_BOOL) {
        int z = ce_w_is_zero(w);
        int i;
        for (i = 0; i < CC_BITINT_MAXWORDS; i++)
            w[i] = 0;
        w[0] = z ? 0u : 1u;
        *uns = 0;
        return;
    }
    if (ty->kind == TY_BITINT) {
        int tb = ty->bitint_width & 31;
        int nw = ce_w_nwords(ty->bitint_width);
        ce_w_mask(w, ty->bitint_width);
        if (!ty->is_unsigned && tb != 0 && nw > 0 &&
            (w[nw - 1] & ((uint32_t)1 << (tb - 1))))
            w[nw - 1] |= ~(((uint32_t)1 << tb) - 1u);
        *uns = ty->is_unsigned ? 1 : 0;
        return;
    }
    if (cc_is_integer(ty) || ty->kind == TY_PTR || ty->kind == TY_NULLPTR) {
        int64_t v = ce_w_low64(w);
        int64_t r = ce_cast_int(v, ty, uns);
        int i;
        for (i = 0; i < CC_BITINT_MAXWORDS; i++)
            w[i] = 0;
        w[0] = (uint32_t)(uint64_t)r;
        w[1] = (uint32_t)((uint64_t)r >> 32);
        return;
    }
    *uns = 0;
}

static int ce_w_eval(CcState *cc, Node *n, uint32_t *w, int *uns);

/* Return the width/signedness used for a comparison or arithmetic result. */
static void ce_w_type_info(Type *t, int *bits, int *uns)
{
    if (!t) {
        *bits = 32;
        *uns = 0;
        return;
    }
    if (t->kind == TY_BITINT) {
        *bits = t->bitint_width;
        *uns = t->is_unsigned ? 1 : 0;
        return;
    }
    if (t->kind == TY_BOOL) {
        *bits = 1;
        *uns = 0;
        return;
    }
    *bits = t->size * 8;
    if (*bits <= 0 || *bits > 64)
        *bits = 32;
    *uns = t->is_unsigned ? 1 : 0;
}

static int ce_w_eval(CcState *cc, Node *n, uint32_t *w, int *uns)
{
    int i;

    if (!n || !w || !uns)
        return 0;
    for (i = 0; i < CC_BITINT_MAXWORDS; i++)
        w[i] = 0;

    switch (n->kind) {
    case ND_NUM: {
        uint64_t v;
        if (n->is_big_lit) {
            for (i = 0; i < CC_BITINT_MAXWORDS; i++)
                w[i] = n->big_words[i];
        } else {
            v = n->uval ? n->uval : (uint64_t)n->ival;
            w[0] = (uint32_t)v;
            w[1] = (uint32_t)(v >> 32);
        }
        ce_w_apply_type(w, n->type, uns);
        return 1;
    }
    case ND_CAST: {
        Type *dst = n->cast_ty ? n->cast_ty : n->type;
        int sb = 0;
        int su = 0;
        int db = 0;
        int du = 0;
        if (!ce_w_eval(cc, n->lhs, w, uns))
            return 0;
        ce_w_type_width(n->lhs ? n->lhs->type : NULL, &sb, &su);
        ce_w_type_width(dst, &db, &du);
        ce_w_extend(w, sb, su, db);
        ce_w_apply_type(w, dst, uns);
        return 1;
    }
    case ND_UN: {
        uint32_t a[CC_BITINT_MAXWORDS];
        if (!ce_w_eval(cc, n->lhs, a, uns))
            return 0;
        switch (n->op) {
        case OP_NEG:
            ce_w_copy(w, a);
            ce_w_neg(w);
            break;
        case OP_POS:
            ce_w_copy(w, a);
            break;
        case OP_BITNOT:
            for (i = 0; i < CC_BITINT_MAXWORDS; i++)
                w[i] = ~a[i];
            break;
        case OP_NOT:
            w[0] = ce_w_is_zero(a) ? 1u : 0u;
            break;
        default:
            return 0;
        }
        ce_w_apply_type(w, n->type, uns);
        return 1;
    }
    case ND_BIN: {
        uint32_t a[CC_BITINT_MAXWORDS];
        uint32_t b[CC_BITINT_MAXWORDS];
        int ua = 0;
        int ub = 0;
        int bits;
        int rbits;
        int runs;
        if (n->op == OP_LAND || n->op == OP_LOR) {
            int az;
            int bz;
            if (!ce_w_eval(cc, n->lhs, a, &ua))
                return 0;
            az = ce_w_is_zero(a);
            if (n->op == OP_LAND && az) {
                w[0] = 0;
                *uns = 0;
                return 1;
            }
            if (!ce_w_eval(cc, n->rhs, b, &ub))
                return 0;
            bz = ce_w_is_zero(b);
            w[0] = (n->op == OP_LAND) ? (!az && !bz) : (!az || !bz);
            *uns = 0;
            return 1;
        }
        if (!ce_w_eval(cc, n->lhs, a, &ua))
            return 0;
        if (!ce_w_eval(cc, n->rhs, b, &ub))
            return 0;
        if (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
            n->op == OP_LE || n->op == OP_GT || n->op == OP_GE) {
            int c;
            int ab = 0;
            int au = 0;
            int bb = 0;
            int bu = 0;
            ce_w_type_width(n->lhs ? n->lhs->type : n->type, &ab, &au);
            ce_w_type_width(n->rhs ? n->rhs->type : n->type, &bb, &bu);
            ce_w_type_info(n->lhs ? n->lhs->type : n->type, &bits, &runs);
            if (ab != bb) {
                if (ab > bb) {
                    ce_w_extend(b, bb, bu, ab);
                    bits = ab;
                    runs = au;
                } else {
                    ce_w_extend(a, ab, au, bb);
                    bits = bb;
                    runs = bu;
                }
            } else {
                bits = ab;
                runs = au || bu;
            }
            c = ce_w_cmp(a, b, bits, runs);
            switch (n->op) {
            case OP_EQ: w[0] = (c == 0); break;
            case OP_NE: w[0] = (c != 0); break;
            case OP_LT: w[0] = (c < 0); break;
            case OP_LE: w[0] = (c <= 0); break;
            case OP_GT: w[0] = (c > 0); break;
            default:    w[0] = (c >= 0); break;
            }
            *uns = 0;
            return 1;
        }
        ce_w_type_info(n->type, &rbits, &runs);
        {
            int ab = 0;
            int au = 0;
            int bb = 0;
            int bu = 0;
            ce_w_type_width(n->lhs ? n->lhs->type : NULL, &ab, &au);
            ce_w_type_width(n->rhs ? n->rhs->type : NULL, &bb, &bu);
            ce_w_extend(a, ab, au, rbits);
            ce_w_extend(b, bb, bu, rbits);
        }
        switch (n->op) {
        case OP_ADD:
            ce_w_add(w, a, b);
            break;
        case OP_SUB:
            ce_w_sub(w, a, b);
            break;
        case OP_MUL:
            ce_w_mul(w, a, b);
            break;
        case OP_DIV:
        case OP_MOD:
            if (n->op == OP_DIV) {
                if (!ce_w_divmod(w, NULL, a, b, rbits, runs))
                    return 0;
            } else {
                if (!ce_w_divmod(NULL, w, a, b, rbits, runs))
                    return 0;
            }
            break;
        case OP_AND:
            for (i = 0; i < CC_BITINT_MAXWORDS; i++)
                w[i] = a[i] & b[i];
            break;
        case OP_OR:
            for (i = 0; i < CC_BITINT_MAXWORDS; i++)
                w[i] = a[i] | b[i];
            break;
        case OP_XOR:
            for (i = 0; i < CC_BITINT_MAXWORDS; i++)
                w[i] = a[i] ^ b[i];
            break;
        case OP_SHL:
            ce_w_copy(w, a);
            ce_w_shl(w, (int)(b[0] & 0xFFFFu), rbits);
            break;
        case OP_SHR:
            ce_w_copy(w, a);
            ce_w_shr(w, (int)(b[0] & 0xFFFFu), rbits, runs);
            break;
        default:
            return 0;
        }
        ce_w_apply_type(w, n->type, uns);
        return 1;
    }
    case ND_COND: {
        int64_t c = 0;
        int uc = 0;
        if (!cc_eval_const(cc, n->cond, &c, &uc))
            return 0;
        return ce_w_eval(cc, c ? n->then : n->els, w, uns);
    }
    case ND_COMMA:
        return ce_w_eval(cc, n->rhs, w, uns);
    default:
        return 0;
    }
}

int cc_eval_const_wide(CcState *cc, Node *n, uint32_t *words,
                       int *is_unsigned)
{
    if (!words || !is_unsigned)
        return 0;
    return ce_w_eval(cc, n, words, is_unsigned);
}

static double ce_float_from_bits(unsigned int u)
{
    union {
        unsigned int u;
        float f;
    } c;

    c.u = u;
    return (double)c.f;
}

static double ce_double_from_bits(uint64_t u)
{
    union {
        uint64_t u;
        double d;
    } c;

    c.u = u;
    return c.d;
}

static unsigned int ce_float_bits(double v)
{
    union {
        unsigned int u;
        float f;
    } c;

    c.f = (float)v;
    return c.u;
}

static uint64_t ce_double_bits(double v)
{
    union {
        uint64_t u;
        double d;
    } c;

    c.d = v;
    return c.u;
}

/* ------------------------------------------------------------------ */
/* Resolving an lvalue chain rooted at a constexpr object              */
/* ------------------------------------------------------------------ */

static int ce_ref(CcState *cc, Node *n, CeRef *r)
{
    if (!n || !r)
        return 0;

    switch (n->kind) {
    case ND_VAR:
    case ND_COMPOUND:
        /* ISO C23 6.5.3.6: `(constexpr T){...}` is an anonymous constexpr
         * object, so the same ce_data path applies (M15a). */
        if (!n->sym || !n->sym->is_constexpr || !n->sym->ce_data)
            return 0;
        r->sym = n->sym;
        r->off = 0;
        r->type = n->sym->type;
        r->bf = NULL;
        return 1;
    case ND_MEMBER: {
        CeRef base;
        Member *m = n->member;

        if (!m || !ce_ref(cc, n->lhs, &base))
            return 0;
        r->sym = base.sym;
        r->off = base.off + m->offset;
        r->type = m->type;
        r->bf = m->is_bitfield ? m : NULL;
        return 1;
    }
    case ND_INDEX: {
        CeRef base;
        Type *lt;
        int64_t idx = 0;
        int uns = 0;
        int elem;

        if (!ce_ref(cc, n->lhs, &base))
            return 0;
        if (!cc_eval_const(cc, n->rhs, &idx, &uns))
            return 0;
        lt = n->lhs ? n->lhs->type : NULL;
        if (!lt || lt->kind != TY_ARRAY || !lt->base)
            return 0;
        if (idx < 0 || lt->array_len < 0 || idx >= (int64_t)lt->array_len) {
            cc_error(cc, n->file, n->line, n->col,
                     "constexpr array subscript %d is out of bounds",
                     (int)idx);
            return 0;
        }
        elem = lt->base->size > 0 ? lt->base->size : 1;
        r->sym = base.sym;
        r->off = base.off + (int)idx * elem;
        r->type = lt->base;
        r->bf = NULL;
        return 1;
    }
    default:
        return 0;
    }
}

/* Read a scalar subobject (integer, enum, bool, pointer, nullptr_t or
 * bit-field) into *out.  Floating-point subobjects are rejected here. */
static int ce_ref_int(const CeRef *r, int64_t *out, int *is_unsigned)
{
    Type *t;
    uint64_t u = 0;
    int n;

    if (!r || !r->sym || !r->sym->ce_data || !out || !is_unsigned)
        return 0;
    if (r->off < 0 || r->off > r->sym->ce_size)
        return 0;

    if (r->bf) {
        Member *m = r->bf;
        int ub = m->bf_unit_size;
        int width = m->bit_width;
        uint64_t mask;

        if (ub < 1)
            ub = 1;
        if (ub > 8)
            ub = 8;
        if (width < 1 || width > 64)
            return 0;
        if (!ce_read_le(r->sym->ce_data, r->sym->ce_size, r->off, ub, &u))
            return 0;
        mask = (width >= 64) ? ~(uint64_t)0
                             : (((uint64_t)1 << width) - 1);
        u = (u >> m->bit_offset) & mask;
        if (m->type && m->type->kind == TY_BOOL)
            u = (u != 0) ? 1u : 0u;
        else if (!(m->type && m->type->is_unsigned) && width < 64 &&
                 (u & ((uint64_t)1 << (width - 1))) != 0)
            u |= ~mask;
        *out = (int64_t)u;
        *is_unsigned = (m->type && m->type->is_unsigned &&
                        m->type->kind != TY_BOOL) ? 1 : 0;
        return 1;
    }

    t = r->type;
    if (t && cc_is_float(t))
        return 0;
    if (t && t->kind == TY_BITINT && t->size > 8) {
        /* Wide constexpr bit-precise object: the low 64 bits are enough for
         * the legacy int64 constant interface. */
        if (!ce_read_le(r->sym->ce_data, r->sym->ce_size, r->off, 8, &u))
            return 0;
        *out = (int64_t)u;
        *is_unsigned = t->is_unsigned ? 1 : 0;
        return 1;
    }
    n = t ? t->size : 4;
    if (n < 1 || n > 8)
        return 0;
    if (!ce_read_le(r->sym->ce_data, r->sym->ce_size, r->off, n, &u))
        return 0;

    if (t && t->kind == TY_BOOL) {
        *out = (u != 0) ? 1 : 0;
        *is_unsigned = 0;
        return 1;
    }
    if (t && (t->kind == TY_PTR || t->kind == TY_NULLPTR)) {
        *out = (int64_t)(uint32_t)u;
        *is_unsigned = 1;
        return 1;
    }
    if (t && t->is_unsigned) {
        *out = (int64_t)u;
        *is_unsigned = 1;
        return 1;
    }
    if (n < 8 && (u & ((uint64_t)1 << (n * 8 - 1))) != 0)
        u |= ~(((uint64_t)1 << (n * 8)) - 1);
    *out = (int64_t)u;
    *is_unsigned = 0;
    return 1;
}

/* Public: integer value of a constexpr scalar or subobject chain. */
int cc_ce_eval_int(CcState *cc, Node *n, int64_t *out, int *is_unsigned)
{
    CeRef r;

    if (!n || !out || !is_unsigned)
        return 0;
    if (n->kind != ND_VAR && n->kind != ND_MEMBER && n->kind != ND_INDEX &&
        n->kind != ND_COMPOUND)
        return 0;
    if (!ce_ref(cc, n, &r))
        return 0;
    if (!r.type)
        return 0;
    if (cc_is_float(r.type))
        return 0;
    return ce_ref_int(&r, out, is_unsigned);
}

/* ------------------------------------------------------------------ */
/* Floating-point constant evaluation                                  */
/* ------------------------------------------------------------------ */

static int ce_eval_fp(CcState *cc, Node *n, double *out);
static int ce_read_complex_ref(const CeRef *r, double *re, double *im);
static int ce_eval_complex(CcState *cc, Node *n, double *re, double *im);

static int ce_num(CcState *cc, Node *n, double *out)
{
    int64_t iv = 0;
    int uns = 0;

    if (!n || !out)
        return 0;
    if (n->type && cc_is_float(n->type))
        return ce_eval_fp(cc, n, out);
    if (cc_eval_const(cc, n, &iv, &uns)) {
        *out = uns ? (double)(uint64_t)iv : (double)iv;
        return 1;
    }
    if (n->kind == ND_FNUM) {
        *out = n->fval;
        return 1;
    }
    return 0;
}

static int ce_eval_fp(CcState *cc, Node *n, double *out)
{
    double a;
    double b;
    int64_t iv = 0;
    int uns = 0;

    if (!n || !out)
        return 0;

    switch (n->kind) {
    case ND_FNUM:
        *out = n->fval;
        return 1;
    case ND_NUM:
        *out = n->is_unsigned ? (double)n->uval : (double)n->ival;
        return 1;
    case ND_VAR:
    case ND_MEMBER:
    case ND_INDEX: {
        CeRef r;
        if (!ce_ref(cc, n, &r))
            return 0;
        if (r.type && cc_is_complex(r.type)) {
            double cre;
            double cim;
            if (!ce_read_complex_ref(&r, &cre, &cim))
                return 0;
            *out = cre;
            return 1;
        }
        if (r.type && cc_is_float(r.type)) {
            uint64_t u = 0;
            if (!ce_read_le(r.sym->ce_data, r.sym->ce_size, r.off,
                            r.type->size, &u))
                return 0;
            *out = (r.type->kind == TY_FLOAT)
                       ? ce_float_from_bits((unsigned int)u)
                       : ce_double_from_bits(u);
            return 1;
        }
        if (!ce_ref_int(&r, &iv, &uns))
            return 0;
        *out = uns ? (double)(uint64_t)iv : (double)iv;
        return 1;
    }
    case ND_CAST:
        if (n->lhs && n->lhs->type && cc_is_complex(n->lhs->type)) {
            double cre;
            double cim;
            if (!ce_eval_complex(cc, n->lhs, &cre, &cim))
                return 0;
            if (n->cast_ty && n->cast_ty->kind == TY_FLOAT)
                cre = (double)(float)cre;
            *out = cre;
            return 1;
        }
        if (n->cast_ty && n->cast_ty->kind == TY_FLOAT) {
            if (!ce_num(cc, n->lhs, &a))
                return 0;
            *out = (double)(float)a;
            return 1;
        }
        if (n->cast_ty && n->cast_ty->kind == TY_DOUBLE) {
            return ce_num(cc, n->lhs, out);
        }
        if (cc_eval_const(cc, n, &iv, &uns)) {
            *out = uns ? (double)(uint64_t)iv : (double)iv;
            return 1;
        }
        return 0;
    case ND_UN:
        if (n->op == OP_REAL || n->op == OP_IMAG) {
            double cre;
            double cim;
            if (!ce_eval_complex(cc, n->lhs, &cre, &cim))
                return 0;
            *out = (n->op == OP_REAL) ? cre : cim;
            return 1;
        }
        if (n->op != OP_NEG && n->op != OP_POS)
            break;
        if (!ce_num(cc, n->lhs, &a))
            return 0;
        *out = (n->op == OP_NEG) ? -a : a;
        return 1;
    case ND_BIN:
        if (n->op == OP_LAND || n->op == OP_LOR) {
            if (!ce_num(cc, n->lhs, &a) || !ce_num(cc, n->rhs, &b))
                return 0;
            *out = (n->op == OP_LAND) ? ((a != 0.0 && b != 0.0) ? 1.0 : 0.0)
                                      : ((a != 0.0 || b != 0.0) ? 1.0 : 0.0);
            return 1;
        }
        if (!ce_num(cc, n->lhs, &a) || !ce_num(cc, n->rhs, &b))
            return 0;
        switch (n->op) {
        case OP_ADD: *out = a + b; break;
        case OP_SUB: *out = a - b; break;
        case OP_MUL: *out = a * b; break;
        case OP_DIV: *out = a / b; break;
        case OP_EQ: *out = (a == b) ? 1.0 : 0.0; break;
        case OP_NE: *out = (a != b) ? 1.0 : 0.0; break;
        case OP_LT: *out = (a < b) ? 1.0 : 0.0; break;
        case OP_LE: *out = (a <= b) ? 1.0 : 0.0; break;
        case OP_GT: *out = (a > b) ? 1.0 : 0.0; break;
        case OP_GE: *out = (a >= b) ? 1.0 : 0.0; break;
        default: return 0;
        }
        return 1;
    case ND_COND:
        if (!cc_eval_const(cc, n->cond, &iv, &uns))
            return 0;
        return ce_eval_fp(cc, iv ? n->then : n->els, out);
    default:
        break;
    }

    if (cc_eval_const(cc, n, &iv, &uns)) {
        *out = uns ? (double)(uint64_t)iv : (double)iv;
        return 1;
    }
    return 0;
}

/* Public: floating-point value of a constexpr scalar / subobject chain or a
 * constant floating-point expression involving them. */
int cc_ce_eval_fp(CcState *cc, Node *n, double *out)
{
    return ce_eval_fp(cc, n, out);
}

/* ------------------------------------------------------------------ */
/* ISO C23 `_Complex` constant folding (M15d)                          */
/* ------------------------------------------------------------------ */

/* Read a complex constexpr subobject from its ce_data image. */
static int ce_read_complex_ref(const CeRef *r, double *re, double *im)
{
    int elem;
    uint64_t lo = 0;
    uint64_t hi = 0;

    if (!r || !r->sym || !r->sym->ce_data || !r->type || !re || !im)
        return 0;
    if (!cc_is_complex(r->type))
        return 0;
    elem = (r->type->kind == TY_CFLOAT) ? 4 : 8;
    if (!ce_read_le(r->sym->ce_data, r->sym->ce_size, r->off, elem, &lo))
        return 0;
    if (!ce_read_le(r->sym->ce_data, r->sym->ce_size, r->off + elem,
                    elem, &hi))
        return 0;
    if (elem == 4) {
        *re = ce_float_from_bits((unsigned int)lo);
        *im = ce_float_from_bits((unsigned int)hi);
    } else {
        *re = ce_double_from_bits(lo);
        *im = ce_double_from_bits(hi);
    }
    return 1;
}

static int ce_eval_complex(CcState *cc, Node *n, double *re, double *im);

static int ce_complex_num(CcState *cc, Node *n, double *re, double *im)
{
    if (!n || !re || !im)
        return 0;
    if (n->type && cc_is_complex(n->type))
        return ce_eval_complex(cc, n, re, im);
    if (n->type && cc_is_float(n->type)) {
        if (!ce_eval_fp(cc, n, re))
            return 0;
        *im = 0.0;
        return 1;
    }
    if (cc_eval_const_fp(cc, n, re)) {
        *im = 0.0;
        return 1;
    }
    return 0;
}

static int ce_eval_complex(CcState *cc, Node *n, double *re, double *im)
{
    if (!n || !re || !im)
        return 0;

    switch (n->kind) {
    case ND_COMPLEX: {
        double rr;
        double ri;
        double ir;
        double ii;
        if (!ce_complex_num(cc, n->lhs, &rr, &ri))
            return 0;
        if (!ce_complex_num(cc, n->rhs, &ir, &ii))
            return 0;
        (void)ri;
        (void)ii;
        *re = rr;
        *im = ir;
        if (n->type && n->type->kind == TY_CFLOAT) {
            *re = (double)(float)*re;
            *im = (double)(float)*im;
        }
        return 1;
    }
    case ND_VAR:
    case ND_MEMBER:
    case ND_INDEX: {
        CeRef r;
        if (!ce_ref(cc, n, &r))
            return 0;
        if (r.type && cc_is_complex(r.type))
            return ce_read_complex_ref(&r, re, im);
        if (ce_eval_fp(cc, n, re)) {
            *im = 0.0;
            return 1;
        }
        return 0;
    }
    case ND_CAST: {
        Type *to = n->cast_ty ? n->cast_ty : n->type;
        Type *from = n->lhs ? n->lhs->type : NULL;
        if (!to)
            return 0;
        if (cc_is_complex(from)) {
            if (!ce_eval_complex(cc, n->lhs, re, im))
                return 0;
        } else {
            if (!ce_complex_num(cc, n->lhs, re, im))
                return 0;
        }
        if (to->kind == TY_CFLOAT) {
            *re = (double)(float)*re;
            *im = (double)(float)*im;
        }
        return 1;
    }
    case ND_UN: {
        double ar;
        double ai;
        if (n->op == OP_REAL) {
            if (!ce_complex_num(cc, n->lhs, &ar, &ai))
                return 0;
            *re = ar;
            *im = 0.0;
            return 1;
        }
        if (n->op == OP_IMAG) {
            if (!ce_complex_num(cc, n->lhs, &ar, &ai))
                return 0;
            *re = ai;
            *im = 0.0;
            return 1;
        }
        if (n->op != OP_NEG && n->op != OP_POS)
            return 0;
        if (!ce_complex_num(cc, n->lhs, &ar, &ai))
            return 0;
        *re = (n->op == OP_NEG) ? -ar : ar;
        *im = (n->op == OP_NEG) ? -ai : ai;
        return 1;
    }
    case ND_BIN: {
        double ar;
        double ai;
        double br;
        double bi;
        if (n->op == OP_EQ || n->op == OP_NE) {
            int eq;
            if (!ce_complex_num(cc, n->lhs, &ar, &ai) ||
                !ce_complex_num(cc, n->rhs, &br, &bi))
                return 0;
            eq = (ar == br && ai == bi);
            *re = (n->op == OP_EQ) ? eq : !eq;
            *im = 0.0;
            return 1;
        }
        if (n->op != OP_ADD && n->op != OP_SUB && n->op != OP_MUL &&
            n->op != OP_DIV)
            return 0;
        if (!ce_complex_num(cc, n->lhs, &ar, &ai) ||
            !ce_complex_num(cc, n->rhs, &br, &bi))
            return 0;
        switch (n->op) {
        case OP_ADD:
            *re = ar + br;
            *im = ai + bi;
            break;
        case OP_SUB:
            *re = ar - br;
            *im = ai - bi;
            break;
        case OP_MUL:
            *re = ar * br - ai * bi;
            *im = ar * bi + ai * br;
            break;
        default:
            {
                double den = br * br + bi * bi;
                *re = (ar * br + ai * bi) / den;
                *im = (ai * br - ar * bi) / den;
            }
            break;
        }
        if (n->type && n->type->kind == TY_CFLOAT) {
            *re = (double)(float)*re;
            *im = (double)(float)*im;
        }
        return 1;
    }
    case ND_COND: {
        double cr;
        double ci;
        int cond;
        if (n->cond && n->cond->type && cc_is_complex(n->cond->type)) {
            if (!ce_eval_complex(cc, n->cond, &cr, &ci))
                return 0;
            cond = (cr != 0.0 || ci != 0.0);
        } else {
            int64_t c = 0;
            int uc = 0;
            if (!cc_eval_const(cc, n->cond, &c, &uc))
                return 0;
            cond = (c != 0);
        }
        return ce_eval_complex(cc, cond ? n->then : n->els, re, im);
    }
    case ND_COMMA:
        return ce_eval_complex(cc, n->rhs, re, im);
    default:
        break;
    }

    if (cc_eval_const_fp(cc, n, re)) {
        *im = 0.0;
        return 1;
    }
    return 0;
}

int cc_eval_const_complex(CcState *cc, Node *n, double *re, double *im)
{
    return ce_eval_complex(cc, n, re, im);
}

/* ------------------------------------------------------------------ */
/* Materializing the initializer into ce_data                          */
/* ------------------------------------------------------------------ */

static int ce_range_ok(int64_t v, int uns, Type *t)
{
    int bits;
    int tuns;

    if (!t)
        return 1;
    if (t->kind == TY_BOOL)
        return 1;
    if (t->kind == TY_BITINT) {
        if (!uns)
            return 1;           /* any signed value already fits its width */
        if (t->is_unsigned) {
            if (t->bitint_width >= 64)
                return 1;
            return (uint64_t)v <=
                   (((uint64_t)1 << t->bitint_width) - 1);
        }
        return 1;               /* signed targets mask in ce_fill */
    }
    if (t->kind == TY_ENUM && t->enum_under &&
        t->enum_under->kind == TY_BOOL)
        return 1;
    if (t->kind == TY_ENUM && !t->has_fixed_under) {
        bits = 32;
        tuns = 0;
    } else {
        bits = t->size * 8;
        tuns = t->is_unsigned ? 1 : 0;
    }
    if (bits <= 0 || bits > 64)
        return 1;

    if (tuns) {
        uint64_t max;
        if (bits == 64)
            return uns ? 1 : (v >= 0);
        max = ((uint64_t)1 << bits) - 1;
        if (uns)
            return (uint64_t)v <= max;
        return v >= 0 && (uint64_t)v <= max;
    }

    if (bits == 64) {
        if (uns)
            return (uint64_t)v <= (uint64_t)0x7FFFFFFFFFFFFFFFULL;
        return 1;
    }
    {
        int64_t max = ((int64_t)1 << (bits - 1)) - 1;
        int64_t min = -((int64_t)1 << (bits - 1));
        if (uns)
            return (uint64_t)v <= (uint64_t)max;
        return v >= min && v <= max;
    }
}

static int ce_write_bf(unsigned char *dst, int cap, int off, Member *m,
                       int64_t value)
{
    int ub;
    int width;
    uint64_t mask;
    uint64_t uv = (uint64_t)value;
    uint64_t cur = 0;
    int i;

    if (!m)
        return 0;
    ub = m->bf_unit_size;
    if (ub < 1)
        ub = 1;
    if (ub > 8)
        ub = 8;
    width = m->bit_width;
    if (width < 1 || width > 64)
        return 0;
    if (!ce_read_le(dst, cap, off, ub, &cur))
        return 0;
    if (m->type && m->type->kind == TY_BOOL)
        uv = (uv != 0) ? 1u : 0u;
    mask = (width >= 64) ? ~(uint64_t)0 : (((uint64_t)1 << width) - 1);
    cur &= ~(mask << m->bit_offset);
    cur |= (uv & mask) << m->bit_offset;
    for (i = 0; i < ub; i++)
        dst[off + i] = (unsigned char)((cur >> (8 * i)) & 0xFFu);
    return 1;
}

static int ce_fill(CcState *cc, unsigned char *dst, int cap, Type *ty,
                   InitItem *it, const char *file, int line, int col,
                   int depth)
{
    if (!it || !ty)
        return 1;
    if (depth > 64) {
        cc_error(cc, file, line, col,
                 "constexpr initializer nesting is too deep");
        return 0;
    }

    if (it->kind == INIT_LIST) {
        InitItem *c;
        int ok = 1;

        for (c = it->children; c; c = c->next) {
            Type *ct = (c->index >= 0) ? ce_child_type(ty, c->index) : ty;
            if (!ct)
                ct = ty;
            if (!ce_fill(cc, dst, cap, ct, c, file, line, col, depth + 1))
                ok = 0;
        }
        return ok;
    }

    if (it->offset < 0 || it->offset > cap) {
        cc_error(cc, file, line, col,
                 "constexpr initializer offset is out of range");
        return 0;
    }

    if (it->kind == INIT_STR) {
        int n = it->str ? it->str->len : it->str_len;
        int total = ty->size > 0 ? ty->size : cap - it->offset;
        int room = cap - it->offset;

        if (n > total)
            n = total;
        if (n > room)
            n = room;
        if (n > 0 && it->str && it->str->data)
            memcpy(dst + it->offset, it->str->data, (size_t)n);
        return 1;
    }

    if (it->kind == INIT_EXPR) {
        Node *e = it->expr;
        int64_t v = 0;
        int uns = 0;

        if (it->bf_member) {
            if (!e || !cc_eval_const(cc, e, &v, &uns)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer is not a constant expression");
                return 0;
            }
            if (!ce_write_bf(dst, cap, it->offset, it->bf_member, v)) {
                cc_error(cc, file, line, col,
                         "constexpr bit-field initializer is out of range");
                return 0;
            }
            return 1;
        }

        if (ty->kind == TY_PTR || ty->kind == TY_NULLPTR) {
            if (!e || !cc_eval_const(cc, e, &v, &uns) || v != 0) {
                cc_error(cc, file, line, col,
                         "constexpr pointer initializer must be a null "
                         "pointer constant");
                return 0;
            }
            if (!ce_write_le(dst, cap, it->offset, ty->size, 0)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer offset is out of range");
                return 0;
            }
            return 1;
        }

        if (cc_is_complex(ty)) {
            double cre = 0.0;
            double cim = 0.0;
            uint64_t bits;
            int elem = (ty->kind == TY_CFLOAT) ? 4 : 8;

            if (!e || !cc_eval_const_complex(cc, e, &cre, &cim)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer is not a constant expression");
                return 0;
            }
            if (elem == 4) {
                bits = (uint64_t)ce_float_bits(cre);
                if (!ce_write_le(dst, cap, it->offset, 4, bits))
                    goto cx_range;
                bits = (uint64_t)ce_float_bits(cim);
                if (!ce_write_le(dst, cap, it->offset + 4, 4, bits))
                    goto cx_range;
            } else {
                bits = ce_double_bits(cre);
                if (!ce_write_le(dst, cap, it->offset, 8, bits))
                    goto cx_range;
                bits = ce_double_bits(cim);
                if (!ce_write_le(dst, cap, it->offset + 8, 8, bits))
                    goto cx_range;
            }
            return 1;
        cx_range:
            cc_error(cc, file, line, col,
                     "constexpr initializer offset is out of range");
            return 0;
        }

        if (cc_is_float(ty)) {
            double d = 0.0;
            uint64_t bits;

            if (!e || !cc_eval_const_fp(cc, e, &d)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer is not a constant expression");
                return 0;
            }
            if (ty->kind == TY_FLOAT)
                bits = (uint64_t)ce_float_bits(d);
            else
                bits = ce_double_bits(d);
            if (!ce_write_le(dst, cap, it->offset, ty->size, bits)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer offset is out of range");
                return 0;
            }
            return 1;
        }

        if (ty->kind == TY_BITINT) {
            if (ty->bitint_width > 64) {
                uint32_t w[CC_BITINT_MAXWORDS];
                int wuns = 0;
                int nw;
                int wi;
                if (!e || !cc_eval_const_wide(cc, e, w, &wuns)) {
                    cc_error(cc, file, line, col,
                             "constexpr initializer is not a constant "
                             "expression");
                    return 0;
                }
                {
                    int sb = 0;
                    int su = 0;
                    ce_w_type_width(e->type, &sb, &su);
                    ce_w_extend(w, sb, su, ty->bitint_width);
                }
                ce_w_apply_type(w, ty, &wuns);
                nw = ce_w_nwords(ty->bitint_width);
                if (nw > CC_BITINT_MAXWORDS)
                    nw = CC_BITINT_MAXWORDS;
                if (it->offset < 0 || it->offset + ty->size > cap) {
                    cc_error(cc, file, line, col,
                             "constexpr initializer offset is out of range");
                    return 0;
                }
                for (wi = 0; wi < nw; wi++) {
                    int k;
                    uint32_t v = w[wi];
                    for (k = 0; k < 4; k++)
                        dst[it->offset + wi * 4 + k] =
                            (unsigned char)((v >> (8 * k)) & 0xFFu);
                }
                return 1;
            }
            {
                int wuns = 0;
                if (!e || !cc_eval_const(cc, e, &v, &uns)) {
                    cc_error(cc, file, line, col,
                             "constexpr initializer is not a constant "
                             "expression");
                    return 0;
                }
                if (!ce_range_ok(v, uns, ty)) {
                    cc_error(cc, file, line, col,
                             "constexpr initializer value is not "
                             "representable in the declared integer type");
                    return 0;
                }
                v = ce_cast_int(v, ty, &wuns);
                if (!ce_write_le(dst, cap, it->offset, ty->size,
                                 (uint64_t)v)) {
                    cc_error(cc, file, line, col,
                             "constexpr initializer offset is out of range");
                    return 0;
                }
                return 1;
            }
        }

        if (cc_is_integer(ty)) {
            if (!e || !cc_eval_const(cc, e, &v, &uns)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer is not a constant expression");
                return 0;
            }
            if (!ce_range_ok(v, uns, ty)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer value is not representable "
                         "in the declared integer type");
                return 0;
            }
            if (ty->kind == TY_BOOL ||
                (ty->kind == TY_ENUM && ty->enum_under &&
                 ty->enum_under->kind == TY_BOOL))
                v = (v != 0) ? 1 : 0;
            if (!ce_write_le(dst, cap, it->offset, ty->size, (uint64_t)v)) {
                cc_error(cc, file, line, col,
                         "constexpr initializer offset is out of range");
                return 0;
            }
            return 1;
        }

        if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
            CeRef r;
            int n = ty->size;

            if (!e || !ce_ref(cc, e, &r) || !r.sym || !r.sym->ce_data ||
                r.bf || !r.type || r.type->kind != ty->kind) {
                cc_error(cc, file, line, col,
                         "constexpr initializer is not a constant expression");
                return 0;
            }
            if (r.off < 0 || r.off + n > r.sym->ce_size ||
                it->offset < 0 || it->offset + n > cap) {
                cc_error(cc, file, line, col,
                         "constexpr aggregate copy is out of range");
                return 0;
            }
            memcpy(dst + it->offset, r.sym->ce_data + r.off, (size_t)n);
            return 1;
        }

        cc_error(cc, file, line, col,
                 "constexpr initializer is not a constant expression");
        return 0;
    }

    return 0;
}

int cc_ce_build(CcState *cc, Sym *s, const char *file, int line, int col)
{
    if (!cc || !s || !s->type)
        return 0;
    if (s->type->size <= 0) {
        cc_error(cc, file, line, col,
                 "constexpr object has an incomplete type");
        return 0;
    }
    if (!s->ce_data) {
        s->ce_data = (unsigned char *)cc_alloc(cc, s->type->size);
        s->ce_size = s->type->size;
        if (!s->ce_data) {
            cc_error(cc, file, line, col, "out of memory");
            return 0;
        }
    }

    if (s->str_init) {
        int n = s->str_init->len;
        if (n > s->ce_size)
            n = s->ce_size;
        if (n > 0 && s->str_init->data)
            memcpy(s->ce_data, s->str_init->data, (size_t)n);
        return 1;
    }

    if (!s->init) {
        cc_error(cc, file, line, col,
                 "constexpr object declaration requires an initializer");
        return 0;
    }
    return ce_fill(cc, s->ce_data, s->ce_size, s->type, s->init,
                   file, line, col, 0);
}
