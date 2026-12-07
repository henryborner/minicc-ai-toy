/* MiniOS MiniCC shared runtime - ISO C23 `_BitInt(N)` helpers (M10c).
 *
 * 100% original MIT code.  Every routine works on little-endian arrays of
 * 32-bit words holding at most 256 bits (eight words).  The canonical
 * representation keeps the value in its low `bits` bits with all higher
 * words zero, so `bits` is always the semantic (declared) width.
 *
 * The compiler emits cdecl calls to these exports for `_BitInt` widths above
 * 64; narrower widths are handled inline by codegen_x86.c / codegen_i64.c.
 */
#include <stdint.h>

#define BI_WORDS 8
#define BI_MAXWIDTH 256

int __bi_is_zero(const uint32_t *a, int bits);

static int bi_nwords(int bits)
{
    int n = (bits + 31) / 32;
    if (n < 1)
        n = 1;
    if (n > BI_WORDS)
        n = BI_WORDS;
    return n;
}

static uint32_t bi_topmask(int bits)
{
    int b = bits & 31;
    if (bits <= 0)
        return 0;
    if (b == 0)
        return 0xFFFFFFFFu;
    return ((uint32_t)1 << b) - 1u;
}

static void bi_copy(uint32_t *d, const uint32_t *s, int n)
{
    int i;
    for (i = 0; i < n; i++)
        d[i] = s[i];
}

static int bi_bit(const uint32_t *w, int i)
{
    if (i < 0 || i >= BI_MAXWIDTH)
        return 0;
    return (int)((w[i >> 5] >> (i & 31)) & 1u);
}

static void bi_setbit(uint32_t *w, int i)
{
    if (i < 0 || i >= BI_MAXWIDTH)
        return;
    w[i >> 5] |= (uint32_t)1 << (i & 31);
}

static void bi_zero(uint32_t *w, int n)
{
    int i;
    for (i = 0; i < n; i++)
        w[i] = 0;
}

static void bi_neg_words(uint32_t *w, int n)
{
    uint64_t carry = 1;
    int i;
    for (i = 0; i < n; i++) {
        uint64_t t = (uint64_t)(~w[i]) + carry;
        w[i] = (uint32_t)t;
        carry = t >> 32;
    }
}

static int bi_cmp_words(const uint32_t *a, const uint32_t *b, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

/* Mask the top word so exactly `bits` significant bits remain.  Signed
 * values also sign-extend bit `bits-1` through the rest of the top word so
 * the canonical register/word image matches the i386 codegen convention. */
void __bi_norm(uint32_t *d, int bits, int uns)
{
    int nw;
    int topbit;

    if (!d)
        return;
    if (bits <= 0) {
        bi_zero(d, BI_WORDS);
        return;
    }
    nw = bi_nwords(bits);
    topbit = bits & 31;
    if (topbit == 0)
        return;                 /* full 32-bit top word: nothing to mask */
    if (!uns && (d[nw - 1] & ((uint32_t)1 << (topbit - 1))))
        d[nw - 1] |= ~bi_topmask(bits);
    else
        d[nw - 1] &= bi_topmask(bits);
}

/* d = (hi:lo) converted to `bits` bits, sign- or zero-extended as needed. */
void __bi_from_i64(uint32_t *d, int bits, int uns, uint32_t lo,
                   uint32_t hi, int src_uns)
{
    int nw;
    int i;
    uint32_t fill;

    if (!d)
        return;
    nw = bi_nwords(bits);
    d[0] = lo;
    if (nw > 1)
        d[1] = hi;
    fill = (!src_uns && (hi & 0x80000000u)) ? 0xFFFFFFFFu : 0u;
    for (i = 2; i < nw; i++)
        d[i] = fill;
    __bi_norm(d, bits, uns);
}

/* d = trunc(ieee754_double(hi:lo)) converted to `bits` bits (signed/unsigned).
 * Pure integer bit-unpacking avoids x87 rounding-mode dependencies and handles
 * magnitudes well beyond 2^64 (up to BI_MAXWIDTH). */
void __bi_from_f64(uint32_t *d, int bits, int uns, uint32_t lo, uint32_t hi)
{
    int nw;
    int sign;
    int raw_exp;
    int exp;
    int sh;
    uint64_t mant;

    if (!d)
        return;
    nw = bi_nwords(bits);
    bi_zero(d, nw);
    sign = (int)((hi >> 31) & 1u);
    raw_exp = (int)((hi >> 20) & 0x7FFu);
    if (raw_exp == 0 || raw_exp == 0x7FF)
        return;
    exp = raw_exp - 1023;
    if (exp < 0)
        return;
    mant = ((uint64_t)(hi & 0x000FFFFFu) << 32) | (uint64_t)lo | (1ULL << 52);
    sh = exp - 52;
    if (sh <= 0) {
        uint64_t v = mant >> (-sh);
        d[0] = (uint32_t)v;
        if (nw > 1)
            d[1] = (uint32_t)(v >> 32);
    } else {
        int wi = sh >> 5;
        int bo = sh & 31;
        uint32_t m0 = (uint32_t)mant;
        uint32_t m1 = (uint32_t)(mant >> 32);
        if (bo == 0) {
            if (wi < nw)
                d[wi] = m0;
            if (wi + 1 < nw)
                d[wi + 1] = m1;
        } else {
            if (wi < nw)
                d[wi] = m0 << bo;
            if (wi + 1 < nw)
                d[wi + 1] = (m0 >> (32 - bo)) | (m1 << bo);
            if (wi + 2 < nw)
                d[wi + 2] = m1 >> (32 - bo);
        }
    }
    if (sign)
        bi_neg_words(d, nw);
    __bi_norm(d, bits, uns);
}

/* d = s converted from (sbits, suns) to (dbits, duns). */
void __bi_from_bi(uint32_t *d, int dbits, int duns, const uint32_t *s,
                  int sbits, int suns)
{
    int dn;
    int sn;
    int i;

    if (!d || !s)
        return;
    dn = bi_nwords(dbits);
    sn = bi_nwords(sbits);
    for (i = 0; i < dn; i++)
        d[i] = (i < sn) ? s[i] : 0;
    if (!suns && dbits > sbits) {
        int sb = sbits - 1;
        int sw = sb >> 5;
        int sbit = sb & 31;
        uint32_t keep = (sbit >= 31)
                            ? 0xFFFFFFFFu
                            : (((uint32_t)1 << (sbit + 1)) - 1u);
        uint32_t fill = ((s[sw] >> sbit) & 1u) ? 0xFFFFFFFFu : 0u;
        d[sw] = (d[sw] & keep) | (fill & ~keep);
        for (i = sw + 1; i < dn; i++)
            d[i] = fill;
    }
    __bi_norm(d, dbits, duns);
}

void __bi_add(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits,
              int uns)
{
    uint32_t tmp[BI_WORDS];
    uint64_t carry = 0;
    int nw = bi_nwords(bits);
    int i;

    for (i = 0; i < nw; i++) {
        uint64_t t = (uint64_t)a[i] + (uint64_t)b[i] + carry;
        tmp[i] = (uint32_t)t;
        carry = t >> 32;
    }
    bi_copy(d, tmp, nw);
    __bi_norm(d, bits, uns);
}

void __bi_sub(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits,
              int uns)
{
    uint32_t tmp[BI_WORDS];
    uint64_t borrow = 0;
    int nw = bi_nwords(bits);
    int i;

    for (i = 0; i < nw; i++) {
        uint64_t av = (uint64_t)a[i];
        uint64_t bv = (uint64_t)b[i] + borrow;
        tmp[i] = (uint32_t)(av - bv);
        borrow = (av < bv) ? 1u : 0u;
    }
    bi_copy(d, tmp, nw);
    __bi_norm(d, bits, uns);
}

void __bi_neg(uint32_t *d, const uint32_t *a, int bits, int uns)
{
    uint32_t tmp[BI_WORDS];
    int nw = bi_nwords(bits);

    bi_copy(tmp, a, nw);
    bi_neg_words(tmp, nw);
    bi_copy(d, tmp, nw);
    __bi_norm(d, bits, uns);
}

void __bi_mul(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits,
              int uns)
{
    uint32_t tmp[BI_WORDS];
    int nw = bi_nwords(bits);
    int i;
    int j;

    bi_zero(tmp, BI_WORDS);
    for (i = 0; i < nw; i++) {
        uint64_t carry = 0;
        for (j = 0; i + j < nw; j++) {
            uint64_t t = (uint64_t)a[i] * (uint64_t)b[j] +
                         (uint64_t)tmp[i + j] + carry;
            tmp[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
    }
    bi_copy(d, tmp, nw);
    __bi_norm(d, bits, uns);
}

void __bi_divmod(uint32_t *q, uint32_t *r, const uint32_t *a,
                 const uint32_t *b, int bits, int uns)
{
    uint32_t A[BI_WORDS];
    uint32_t B[BI_WORDS];
    uint32_t Q[BI_WORDS];
    uint32_t R[BI_WORDS];
    uint32_t rem[BI_WORDS];
    int negA = 0;
    int negB = 0;
    int nw = bi_nwords(bits);
    int i;

    bi_copy(A, a, nw);
    bi_copy(B, b, nw);
    if (!uns) {
        if (bi_bit(A, bits - 1)) {
            negA = 1;
            bi_neg_words(A, nw);
        }
        if (bi_bit(B, bits - 1)) {
            negB = 1;
            bi_neg_words(B, nw);
        }
    }
    __bi_norm(A, bits, 1);
    __bi_norm(B, bits, 1);
    bi_zero(Q, nw);
    bi_zero(R, nw);
    bi_zero(rem, nw);
    if (!__bi_is_zero(B, bits)) {
        for (i = bits - 1; i >= 0; i--) {
            int k;
            for (k = nw - 1; k > 0; k--)
                rem[k] = (rem[k] << 1) | (rem[k - 1] >> 31);
            rem[0] = (rem[0] << 1) | (uint32_t)bi_bit(A, i);
            rem[nw - 1] &= bi_topmask(bits);
            if (bi_cmp_words(rem, B, nw) >= 0) {
                uint64_t borrow = 0;
                for (k = 0; k < nw; k++) {
                    uint64_t av = (uint64_t)rem[k];
                    uint64_t bv = (uint64_t)B[k] + borrow;
                    rem[k] = (uint32_t)(av - bv);
                    borrow = (av < bv) ? 1u : 0u;
                }
                bi_setbit(Q, i);
            }
        }
        bi_copy(R, rem, nw);
    }
    if (!uns) {
        if (negA != negB)
            bi_neg_words(Q, nw);
        if (negA)
            bi_neg_words(R, nw);
    }
    __bi_norm(Q, bits, uns);
    __bi_norm(R, bits, uns);
    if (q)
        bi_copy(q, Q, nw);
    if (r)
        bi_copy(r, R, nw);
}

void __bi_and(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits,
              int uns)
{
    int nw = bi_nwords(bits);
    int i;
    for (i = 0; i < nw; i++)
        d[i] = a[i] & b[i];
    __bi_norm(d, bits, uns);
}

void __bi_or(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits,
             int uns)
{
    int nw = bi_nwords(bits);
    int i;
    for (i = 0; i < nw; i++)
        d[i] = a[i] | b[i];
    __bi_norm(d, bits, uns);
}

void __bi_xor(uint32_t *d, const uint32_t *a, const uint32_t *b, int bits,
              int uns)
{
    int nw = bi_nwords(bits);
    int i;
    for (i = 0; i < nw; i++)
        d[i] = a[i] ^ b[i];
    __bi_norm(d, bits, uns);
}

void __bi_not(uint32_t *d, const uint32_t *a, int bits, int uns)
{
    int nw = bi_nwords(bits);
    int i;
    for (i = 0; i < nw; i++)
        d[i] = ~a[i];
    __bi_norm(d, bits, uns);
}

void __bi_shl(uint32_t *d, const uint32_t *a, int shift, int bits, int uns)
{
    uint32_t tmp[BI_WORDS];
    int nw = bi_nwords(bits);
    int i;

    (void)uns;
    bi_zero(tmp, nw);
    if (shift < 0)
        shift = 0;
    for (i = 0; i < bits && i < BI_MAXWIDTH; i++) {
        int src = i - shift;
        if (src >= 0 && src < bits && bi_bit(a, src))
            bi_setbit(tmp, i);
    }
    bi_copy(d, tmp, nw);
    __bi_norm(d, bits, uns);
}

void __bi_shr(uint32_t *d, const uint32_t *a, int shift, int bits, int uns)
{
    uint32_t tmp[BI_WORDS];
    int sign = (!uns && bits > 0) ? bi_bit(a, bits - 1) : 0;
    int nw = bi_nwords(bits);
    int i;

    bi_zero(tmp, nw);
    if (shift < 0)
        shift = 0;
    for (i = 0; i < bits && i < BI_MAXWIDTH; i++) {
        int src = i + shift;
        int bit = (src < bits) ? bi_bit(a, src) : sign;
        if (bit)
            bi_setbit(tmp, i);
    }
    bi_copy(d, tmp, nw);
    __bi_norm(d, bits, uns);
}

int __bi_cmp(const uint32_t *a, const uint32_t *b, int bits, int uns)
{
    int nw = bi_nwords(bits);
    int i;

    if (!uns && bits > 0) {
        int sa = bi_bit(a, bits - 1);
        int sb = bi_bit(b, bits - 1);
        if (sa != sb)
            return sa ? -1 : 1;
    }
    for (i = nw - 1; i >= 0; i--) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

int __bi_is_zero(const uint32_t *a, int bits)
{
    int nw = bi_nwords(bits);
    int i;
    for (i = 0; i < nw; i++) {
        if (a[i])
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* ISO C23 <stdckdint.h> checked integer arithmetic (M10d)                    */
/* ------------------------------------------------------------------------- */
/* i386 has no 128-bit integer type, so the exact infinite-precision result  */
/* is computed in sign-magnitude form with four 32-bit magnitude limbs.      */
/* Operands arrive as sign- or zero-extended 64-bit pairs; the mathematical  */
/* magnitude never exceeds 2^64-1 and a product never exceeds 2^128-1.       */

#define CKD_ADD 0
#define CKD_SUB 1
#define CKD_MUL 2

typedef struct CkdMag {
    uint32_t w[4];
} CkdMag;

static void ckd_load(CkdMag *r, uint64_t v)
{
    r->w[0] = (uint32_t)v;
    r->w[1] = (uint32_t)(v >> 32);
    r->w[2] = 0;
    r->w[3] = 0;
}

static uint64_t ckd_low64(const CkdMag *a)
{
    return (uint64_t)a->w[0] | ((uint64_t)a->w[1] << 32);
}

static int ckd_is_zero(const CkdMag *a)
{
    return a->w[0] == 0 && a->w[1] == 0 && a->w[2] == 0 && a->w[3] == 0;
}

static int ckd_cmp(const CkdMag *a, const CkdMag *b)
{
    int i;
    for (i = 3; i >= 0; i--) {
        if (a->w[i] != b->w[i])
            return a->w[i] < b->w[i] ? -1 : 1;
    }
    return 0;
}

static void ckd_add_mag(CkdMag *r, const CkdMag *a, const CkdMag *b)
{
    uint64_t carry = 0;
    int i;
    for (i = 0; i < 4; i++) {
        uint64_t t = (uint64_t)a->w[i] + (uint64_t)b->w[i] + carry;
        r->w[i] = (uint32_t)t;
        carry = t >> 32;
    }
}

/* r = a - b, requires a >= b. */
static void ckd_sub_mag(CkdMag *r, const CkdMag *a, const CkdMag *b)
{
    uint64_t borrow = 0;
    int i;
    for (i = 0; i < 4; i++) {
        uint64_t av = (uint64_t)a->w[i];
        uint64_t bv = (uint64_t)b->w[i] + borrow;
        r->w[i] = (uint32_t)(av - bv);
        borrow = (av < bv) ? 1u : 0u;
    }
}

/* r = a * b as an exact 128-bit unsigned product (four 32-bit limbs). */
static void ckd_mul_mag(CkdMag *r, uint64_t a, uint64_t b)
{
    uint64_t al = a & 0xFFFFFFFFu;
    uint64_t ah = a >> 32;
    uint64_t bl = b & 0xFFFFFFFFu;
    uint64_t bh = b >> 32;
    uint64_t p0 = al * bl;
    uint64_t p1 = al * bh;
    uint64_t p2 = ah * bl;
    uint64_t p3 = ah * bh;
    uint64_t t;

    r->w[0] = (uint32_t)p0;
    t = (p0 >> 32) + (p1 & 0xFFFFFFFFu) + (p2 & 0xFFFFFFFFu);
    r->w[1] = (uint32_t)t;
    t = (t >> 32) + (p1 >> 32) + (p2 >> 32) + (p3 & 0xFFFFFFFFu);
    r->w[2] = (uint32_t)t;
    r->w[3] = (uint32_t)((t >> 32) + (p3 >> 32));
}

/* Decompose a sign- or zero-extended 64-bit operand into sign + magnitude. */
static int ckd_operand(uint32_t lo, uint32_t hi, int uns, CkdMag *mag)
{
    uint64_t v = (uint64_t)lo | ((uint64_t)hi << 32);

    if (!uns && (v & 0x8000000000000000ULL) != 0) {
        ckd_load(mag, (uint64_t)0 - v);
        return 1;
    }
    ckd_load(mag, v);
    return 0;
}

/* int __ckd_op(int op, void *res, int rbytes, int runs,
               uint32_t alo, uint32_t ahi, int auns,
               uint32_t blo, uint32_t bhi, int buns);

   Stores the exact result truncated to `rbytes` little-endian bytes in *res
   and returns non-zero iff the infinite-precision result is not representable
   in the target type. */
int __ckd_op(int op, void *res, int rbytes, int runs,
             uint32_t alo, uint32_t ahi, int auns,
             uint32_t blo, uint32_t bhi, int buns)
{
    CkdMag am;
    CkdMag bm;
    CkdMag rm;
    CkdMag limit;
    int aneg;
    int bneg;
    int rneg;
    int overflow;
    uint64_t maxpos;
    uint64_t low;
    uint8_t *p;
    int i;

    if (!res)
        return 0;

    aneg = ckd_operand(alo, ahi, auns, &am);
    bneg = ckd_operand(blo, bhi, buns, &bm);
    if (ckd_is_zero(&am))
        aneg = 0;
    if (ckd_is_zero(&bm))
        bneg = 0;

    if (op == CKD_MUL) {
        ckd_mul_mag(&rm, ckd_low64(&am), ckd_low64(&bm));
        rneg = aneg ^ bneg;
    } else {
        if (op == CKD_SUB)
            bneg = ckd_is_zero(&bm) ? 0 : !bneg;
        if (aneg == bneg) {
            ckd_add_mag(&rm, &am, &bm);
            rneg = aneg;
        } else if (ckd_cmp(&am, &bm) >= 0) {
            ckd_sub_mag(&rm, &am, &bm);
            rneg = aneg;
        } else {
            ckd_sub_mag(&rm, &bm, &am);
            rneg = bneg;
        }
    }
    if (ckd_is_zero(&rm))
        rneg = 0;

    if (rbytes == 1)
        maxpos = runs ? 0xFFu : 0x7Fu;
    else if (rbytes == 2)
        maxpos = runs ? 0xFFFFu : 0x7FFFu;
    else if (rbytes == 4)
        maxpos = runs ? 0xFFFFFFFFu : 0x7FFFFFFFu;
    else
        maxpos = runs ? 0xFFFFFFFFFFFFFFFFULL : 0x7FFFFFFFFFFFFFFFULL;

    ckd_load(&limit, maxpos);
    if (rneg) {
        if (runs) {
            overflow = 1;       /* a negative value never fits an unsigned type */
        } else {
            /* The most negative magnitude is maxpos + 1. */
            limit.w[0]++;
            if (limit.w[0] == 0)
                limit.w[1]++;
            overflow = ckd_cmp(&rm, &limit) > 0;
        }
    } else {
        overflow = ckd_cmp(&rm, &limit) > 0;
    }

    /* Store the low `rbytes` bytes of the two's-complement representation. */
    low = ckd_low64(&rm);
    if (rneg)
        low = (uint64_t)0 - low;
    p = (uint8_t *)res;
    for (i = 0; i < rbytes && i < 8; i++)
        p[i] = (uint8_t)(low >> (i * 8));

    return overflow ? 1 : 0;
}

