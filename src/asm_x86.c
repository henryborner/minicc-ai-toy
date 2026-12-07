/* MiniCC GNU inline / top-level assembly backend - Milestone M19b.
 *
 * 100% original MIT code.  One table-driven dual-syntax (AT&T and Intel)
 * i386/i586 + x87 assembler serves both GNU extended inline assembly and
 * file-scope `asm("...")` / standalone `.s` / `.S` input.  The encoder is
 * deliberately compact: instruction families share opcode tables and the
 * ModRM/SIB/relocation emitter is written once.
 */
#include "minicc.h"
#include "codegen_x86.h"
#include "codegen_internal.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Canonical operand representation                                    */
/* ------------------------------------------------------------------ */

enum {
    AOP_NONE = 0,
    AOP_REG,        /* GPR, width 1/2/4 */
    AOP_R8H,        /* ah/ch/dh/bh */
    AOP_SEG,        /* es/cs/ss/ds/fs/gs */
    AOP_CR,
    AOP_DR,
    AOP_ST,         /* st(0)..st(7) */
    AOP_IMM,
    AOP_MEM,
    AOP_BRANCH
};

typedef struct AOp {
    int kind;
    int reg;            /* register index / segment / cr / dr / st */
    int width;          /* 0 unknown, else 1,2,4,6,8,10 */
    int seg;            /* memory segment override -1..5 */
    int base;           /* memory base register -1..7 */
    int index;          /* memory index register -1..7 */
    int scale;          /* 1/2/4/8 */
    int disp;           /* immediate value / displacement / branch addend */
    const char *sym;    /* symbol or label name (arena-owned when fixed) */
    int indirect;       /* `*op` in AT&T or a bracket in Intel */
    int num;            /* numeric local label number or -1 */
    int dir;            /* 'f' or 'b' for numeric labels */
    int goto_idx;       /* `asm goto` label index or -1 */
} AOp;

typedef struct AsmLabel {
    const char *name;   /* NULL for numeric labels */
    int num;
    int sec;
    int off;
    int seq;
    struct AsmLabel *next;
} AsmLabel;

typedef struct AsmFix {
    int patch_sec;
    int patch_off;
    int kind;           /* CG_FIX_ABS32 / CG_FIX_REL32 / ASM_FIX_REL8 */
    const char *name;   /* external or local symbol name (may be NULL) */
    int num;
    int dir;
    int seq;
    int addend;
    struct AsmFix *next;
} AsmFix;

enum { ASM_FIX_REL8 = 2 };

typedef struct AsmEqu {
    const char *name;
    int64_t value;
    struct AsmEqu *next;
} AsmEqu;

typedef struct AsmTopSym {
    char *name;
    Sym *sym;
    int is_global;
    int typed;          /* an explicit `.type` was seen */
    struct AsmTopSym *next;
} AsmTopSym;

typedef struct AsmCtx {
    CgGen *g;
    Node *n;
    int top;
    int sec;
    int intel;
    int prefix;
    int id;
    int seq;
    int tramp[30];
    int ngoto;
    AsmLabel *labs;
    AsmFix *fixes;
    AsmEqu *equs;
    AsmTopSym **topsyms;
} AsmCtx;

static int asm_ws(int c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static char *asm_trim(char *s)
{
    int n;

    while (*s && asm_ws((unsigned char)*s))
        s++;
    n = (int)strlen(s);
    while (n > 0 && asm_ws((unsigned char)s[n - 1]))
        s[--n] = 0;
    return s;
}

static int asm_isalpha(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           c == '_' || c == '.' || c == '$';
}

static int asm_isalnum(int c)
{
    return asm_isalpha(c) || (c >= '0' && c <= '9');
}

static void asm_op_init(AOp *op)
{
    memset(op, 0, sizeof(*op));
    op->kind = AOP_NONE;
    op->seg = -1;
    op->base = -1;
    op->index = -1;
    op->scale = 1;
    op->num = -1;
    op->goto_idx = -1;
}

/* ------------------------------------------------------------------ */
/* Emission helpers                                                    */
/* ------------------------------------------------------------------ */

static void a_emit(AsmCtx *c, unsigned int v)
{
    cg_emit_sec8(c->g, c->sec, v & 0xFFu);
}

static void a_emit16(AsmCtx *c, unsigned int v)
{
    a_emit(c, v);
    a_emit(c, v >> 8);
}

static void a_emit32(AsmCtx *c, unsigned int v)
{
    a_emit(c, v);
    a_emit(c, v >> 8);
    a_emit(c, v >> 16);
    a_emit(c, v >> 24);
}

static int a_off(AsmCtx *c)
{
    return cg_sec_len(c->g, c->sec);
}

static Buf *asm_sec_buf(CgGen *g, int sec)
{
    if (!g || !g->out)
        return NULL;
    switch (sec) {
    case CG_SEC_RODATA: return &g->out->rodata;
    case CG_SEC_DATA:   return &g->out->data;
    case CG_SEC_TEXT:
    default:            return &g->out->text;
    }
}

static void asm_patch_byte(CgGen *g, int sec, int off, unsigned int v)
{
    Buf *b = asm_sec_buf(g, sec);
    if (b && b->data && off >= 0 && off < b->len)
        b->data[off] = (char)(v & 0xFFu);
}

static void asm_patch32(CgGen *g, int sec, int off, unsigned int v)
{
    asm_patch_byte(g, sec, off, v);
    asm_patch_byte(g, sec, off + 1, v >> 8);
    asm_patch_byte(g, sec, off + 2, v >> 16);
    asm_patch_byte(g, sec, off + 3, v >> 24);
}

/* ------------------------------------------------------------------ */
/* Numeric literals and symbol-aware integer expressions                */
/* ------------------------------------------------------------------ */

static int asm_scan_num(const char *s, int *used, int64_t *out)
{
    int i = 0;
    int base = 10;
    int any = 0;
    int64_t v = 0;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        i = 2;
    } else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
        base = 2;
        i = 2;
    } else if (s[0] == '0' && s[1] && s[1] != 'x' && s[1] != 'X') {
        base = 8;
        i = 1;
    }
    while (s[i]) {
        int ch = (unsigned char)s[i];
        int d;
        if (ch >= '0' && ch <= '9')
            d = ch - '0';
        else if (ch >= 'a' && ch <= 'f')
            d = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F')
            d = ch - 'A' + 10;
        else
            break;
        if (d >= base)
            break;
        v = v * base + d;
        any = 1;
        i++;
    }
    if (!any)
        return 0;
    while (s[i] == 'u' || s[i] == 'U' || s[i] == 'l' || s[i] == 'L')
        i++;
    if (used)
        *used = i;
    *out = v;
    return 1;
}

typedef struct AsmExpr {
    AsmCtx *c;
    const char *p;
    int ok;
    int permit_sym;
    const char *sym;
} AsmExpr;

static int64_t an_cond(AsmExpr *e);

static void an_ws(AsmExpr *e)
{
    while (*e->p == ' ' || *e->p == '\t')
        e->p++;
}

static AsmEqu *asm_find_equ(AsmCtx *c, const char *name)
{
    AsmEqu *q;
    for (q = c ? c->equs : NULL; q; q = q->next)
        if (strcmp(q->name, name) == 0)
            return q;
    return NULL;
}

static int64_t an_primary(AsmExpr *e)
{
    int64_t v = 0;

    an_ws(e);
    if (*e->p == '(') {
        e->p++;
        v = an_cond(e);
        an_ws(e);
        if (*e->p == ')')
            e->p++;
        else
            e->ok = 0;
        return v;
    }
    if (*e->p == '\'') {
        int ch;
        e->p++;
        ch = (unsigned char)*e->p++;
        if (ch == '\\' && *e->p) {
            int x = (unsigned char)*e->p++;
            switch (x) {
            case 'n': ch = '\n'; break;
            case 'r': ch = '\r'; break;
            case 't': ch = '\t'; break;
            case 'b': ch = '\b'; break;
            case 'f': ch = '\f'; break;
            case 'v': ch = '\v'; break;
            case 'a': ch = 7; break;
            case '0': ch = 0; break;
            case 'x': {
                int hv = 0;
                int k = 0;
                while (k < 2 && *e->p) {
                    int h = (unsigned char)*e->p;
                    int d;
                    if (h >= '0' && h <= '9') d = h - '0';
                    else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                    else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                    else break;
                    hv = hv * 16 + d;
                    e->p++;
                    k++;
                }
                ch = hv;
                break;
            }
            default: ch = x; break;
            }
        }
        if (*e->p == '\'')
            e->p++;
        return ch;
    }
    {
        int used = 0;
        if (asm_scan_num(e->p, &used, &v)) {
            e->p += used;
            return v;
        }
    }
    if (asm_isalpha((unsigned char)*e->p) ||
        (*e->p >= '0' && *e->p <= '9')) {
        const char *start = e->p;
        char name[256];
        int n = 0;
        AsmEqu *q;

        while (asm_isalnum((unsigned char)*e->p)) {
            if (n < (int)sizeof(name) - 1)
                name[n++] = *e->p;
            e->p++;
        }
        name[n] = 0;
        q = asm_find_equ(e->c, name);
        if (q)
            return q->value;
        if (e->permit_sym && !e->sym) {
            e->sym = start;
            return 0;
        }
        e->ok = 0;
        return 0;
    }
    e->ok = 0;
    if (*e->p)
        e->p++;
    return 0;
}

static int64_t an_unary(AsmExpr *e)
{
    an_ws(e);
    if (*e->p == '~') {
        e->p++;
        return ~an_unary(e);
    }
    if (*e->p == '!') {
        e->p++;
        return !an_unary(e);
    }
    if (*e->p == '-') {
        e->p++;
        return -an_unary(e);
    }
    if (*e->p == '+') {
        e->p++;
        return an_unary(e);
    }
    return an_primary(e);
}

static int64_t an_mul(AsmExpr *e)
{
    int64_t v = an_unary(e);
    for (;;) {
        an_ws(e);
        if (*e->p == '*') {
            e->p++;
            v *= an_unary(e);
            if (e->sym)
                e->ok = 0;
        } else if (*e->p == '/') {
            int64_t r;
            e->p++;
            r = an_unary(e);
            v = r ? v / r : 0;
            if (e->sym)
                e->ok = 0;
        } else if (*e->p == '%') {
            int64_t r;
            e->p++;
            r = an_unary(e);
            v = r ? v % r : 0;
            if (e->sym)
                e->ok = 0;
        } else {
            return v;
        }
    }
}

static int64_t an_add(AsmExpr *e)
{
    int64_t v = an_mul(e);
    for (;;) {
        an_ws(e);
        if (*e->p == '+') {
            e->p++;
            v += an_mul(e);
        } else if (*e->p == '-' && e->p[1] != '>') {
            e->p++;
            v -= an_mul(e);
        } else {
            return v;
        }
    }
}

static int64_t an_shift(AsmExpr *e)
{
    int64_t v = an_add(e);
    for (;;) {
        an_ws(e);
        if (e->p[0] == '<' && e->p[1] == '<') {
            e->p += 2;
            v <<= (an_add(e) & 31);
            if (e->sym)
                e->ok = 0;
        } else if (e->p[0] == '>' && e->p[1] == '>') {
            e->p += 2;
            v >>= (an_add(e) & 31);
            if (e->sym)
                e->ok = 0;
        } else {
            return v;
        }
    }
}

static int64_t an_band(AsmExpr *e)
{
    int64_t v = an_shift(e);
    for (;;) {
        an_ws(e);
        if (*e->p == '&' && e->p[1] != '&') {
            e->p++;
            v &= an_shift(e);
            if (e->sym)
                e->ok = 0;
        } else if (*e->p == '^') {
            e->p++;
            v ^= an_shift(e);
            if (e->sym)
                e->ok = 0;
        } else if (*e->p == '|' && e->p[1] != '|') {
            e->p++;
            v |= an_shift(e);
            if (e->sym)
                e->ok = 0;
        } else {
            return v;
        }
    }
}

static int64_t an_cond(AsmExpr *e)
{
    return an_band(e);
}

static int asm_eval_sym(AsmCtx *c, const char *s, int64_t *out,
                        const char **sym, int permit_sym)
{
    AsmExpr e;
    int64_t v;

    e.c = c;
    e.p = s;
    e.ok = 1;
    e.permit_sym = permit_sym;
    e.sym = NULL;
    v = an_cond(&e);
    an_ws(&e);
    if (!e.ok || *e.p)
        return 0;
    *out = v;
    if (sym)
        *sym = e.sym;
    return 1;
}

/* Numeric local label spelling: `12f` / `7b`, nothing else. */
static int asm_label_ref(const char *s, int *num, int *dir)
{
    int v = 0;
    int n = 0;

    while (s[n] >= '0' && s[n] <= '9') {
        v = v * 10 + (s[n] - '0');
        n++;
    }
    if (n == 0)
        return 0;
    if ((s[n] == 'f' || s[n] == 'b') && s[n + 1] == 0) {
        *num = v;
        *dir = s[n];
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

static const char *const asm_r32n[8] = {
    "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"
};
static const char *const asm_r16n[8] = {
    "ax", "cx", "dx", "bx", "sp", "bp", "si", "di"
};
static const char *const asm_r8n[8] = {
    "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"
};
static const char *const asm_segn[6] = {
    "es", "cs", "ss", "ds", "fs", "gs"
};

static int asm_prefix_match(const char *s, int len, const char *name)
{
    return (int)strlen(name) == len && strncmp(s, name, (size_t)len) == 0;
}

/* Decode a bare register name (no '%'), returns kind/reg/width. */
static int asm_reg_name(const char *s, int len, int *kind, int *reg,
                        int *width)
{
    int i;

    for (i = 0; i < 8; i++) {
        if (asm_prefix_match(s, len, asm_r32n[i])) {
            *kind = AOP_REG;
            *reg = i;
            *width = 4;
            return 1;
        }
        if (asm_prefix_match(s, len, asm_r16n[i])) {
            *kind = AOP_REG;
            *reg = i;
            *width = 2;
            return 1;
        }
        if (asm_prefix_match(s, len, asm_r8n[i])) {
            *kind = i >= 4 ? AOP_R8H : AOP_REG;
            *reg = i;
            *width = 1;
            return 1;
        }
    }
    for (i = 0; i < 6; i++) {
        if (asm_prefix_match(s, len, asm_segn[i])) {
            *kind = AOP_SEG;
            *reg = i;
            *width = 2;
            return 1;
        }
    }
    if (len == 3 && s[0] == 'c' && s[1] == 'r' && s[2] >= '0' && s[2] <= '7') {
        *kind = AOP_CR;
        *reg = s[2] - '0';
        *width = 4;
        return 1;
    }
    if (len == 3 && s[0] == 'd' && s[1] == 'r' && s[2] >= '0' && s[2] <= '7') {
        *kind = AOP_DR;
        *reg = s[2] - '0';
        *width = 4;
        return 1;
    }
    if (len == 2 && s[0] == 's' && s[1] == 't') {
        *kind = AOP_ST;
        *reg = 0;
        *width = 10;
        return 1;
    }
    return 0;
}

/* Parse `st` or `st(N)` at s; returns characters consumed or 0. */
static int asm_st_parse(const char *s, int *reg)
{
    int n;
    if (s[0] != 's' || s[1] != 't')
        return 0;
    n = 2;
    *reg = 0;
    if (s[n] == '(') {
        if (s[n + 1] >= '0' && s[n + 1] <= '7' && s[n + 2] == ')') {
            *reg = s[n + 1] - '0';
            return 4;
        }
        return 0;
    }
    return 2;
}

/* ------------------------------------------------------------------ */
/* Local labels, relocations and symbols                               */
/* ------------------------------------------------------------------ */

static const char *asm_strdup(CgGen *g, const char *s)
{
    return cc_strdup(g->cc, s ? s : "");
}

static int asm_sym_target_kind(int sec)
{
    switch (sec) {
    case CG_SEC_RODATA: return CG_TGT_RODATA;
    case CG_SEC_DATA:   return CG_TGT_DATA;
    case CG_SEC_BSS:    return CG_TGT_BSS;
    case CG_SEC_TEXT:
    default:            return CG_TGT_TEXT;
    }
}

static Sym *asm_top_sym_slow(CgGen *g, AsmTopSym **list, const char *name,
                             int len);

static void asm_def_label(AsmCtx *c, const char *name, int num)
{
    AsmLabel *l = (AsmLabel *)cc_alloc(c->g->cc, (int)sizeof(AsmLabel));
    if (!l)
        return;
    l->name = name ? asm_strdup(c->g, name) : NULL;
    l->num = num;
    l->sec = c->sec;
    l->off = a_off(c);
    l->seq = c->seq;
    l->next = c->labs;
    c->labs = l;

    if (name && c->top && c->topsyms) {
        Sym *s = asm_top_sym_slow(c->g, c->topsyms, l->name,
                                  (int)strlen(l->name));
        AsmTopSym *p;
        int typed = 0;
        for (p = *c->topsyms; p; p = p->next)
            if (strcmp(p->name, l->name) == 0) {
                typed = p->typed;
                break;
            }
        if (s) {
            s->is_defined = 1;
            /* M19c: GAS leaves assembly labels STT_NOTYPE, which objdump -d
             * treats as code.  MiniCC's ELF writer only knows FUNC/OBJECT,
             * so plain (non-`.L`) labels in .text default to FUNC; `.type`
             * can override this below. */
            if (!typed && c->sec == CG_SEC_TEXT && l->name[0] != '.')
                s->kind = SYM_FUNC;
            (void)cg_define_sym(c->g, s, c->sec, l->off, 0);
        }
    }
}

static AsmLabel *asm_find_label(AsmCtx *c, const char *name, int num,
                                int dir, int seq)
{
    AsmLabel *l;
    AsmLabel *best = NULL;

    for (l = c->labs; l; l = l->next) {
        if (name) {
            if (l->name && strcmp(l->name, name) == 0)
                return l;
        } else {
            if (l->num != num || l->name)
                continue;
            if (dir == 'f') {
                if (l->seq > seq &&
                    (!best || l->seq < best->seq))
                    best = l;
            } else {
                if (l->seq <= seq &&
                    (!best || l->seq > best->seq))
                    best = l;
            }
        }
    }
    return best;
}

static Sym *asm_top_sym_slow(CgGen *g, AsmTopSym **list, const char *name,
                             int len)
{
    AsmTopSym *p;
    char buf[256];
    Sym *s;

    if (len <= 0 || len >= (int)sizeof(buf))
        return NULL;
    memcpy(buf, name, (size_t)len);
    buf[len] = 0;
    for (p = *list; p; p = p->next)
        if (strcmp(p->name, buf) == 0)
            return p->sym;
    s = cc_find_global(g->cc, buf);
    p = (AsmTopSym *)cc_alloc(g->cc, (int)sizeof(AsmTopSym));
    if (!p)
        return s;
    if (!s) {
        s = (Sym *)cc_alloc(g->cc, (int)sizeof(Sym));
        if (!s)
            return NULL;
        s->name = cc_strdup(g->cc, buf);
        s->type = g->cc->ty_int;
        s->kind = SYM_VAR;
        s->is_extern = 1;
        s->is_static = 1;
        s->next_global = g->cc->globals;
        g->cc->globals = s;
    }
    p->name = cc_strdup(g->cc, buf);
    p->sym = s;
    p->is_global = s->is_static ? 0 : 1;
    p->next = *list;
    *list = p;
    return s;
}

static Sym *asm_local_sym(AsmCtx *c, const char *name)
{
    Sym *s = cc_find_global(c->g->cc, name);
    if (s)
        return s;
    s = (Sym *)cc_alloc(c->g->cc, (int)sizeof(Sym));
    if (!s)
        return NULL;
    s->name = cc_strdup(c->g->cc, name);
    s->type = c->g->cc->ty_int;
    s->kind = SYM_VAR;
    s->is_extern = 1;
    s->is_static = 1;
    return s;
}

static Sym *asm_sym(AsmCtx *c, const char *name)
{
    int len;
    if (!name)
        return NULL;
    len = (int)strlen(name);
    if (c->top && c->topsyms)
        return asm_top_sym_slow(c->g, c->topsyms, name, len);
    return asm_local_sym(c, name);
}

static void asm_add_fix(AsmCtx *c, int sec, int off, int kind,
                        const char *name, int num, int dir, int addend)
{
    AsmFix *f = (AsmFix *)cc_alloc(c->g->cc, (int)sizeof(AsmFix));
    if (!f)
        return;
    f->patch_sec = sec;
    f->patch_off = off;
    f->kind = kind;
    f->name = name ? asm_strdup(c->g, name) : NULL;
    f->num = num;
    f->dir = dir;
    f->seq = c->seq;
    f->addend = addend;
    f->next = c->fixes;
    c->fixes = f;
}

/* Emit a 32-bit absolute reference to a symbol/local-label/numeric label. */
static void a_abs_ref(AsmCtx *c, const char *name, int num, int dir,
                      int addend)
{
    int off = a_off(c);
    a_emit32(c, 0);
    asm_add_fix(c, c->sec, off, CG_FIX_ABS32, name, num, dir, addend);
}

/* Emit a 32-bit PC-relative reference. */
static void a_rel_ref(AsmCtx *c, const char *name, int num, int dir,
                      int addend)
{
    int off = a_off(c);
    a_emit32(c, 0);
    asm_add_fix(c, c->sec, off, CG_FIX_REL32, name, num, dir, addend);
}

static void a_rel8_ref(AsmCtx *c, const char *name, int num, int dir,
                       int addend)
{
    int off = a_off(c);
    a_emit(c, 0);
    asm_add_fix(c, c->sec, off, ASM_FIX_REL8, name, num, dir, addend);
}

static void asm_flush_fixes(AsmCtx *c)
{
    AsmFix *f;
    for (f = c->fixes; f; f = f->next) {
        AsmLabel *l = asm_find_label(c, f->name, f->num, f->dir, f->seq);
        if (f->name && !l && c->n && c->n->asm_is_goto) {
            /* handled at emission time; nothing here */
        }
        if (l) {
            if (f->kind == CG_FIX_REL32 && l->sec == f->patch_sec) {
                unsigned int d = (unsigned int)(l->off + f->addend -
                                                (f->patch_off + 4));
                asm_patch32(c->g, f->patch_sec, f->patch_off, d);
            } else if (f->kind == ASM_FIX_REL8 && l->sec == f->patch_sec) {
                int d = l->off + f->addend - (f->patch_off + 1);
                if (d < -128 || d > 127)
                    cg_err(c->g, c->n,
                           "assembly short jump out of range (%d)", d);
                asm_patch_byte(c->g, f->patch_sec, f->patch_off,
                               (unsigned int)d);
            } else if (f->kind == ASM_FIX_REL8) {
                cg_err(c->g, c->n,
                       "assembly short jump target is in another section");
            } else {
                cg_add_fix(c->g, f->patch_sec, f->patch_off, f->kind,
                           asm_sym_target_kind(l->sec), l->off, 0, NULL,
                           f->addend);
            }
        } else if (f->num >= 0) {
            cg_err(c->g, c->n,
                   "undefined numeric local label %d%c", f->num,
                   f->dir ? f->dir : 'f');
        } else if (f->name) {
            Sym *s = asm_sym(c, f->name);
            if (!s) {
                cg_err(c->g, c->n, "out of memory resolving '%s'", f->name);
            } else {
                cg_add_fix(c->g, f->patch_sec, f->patch_off, f->kind,
                           CG_TGT_SYM, 0, 0, s, f->addend);
            }
        }
    }
    c->fixes = NULL;
}

/* ------------------------------------------------------------------ */
/* ModRM / SIB emitter                                                 */
/* ------------------------------------------------------------------ */

static void a_prefix(AsmCtx *c, const AOp *rm, int width)
{
    static const unsigned char segpfx[6] = {
        0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65
    };
    if (rm && rm->kind == AOP_MEM && rm->seg >= 0 && rm->seg < 6)
        a_emit(c, segpfx[rm->seg]);
    if (width == 2)
        a_emit(c, 0x66);
}

static void a_modrm(AsmCtx *c, int regf, const AOp *m)
{
    int base, index, scale, disp;
    int mod, rm;
    int need32;

    if (m->kind == AOP_REG || m->kind == AOP_R8H) {
        a_emit(c, (unsigned int)(0xC0 | ((regf & 7) << 3) | (m->reg & 7)));
        return;
    }
    if (m->kind != AOP_MEM) {
        cg_err(c->g, c->n, "internal error: operand is not r/m");
        a_emit(c, (unsigned int)(0xC0 | ((regf & 7) << 3)));
        return;
    }

    base = m->base;
    index = m->index;
    scale = m->scale == 2 || m->scale == 4 || m->scale == 8 ? m->scale : 1;
    disp = m->disp;
    need32 = (m->sym != NULL) || m->num >= 0;

    if (index == 4) {
        if (base == 4) {
            cg_err(c->g, c->n, "esp cannot be both base and index");
            index = -1;
        } else if (scale == 1 && base < 0) {
            base = 4;
            index = -1;
        } else if (scale == 1) {
            int t = base;
            base = index;
            index = t;
        } else {
            cg_err(c->g, c->n, "esp cannot be a scaled index");
            index = -1;
        }
    }

    if (base < 0 && index < 0) {
        a_emit(c, (unsigned int)(((regf & 7) << 3) | 5));
        if (need32)
            a_abs_ref(c, m->sym, m->num, m->dir, disp);
        else
            a_emit32(c, (unsigned int)disp);
        return;
    }
    if (base < 0 && index >= 0) {
        int sb = scale == 1 ? 0 : (scale == 2 ? 1 : (scale == 4 ? 2 : 3));
        a_emit(c, (unsigned int)(((regf & 7) << 3) | 4));
        a_emit(c, (unsigned int)((sb << 6) | ((index & 7) << 3) | 5));
        if (need32)
            a_abs_ref(c, m->sym, m->num, m->dir, disp);
        else
            a_emit32(c, (unsigned int)disp);
        return;
    }

    if (base == 4 || index >= 0) {
        int sb = scale == 1 ? 0 : (scale == 2 ? 1 : (scale == 4 ? 2 : 3));
        if (disp == 0 && base != 5 && !need32)
            mod = 0;
        else if (!need32 && disp >= -128 && disp <= 127)
            mod = 1;
        else
            mod = 2;
        rm = 4;
        a_emit(c, (unsigned int)((mod << 6) | ((regf & 7) << 3) | rm));
        a_emit(c, (unsigned int)((sb << 6) |
                                 ((index < 0 ? 4 : (index & 7)) << 3) |
                                 (base & 7)));
    } else {
        if (base == 5 && disp == 0 && !need32)
            mod = 1;
        else if (disp == 0 && base != 5 && !need32)
            mod = 0;
        else if (!need32 && disp >= -128 && disp <= 127)
            mod = 1;
        else
            mod = 2;
        rm = base & 7;
        a_emit(c, (unsigned int)((mod << 6) | ((regf & 7) << 3) | rm));
    }

    if (mod == 1) {
        a_emit(c, (unsigned int)(disp & 0xFF));
    } else if (mod == 2) {
        if (need32)
            a_abs_ref(c, m->sym, m->num, m->dir, disp);
        else
            a_emit32(c, (unsigned int)disp);
    }
}

static void a_imm_value(AsmCtx *c, const AOp *op, int width)
{
    if (op->sym || op->num >= 0) {
        if (width < 4) {
            cg_err(c->g, c->n,
                   "symbolic immediate requires a 32-bit operand");
            a_emit(c, 0);
        } else {
            a_abs_ref(c, op->sym, op->num, op->dir, op->disp);
        }
        return;
    }
    if (width == 1)
        a_emit(c, (unsigned int)op->disp);
    else if (width == 2)
        a_emit16(c, (unsigned int)op->disp);
    else
        a_emit32(c, (unsigned int)op->disp);
}

/* ------------------------------------------------------------------ */
/* AT&T operand parser                                                 */
/* ------------------------------------------------------------------ */

static int asm_reg_at(const char *s, int *used, int *kind, int *reg,
                      int *width)
{
    int n = 0;
    int off = 0;
    char buf[24];

    if (!s || !*s)
        return 0;
    if (*s == '%') {
        off = 1;
        s++;
    }
    while (asm_isalnum((unsigned char)s[n]) && n < (int)sizeof(buf) - 1) {
        buf[n] = s[n];
        n++;
    }
    buf[n] = 0;
    if (asm_reg_name(buf, n, kind, reg, width)) {
        *used = off + n;
        return 1;
    }
    return 0;
}

static int asm_att_reg(const char *s, AOp *op)
{
    int used = 0, kind = 0, reg = 0, width = 0;
    const char *p = s[0] == '%' ? s + 1 : s;
    int stn;

    stn = asm_st_parse(p, &reg);
    if (stn) {
        op->kind = AOP_ST;
        op->reg = reg;
        op->width = 10;
        return 1;
    }
    if (!asm_reg_at(s, &used, &kind, &reg, &width))
        return 0;
    (void)used;
    op->kind = kind;
    op->reg = reg;
    op->width = width;
    return 1;
}

static int asm_seg_prefix(const char *s, int len)
{
    int i;
    for (i = 0; i < 6; i++)
        if (asm_prefix_match(s, len, asm_segn[i]))
            return i;
    return -1;
}

/* Parse disp(base,index,scale) or a bare displacement starting at s. */
static int asm_att_mem(AsmCtx *c, char *s, AOp *op)
{
    char *lp = strchr(s, '(');
    char *disp = s;
    int ind = op->indirect;

    asm_op_init(op);
    op->kind = AOP_MEM;
    op->indirect = ind;
    if (lp) {
        char *rp;
        char *inside;
        char *parts[3];
        int np = 0;
        int i;

        *lp = 0;
        disp = asm_trim(s);
        inside = lp + 1;
        rp = strchr(inside, ')');
        if (!rp) {
            cg_err(c->g, c->n, "missing ')' in memory operand");
            return 0;
        }
        *rp = 0;
        if (*asm_trim(rp + 1)) {
            cg_err(c->g, c->n, "trailing text after memory operand");
            return 0;
        }
        parts[np++] = inside;
        for (i = 0; inside[i]; i++) {
            if (inside[i] == ',') {
                inside[i] = 0;
                if (np < 3)
                    parts[np++] = inside + i + 1;
            }
        }
        for (i = 0; i < np; i++) {
            char *t = asm_trim(parts[i]);
            if (!*t)
                continue;
            if (i == 2) {
                int64_t v = 0;
                const char *sy = NULL;
                if (!asm_eval_sym(c, t, &v, &sy, 0) || sy) {
                    cg_err(c->g, c->n, "bad scale '%s'", t);
                    return 0;
                }
                op->scale = (int)v;
                if (op->scale != 2 && op->scale != 4 && op->scale != 8)
                    op->scale = 1;
            } else {
                int used = 0, kind = 0, reg = 0, width = 0;
                if (*t != '%') {
                    cg_err(c->g, c->n, "expected a register in memory operand");
                    return 0;
                }
                if (!asm_reg_at(t, &used, &kind, &reg, &width) ||
                    kind != AOP_REG || width != 4) {
                    cg_err(c->g, c->n, "expected a 32-bit register");
                    return 0;
                }
                if (i == 0)
                    op->base = reg;
                else
                    op->index = reg;
            }
        }
    }
    if (*disp) {
        int64_t v = 0;
        const char *sy = NULL;
        int num = -1, dir = 0;
        if (asm_label_ref(disp, &num, &dir)) {
            op->num = num;
            op->dir = dir;
        } else if (asm_eval_sym(c, disp, &v, &sy, 1)) {
            op->disp = (int)v;
            op->sym = sy;
        } else {
            cg_err(c->g, c->n, "bad memory displacement '%s'", disp);
            return 0;
        }
    }
    return 1;
}

static int asm_att_op(AsmCtx *c, char *t, AOp *op, int branch)
{
    char *s = asm_trim(t);
    int num = -1, dir = 0;

    asm_op_init(op);
    if (*s == '*') {
        op->indirect = 1;
        s = asm_trim(s + 1);
    }
    if (*s == '$') {
        int64_t v = 0;
        const char *sy = NULL;
        s = asm_trim(s + 1);
        if (asm_label_ref(s, &num, &dir)) {
            op->kind = AOP_BRANCH;
            op->num = num;
            op->dir = dir;
            return 1;
        }
        if (!asm_eval_sym(c, s, &v, &sy, 1)) {
            cg_err(c->g, c->n, "bad immediate '%s'", s);
            return 0;
        }
        op->kind = AOP_IMM;
        op->disp = (int)v;
        op->sym = sy;
        return 1;
    }
    if (*s == '%') {
        char *colon = strchr(s, ':');
        if (colon) {
            int seg = asm_seg_prefix(s + 1, (int)(colon - (s + 1)));
            if (seg >= 0) {
                char *body = asm_trim(colon + 1);
                if (!asm_att_mem(c, body, op))
                    return 0;
                op->seg = seg;
                return 1;
            }
        }
        if (asm_att_reg(s, op))
            return 1;
        cg_err(c->g, c->n, "unknown register '%s'", s);
        return 0;
    }
    if (strchr(s, '(')) {
        return asm_att_mem(c, s, op);
    }
    if (asm_label_ref(s, &num, &dir)) {
        if (branch && !op->indirect) {
            op->kind = AOP_BRANCH;
            op->num = num;
            op->dir = dir;
        } else {
            op->kind = AOP_MEM;
            op->num = num;
            op->dir = dir;
        }
        return 1;
    }
    {
        int64_t v = 0;
        const char *sy = NULL;
        if (!asm_eval_sym(c, s, &v, &sy, 1)) {
            cg_err(c->g, c->n, "bad operand '%s'", s);
            return 0;
        }
        if (branch && !op->indirect) {
            op->kind = AOP_BRANCH;
            op->disp = (int)v;
            op->sym = sy;
        } else {
            op->kind = AOP_MEM;
            op->disp = (int)v;
            op->sym = sy;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Intel operand parser                                                */
/* ------------------------------------------------------------------ */

static int asm_size_word(const char *s, int len, int *width)
{
    if (asm_prefix_match(s, len, "byte"))  { *width = 1;  return 1; }
    if (asm_prefix_match(s, len, "word"))  { *width = 2;  return 1; }
    if (asm_prefix_match(s, len, "dword")) { *width = 4;  return 1; }
    if (asm_prefix_match(s, len, "qword")) { *width = 8;  return 1; }
    if (asm_prefix_match(s, len, "tbyte")) { *width = 10; return 1; }
    if (asm_prefix_match(s, len, "fword")) { *width = 6;  return 1; }
    if (asm_prefix_match(s, len, "oword")) { *width = 16; return 1; }
    return 0;
}

static int asm_intel_mem_expr(AsmCtx *c, char *s, AOp *op)
{
    int sign = 1;

    while (*s) {
        int64_t v = 0;
        int used = 0;
        char *start;

        while (asm_ws((unsigned char)*s))
            s++;
        if (!*s)
            break;
        if (*s == '+') { sign = 1; s++; continue; }
        if (*s == '-') { sign = -1; s++; continue; }
        start = s;
        if (*s >= '0' && *s <= '9') {
            if (!asm_scan_num(s, &used, &v)) {
                cg_err(c->g, c->n, "bad number in memory operand");
                return 0;
            }
            s += used;
            while (asm_ws((unsigned char)*s))
                s++;
            if (*s == '*') {
                int kind = 0, reg = 0, width = 0;
                s++;
                while (asm_ws((unsigned char)*s))
                    s++;
                if (!asm_reg_at(s, &used, &kind, &reg, &width) ||
                    kind != AOP_REG || width != 4) {
                    cg_err(c->g, c->n, "bad scaled index");
                    return 0;
                }
                s += used;
                op->index = reg;
                op->scale = (int)v;
                if (op->scale != 2 && op->scale != 4 && op->scale != 8)
                    op->scale = 1;
            } else {
                op->disp += sign * (int)v;
            }
            continue;
        }
        {
            int kind = 0, reg = 0, width = 0;
            if (asm_reg_at(s, &used, &kind, &reg, &width) &&
                kind == AOP_REG && width == 4) {
                s += used;
                while (asm_ws((unsigned char)*s))
                    s++;
                if (*s == '*') {
                    int64_t sv = 0;
                    int su = 0;
                    s++;
                    while (asm_ws((unsigned char)*s))
                        s++;
                    if (!asm_scan_num(s, &su, &sv)) {
                        cg_err(c->g, c->n, "bad scale");
                        return 0;
                    }
                    s += su;
                    op->index = reg;
                    op->scale = (int)sv;
                    if (op->scale != 2 && op->scale != 4 && op->scale != 8)
                        op->scale = 1;
                } else if (op->base < 0) {
                    op->base = reg;
                } else if (op->index < 0 && reg != 4) {
                    op->index = reg;
                } else if (op->base == 4 && reg != 4) {
                    op->index = reg;
                } else if (reg == 4 && op->index < 0) {
                    op->index = op->base;
                    op->base = 4;
                } else {
                    cg_err(c->g, c->n, "too many registers in memory operand");
                    return 0;
                }
                continue;
            }
        }
        if (asm_isalpha((unsigned char)*s) || *s == '.') {
            int n = 0;
            char name[256];
            while (asm_isalnum((unsigned char)*s)) {
                if (n < (int)sizeof(name) - 1)
                    name[n++] = *s;
                s++;
            }
            name[n] = 0;
            if (op->sym) {
                cg_err(c->g, c->n, "multiple symbols in memory operand");
                return 0;
            }
            op->sym = asm_strdup(c->g, name);
            continue;
        }
        cg_err(c->g, c->n, "bad memory expression near '%s'", start);
        return 0;
    }
    return 1;
}

static int asm_intel_mem(AsmCtx *c, char *s, AOp *op)
{
    char *rp;
    char *body;
    int ok;
    int w = op->width;

    asm_op_init(op);
    op->kind = AOP_MEM;
    op->width = w;
    if (*s != '[') {
        cg_err(c->g, c->n, "expected '['");
        return 0;
    }
    s++;
    rp = strrchr(s, ']');
    if (!rp) {
        cg_err(c->g, c->n, "missing ']' in memory operand");
        return 0;
    }
    *rp = 0;
    body = asm_trim(s);
    ok = asm_intel_mem_expr(c, body, op);
    op->indirect = 1;
    return ok;
}

static int asm_intel_op(AsmCtx *c, char *t, AOp *op, int branch)
{
    char *s = asm_trim(t);
    int num = -1, dir = 0;

    asm_op_init(op);
    for (;;) {
        int used = 0, kind = 0, reg = 0, width = 0;
        int n = 0;
        char *save = s;
        while (asm_isalpha((unsigned char)*s)) {
            s++;
            n++;
        }
        if (n == 0)
            break;
        if (!asm_size_word(save, n, &width)) {
            s = save;
            break;
        }
        op->width = width;
        s = save + n;
        while (asm_ws((unsigned char)*s))
            s++;
        if (asm_prefix_match(s, 3, "ptr")) {
            s += 3;
            while (asm_ws((unsigned char)*s))
                s++;
        }
        (void)kind;
        (void)reg;
        (void)used;
    }
    {
        int n = 0;
        while (asm_isalpha((unsigned char)*s) || *s == '.') {
            n++;
            s++;
        }
        if (n > 0 && *s == ':') {
            int seg = asm_seg_prefix(t + (s - t) - n, n);
            if (seg >= 0) {
                s++;
                while (asm_ws((unsigned char)*s))
                    s++;
                if (*s == '[') {
                    if (!asm_intel_mem(c, s, op))
                        return 0;
                    op->seg = seg;
                    return 1;
                }
            }
            s -= n;
        } else {
            s -= n;
        }
    }
    if (*s == '[')
        return asm_intel_mem(c, s, op);
    if (asm_prefix_match(s, 6, "offset")) {
        int64_t v = 0;
        const char *sy = NULL;
        s = asm_trim(s + 6);
        if (!asm_eval_sym(c, s, &v, &sy, 1)) {
            cg_err(c->g, c->n, "bad offset expression '%s'", s);
            return 0;
        }
        op->kind = AOP_IMM;
        op->disp = (int)v;
        op->sym = sy;
        return 1;
    }
    {
        int used = 0, kind = 0, reg = 0, width = 0;
        const char *p = s;
        int has_pct = *p == '%';
        if (has_pct)
            p++;
        {
            int stn = asm_st_parse(p, &reg);
            if (stn) {
                op->kind = AOP_ST;
                op->reg = reg;
                op->width = 10;
                return 1;
            }
        }
        if (asm_reg_at(s, &used, &kind, &reg, &width)) {
            p = s + (has_pct ? 1 : 0) + used;
            while (asm_ws((unsigned char)*p))
                p++;
            if (!*p) {
                op->kind = kind;
                op->reg = reg;
                op->width = width;
                return 1;
            }
        }
    }
    if (asm_label_ref(s, &num, &dir)) {
        if (branch) {
            op->kind = AOP_BRANCH;
            op->num = num;
            op->dir = dir;
        } else {
            op->kind = AOP_MEM;
            op->num = num;
            op->dir = dir;
        }
        return 1;
    }
    {
        int64_t v = 0;
        const char *sy = NULL;
        if (!asm_eval_sym(c, s, &v, &sy, 1)) {
            cg_err(c->g, c->n, "bad operand '%s'", s);
            return 0;
        }
        if (branch) {
            op->kind = AOP_BRANCH;
            op->disp = (int)v;
            op->sym = sy;
        } else if (sy) {
            op->kind = AOP_MEM;
            op->disp = (int)v;
            op->sym = sy;
        } else {
            op->kind = AOP_IMM;
            op->disp = (int)v;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Small encoder helpers                                               */
/* ------------------------------------------------------------------ */

static int a_isreg(const AOp *o)
{
    return o->kind == AOP_REG || o->kind == AOP_R8H;
}

static int a_w(const AOp *o, int sfx)
{
    if (o && (o->width == 1 || o->width == 2 || o->width == 4))
        return o->width;
    if (sfx == 1 || sfx == 2 || sfx == 4)
        return sfx;
    return 4;
}

static int a_imm8(const AOp *o)
{
    return !o->sym && o->num < 0 && o->disp >= -128 && o->disp <= 127;
}

/* Operand width from an explicit suffix or either operand. */
static int a_w2(const AOp *a, const AOp *b, int sfx)
{
    if (sfx == 1 || sfx == 2 || sfx == 4)
        return sfx;
    if (a->width == 1 || a->width == 2 || a->width == 4)
        return a->width;
    if (b && (b->width == 1 || b->width == 2 || b->width == 4))
        return b->width;
    return 4;
}

static void a_imm8_val(AsmCtx *c, const AOp *o)
{
    a_emit(c, (unsigned int)o->disp);
}

/* Number of operands is exactly `want`; emits a diagnostic otherwise. */
static int a_need(AsmCtx *c, const char *m, int got, int want)
{
    if (got != want) {
        cg_err(c->g, c->n, "'%s' expects %d operand(s), got %d", m, want,
               got);
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Integer ALU, test, xchg and friends                                 */
/* ------------------------------------------------------------------ */

static int asm_alu_digit(const char *m)
{
    static const struct {
        const char *n;
        int d;
    } t[] = {
        { "add", 0 }, { "or", 1 }, { "adc", 2 }, { "sbb", 3 },
        { "and", 4 }, { "sub", 5 }, { "xor", 6 }, { "cmp", 7 }
    };
    int i;
    for (i = 0; i < (int)(sizeof(t) / sizeof(t[0])); i++)
        if (strcmp(m, t[i].n) == 0)
            return t[i].d;
    return -1;
}

static int asm_alu(AsmCtx *c, int digit, int sfx, AOp *o, int n)
{
    int w;

    if (!a_need(c, "alu", n, 2))
        return 0;
    w = a_w2(&o[0], &o[1], sfx);
    if (o[1].kind == AOP_IMM) {
        if (w == 1) {
            a_prefix(c, &o[0], 1);
            a_emit(c, 0x80);
            a_modrm(c, digit, &o[0]);
            a_imm8_val(c, &o[1]);
        } else if (a_imm8(&o[1])) {
            a_prefix(c, &o[0], w);
            a_emit(c, 0x83);
            a_modrm(c, digit, &o[0]);
            a_emit(c, (unsigned int)o[1].disp);
        } else {
            a_prefix(c, &o[0], w);
            a_emit(c, 0x81);
            a_modrm(c, digit, &o[0]);
            a_imm_value(c, &o[1], w == 2 ? 2 : 4);
        }
        return 1;
    }
    /* M19c: the ALU opcode family is `digit * 8 + direction + width`; the
     * previous fixed 00..03 opcodes silently turned sub/and/or/xor/... into
     * `add` whenever both operands were registers (or memory was the
     * destination). */
    if (a_isreg(&o[0]) && (a_isreg(&o[1]) || o[1].kind == AOP_MEM)) {
        a_prefix(c, &o[1], w);
        a_emit(c, (unsigned int)(digit * 8 + (w == 1 ? 2 : 3)));
        a_modrm(c, o[0].reg, &o[1]);
        return 1;
    }
    if (o[0].kind == AOP_MEM && a_isreg(&o[1])) {
        a_prefix(c, &o[0], w);
        a_emit(c, (unsigned int)(digit * 8 + (w == 1 ? 0 : 1)));
        a_modrm(c, o[1].reg, &o[0]);
        return 1;
    }
    cg_err(c->g, c->n, "unsupported operand combination");
    return 0;
}

static int asm_test(AsmCtx *c, int sfx, AOp *o, int n)
{
    int w;
    const AOp *rm;
    int regf;

    if (!a_need(c, "test", n, 2))
        return 0;
    w = a_w2(&o[0], &o[1], sfx);
    if (o[1].kind == AOP_IMM) {
        a_prefix(c, &o[0], w);
        a_emit(c, (unsigned int)(w == 1 ? 0xF6 : 0xF7));
        a_modrm(c, 0, &o[0]);
        if (w == 1)
            a_imm8_val(c, &o[1]);
        else if (w == 2)
            a_imm_value(c, &o[1], 2);
        else
            a_imm_value(c, &o[1], 4);
        return 1;
    }
    if (a_isreg(&o[1]) && (a_isreg(&o[0]) || o[0].kind == AOP_MEM)) {
        rm = &o[0];
        regf = o[1].reg;
    } else if (a_isreg(&o[0]) && o[1].kind == AOP_MEM) {
        rm = &o[1];
        regf = o[0].reg;
    } else {
        cg_err(c->g, c->n, "test needs a register and an r/m operand");
        return 0;
    }
    a_prefix(c, rm, w);
    a_emit(c, (unsigned int)(w == 1 ? 0x84 : 0x85));
    a_modrm(c, regf, rm);
    return 1;
}

static int asm_xchg(AsmCtx *c, int sfx, AOp *o, int n)
{
    int w;
    if (!a_need(c, "xchg", n, 2))
        return 0;
    w = a_w2(&o[0], &o[1], sfx);
    if (a_isreg(&o[0]) && a_isreg(&o[1]) && w != 1 &&
        (o[0].reg == 0 || o[1].reg == 0)) {
        int r = o[0].reg == 0 ? o[1].reg : o[0].reg;
        if (w == 2)
            a_emit(c, 0x66);
        a_emit(c, (unsigned int)(0x90 + r));
        return 1;
    }
    if (a_isreg(&o[0]) && (a_isreg(&o[1]) || o[1].kind == AOP_MEM)) {
        a_prefix(c, &o[1], w);
        a_emit(c, (unsigned int)(w == 1 ? 0x86 : 0x87));
        a_modrm(c, o[0].reg, &o[1]);
        return 1;
    }
    if (o[0].kind == AOP_MEM && a_isreg(&o[1])) {
        a_prefix(c, &o[0], w);
        a_emit(c, (unsigned int)(w == 1 ? 0x86 : 0x87));
        a_modrm(c, o[1].reg, &o[0]);
        return 1;
    }
    cg_err(c->g, c->n, "bad xchg operands");
    return 0;
}

static int asm_cmpxchg(AsmCtx *c, int sfx, AOp *o, int n, int xadd)
{
    int w;
    if (!a_need(c, xadd ? "xadd" : "cmpxchg", n, 2))
        return 0;
    if (!a_isreg(&o[1])) {
        cg_err(c->g, c->n, "source must be a register");
        return 0;
    }
    w = a_w2(&o[0], &o[1], sfx);
    a_prefix(c, &o[0], w);
    a_emit(c, 0x0F);
    if (xadd)
        a_emit(c, (unsigned int)(w == 1 ? 0xC0 : 0xC1));
    else
        a_emit(c, (unsigned int)(w == 1 ? 0xB0 : 0xB1));
    a_modrm(c, o[1].reg, &o[0]);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Unary group, shifts and bit operations                              */
/* ------------------------------------------------------------------ */

static int asm_unary(AsmCtx *c, const char *m, int sfx, AOp *o, int n)
{
    int w, opc, digit;

    if (!a_need(c, m, n, 1))
        return 0;
    w = a_w(&o[0], sfx);
    if (strcmp(m, "inc") == 0) { opc = w == 1 ? 0xFE : 0xFF; digit = 0; }
    else if (strcmp(m, "dec") == 0) { opc = w == 1 ? 0xFE : 0xFF; digit = 1; }
    else if (strcmp(m, "not") == 0) { opc = w == 1 ? 0xF6 : 0xF7; digit = 2; }
    else if (strcmp(m, "neg") == 0) { opc = w == 1 ? 0xF6 : 0xF7; digit = 3; }
    else if (strcmp(m, "mul") == 0) { opc = w == 1 ? 0xF6 : 0xF7; digit = 4; }
    else if (strcmp(m, "imul") == 0) { opc = w == 1 ? 0xF6 : 0xF7; digit = 5; }
    else if (strcmp(m, "div") == 0) { opc = w == 1 ? 0xF6 : 0xF7; digit = 6; }
    else if (strcmp(m, "idiv") == 0) { opc = w == 1 ? 0xF6 : 0xF7; digit = 7; }
    else return 0;
    a_prefix(c, &o[0], w);
    a_emit(c, (unsigned int)opc);
    a_modrm(c, digit, &o[0]);
    return 1;
}

static int asm_shift(AsmCtx *c, const char *m, int sfx, AOp *o, int n)
{
    static const struct {
        const char *n;
        int d;
    } t[] = {
        { "rol", 0 }, { "ror", 1 }, { "rcl", 2 }, { "rcr", 3 },
        { "shl", 4 }, { "sal", 4 }, { "shr", 5 }, { "sar", 7 }
    };
    int i, digit = -1, w;

    for (i = 0; i < (int)(sizeof(t) / sizeof(t[0])); i++)
        if (strcmp(m, t[i].n) == 0)
            digit = t[i].d;
    if (digit < 0)
        return 0;
    if (!a_need(c, m, n, 2))
        return 0;
    w = a_w(&o[0], sfx);
    a_prefix(c, &o[0], w);
    if (o[1].kind == AOP_REG) {
        if (o[1].reg != 1 || o[1].width != 1) {
            cg_err(c->g, c->n, "shift/rotate count must be %%cl");
            return 0;
        }
        a_emit(c, (unsigned int)(w == 1 ? 0xD2 : 0xD3));
        a_modrm(c, digit, &o[0]);
    } else if (o[1].kind == AOP_IMM) {
        if (o[1].disp == 1) {
            a_emit(c, (unsigned int)(w == 1 ? 0xD0 : 0xD1));
            a_modrm(c, digit, &o[0]);
        } else {
            a_emit(c, (unsigned int)(w == 1 ? 0xC0 : 0xC1));
            a_modrm(c, digit, &o[0]);
            a_emit(c, (unsigned int)(o[1].disp & 0xFF));
        }
    } else {
        cg_err(c->g, c->n, "bad shift count");
        return 0;
    }
    return 1;
}

static int asm_double_shift(AsmCtx *c, const char *m, int sfx, AOp *o, int n)
{
    int w, opc;
    if (!a_need(c, m, n, 3))
        return 0;
    if (!a_isreg(&o[1])) {
        cg_err(c->g, c->n, "shld/shrd source must be a register");
        return 0;
    }
    w = a_w2(&o[0], &o[1], sfx);
    if (w == 1) {
        cg_err(c->g, c->n, "shld/shrd require a 16/32-bit operand");
        return 0;
    }
    if (o[2].kind == AOP_REG) {
        opc = strcmp(m, "shld") == 0 ? 0xA5 : 0xAD;
        a_prefix(c, &o[0], w);
        a_emit(c, 0x0F);
        a_emit(c, (unsigned int)opc);
        a_modrm(c, o[1].reg, &o[0]);
        return 1;
    }
    if (o[2].kind != AOP_IMM) {
        cg_err(c->g, c->n, "bad shld/shrd count");
        return 0;
    }
    opc = strcmp(m, "shld") == 0 ? 0xA4 : 0xAC;
    a_prefix(c, &o[0], w);
    a_emit(c, 0x0F);
    a_emit(c, (unsigned int)opc);
    a_modrm(c, o[1].reg, &o[0]);
    a_emit(c, (unsigned int)(o[2].disp & 0xFF));
    return 1;
}

static int asm_bt(AsmCtx *c, const char *m, int sfx, AOp *o, int n)
{
    int w, digit, opc;
    if (!a_need(c, m, n, 2))
        return 0;
    w = a_w2(&o[0], &o[1], sfx);
    if (strcmp(m, "bt") == 0) digit = 4;
    else if (strcmp(m, "bts") == 0) digit = 5;
    else if (strcmp(m, "btr") == 0) digit = 6;
    else digit = 7;
    if (o[1].kind == AOP_IMM) {
        a_prefix(c, &o[0], w);
        a_emit(c, 0x0F);
        a_emit(c, 0xBA);
        a_modrm(c, digit, &o[0]);
        a_emit(c, (unsigned int)(o[1].disp & 0xFF));
        return 1;
    }
    if (!a_isreg(&o[1])) {
        cg_err(c->g, c->n, "bt source must be a register or immediate");
        return 0;
    }
    if (strcmp(m, "bt") == 0) opc = 0xA3;
    else if (strcmp(m, "bts") == 0) opc = 0xAB;
    else if (strcmp(m, "btr") == 0) opc = 0xB3;
    else opc = 0xBB;
    a_prefix(c, &o[0], w);
    a_emit(c, 0x0F);
    a_emit(c, (unsigned int)opc);
    a_modrm(c, o[1].reg, &o[0]);
    return 1;
}

static int asm_bsx(AsmCtx *c, const char *m, AOp *o, int n)
{
    int w;
    if (!a_need(c, m, n, 2))
        return 0;
    if (!a_isreg(&o[0]) || !(a_isreg(&o[1]) || o[1].kind == AOP_MEM)) {
        cg_err(c->g, c->n, "bad bsf/bsr operands");
        return 0;
    }
    w = a_w(&o[0], 0);
    a_prefix(c, &o[1], w);
    a_emit(c, 0x0F);
    a_emit(c, (unsigned int)(strcmp(m, "bsf") == 0 ? 0xBC : 0xBD));
    a_modrm(c, o[0].reg, &o[1]);
    return 1;
}

static int asm_bswap(AsmCtx *c, AOp *o, int n)
{
    if (!a_need(c, "bswap", n, 1) || !a_isreg(&o[0])) {
        cg_err(c->g, c->n, "bswap requires a 32-bit register");
        return 0;
    }
    a_emit(c, 0x0F);
    a_emit(c, (unsigned int)(0xC8 + o[0].reg));
    return 1;
}

/* ------------------------------------------------------------------ */
/* mov / lea / movzx / movsx / push / pop                              */
/* ------------------------------------------------------------------ */

static int asm_movx(AsmCtx *c, const char *m, AOp *o, int n)
{
    int srcw, dstw, opc;

    if (!a_need(c, m, n, 2))
        return 0;
    if (!a_isreg(&o[0]) || !(a_isreg(&o[1]) || o[1].kind == AOP_MEM)) {
        cg_err(c->g, c->n, "bad %s operands", m);
        return 0;
    }
    if (strlen(m) == 6 && strncmp(m, "movz", 4) == 0) {
        srcw = m[4] == 'b' ? 1 : (m[4] == 'w' ? 2 : 4);
        dstw = m[5] == 'b' ? 1 : (m[5] == 'w' ? 2 : 4);
        opc = srcw == 1 ? 0xB6 : 0xB7;
    } else if (strlen(m) == 6 && strncmp(m, "movs", 4) == 0) {
        srcw = m[4] == 'b' ? 1 : (m[4] == 'w' ? 2 : 4);
        dstw = m[5] == 'b' ? 1 : (m[5] == 'w' ? 2 : 4);
        opc = srcw == 1 ? 0xBE : 0xBF;
    } else {
        srcw = o[1].width ? o[1].width : 1;
        dstw = o[0].width ? o[0].width : 4;
        if (strcmp(m, "movzx") == 0)
            opc = srcw == 1 ? 0xB6 : 0xB7;
        else
            opc = srcw == 1 ? 0xBE : 0xBF;
    }
    if (srcw != 1 && srcw != 2) {
        cg_err(c->g, c->n, "%s source must be 8/16-bit", m);
        return 0;
    }
    if (dstw == 1) {
        cg_err(c->g, c->n, "%s destination must be 16/32-bit", m);
        return 0;
    }
    a_prefix(c, &o[1], dstw);
    a_emit(c, 0x0F);
    a_emit(c, (unsigned int)opc);
    a_modrm(c, o[0].reg, &o[1]);
    return 1;
}

static int asm_mov(AsmCtx *c, int sfx, AOp *o, int n)
{
    int w;

    if (!a_need(c, "mov", n, 2))
        return 0;
    if (o[0].kind == AOP_CR || o[0].kind == AOP_DR) {
        if (!a_isreg(&o[1]) || o[1].width != 4) {
            cg_err(c->g, c->n, "control/debug move needs a 32-bit register");
            return 0;
        }
        a_emit(c, 0x0F);
        a_emit(c, (unsigned int)(o[0].kind == AOP_CR ? 0x22 : 0x23));
        a_modrm(c, o[0].reg, &o[1]);
        return 1;
    }
    if (o[1].kind == AOP_CR || o[1].kind == AOP_DR) {
        if (!a_isreg(&o[0]) || o[0].width != 4) {
            cg_err(c->g, c->n, "control/debug move needs a 32-bit register");
            return 0;
        }
        a_emit(c, 0x0F);
        a_emit(c, (unsigned int)(o[1].kind == AOP_CR ? 0x20 : 0x21));
        a_modrm(c, o[1].reg, &o[0]);
        return 1;
    }
    if (o[0].kind == AOP_SEG) {
        a_prefix(c, &o[1], 0);
        a_emit(c, 0x8E);
        a_modrm(c, o[0].reg, &o[1]);
        return 1;
    }
    if (o[1].kind == AOP_SEG) {
        a_prefix(c, &o[0], 0);
        a_emit(c, 0x8C);
        a_modrm(c, o[1].reg, &o[0]);
        return 1;
    }
    w = sfx ? sfx : a_w(&o[0], a_w(&o[1], 4));
    if (o[0].kind == AOP_MEM && o[1].kind == AOP_IMM) {
        a_prefix(c, &o[0], w);
        a_emit(c, (unsigned int)(w == 1 ? 0xC6 : 0xC7));
        a_modrm(c, 0, &o[0]);
        if (w == 1)
            a_imm8_val(c, &o[1]);
        else if (w == 2)
            a_imm_value(c, &o[1], 2);
        else
            a_imm_value(c, &o[1], 4);
        return 1;
    }
    if (o[0].kind == AOP_MEM && a_isreg(&o[1])) {
        a_prefix(c, &o[0], w);
        a_emit(c, (unsigned int)(w == 1 ? 0x88 : 0x89));
        a_modrm(c, o[1].reg, &o[0]);
        return 1;
    }
    if (a_isreg(&o[0]) && o[1].kind == AOP_IMM) {
        a_prefix(c, NULL, w);
        if (w == 1) {
            a_emit(c, (unsigned int)(0xB0 + o[0].reg));
            a_emit(c, (unsigned int)(o[1].disp & 0xFF));
            return 1;
        }
        a_emit(c, (unsigned int)(0xB8 + o[0].reg));
        if (w == 2)
            a_imm_value(c, &o[1], 2);
        else
            a_imm_value(c, &o[1], 4);
        return 1;
    }
    if (a_isreg(&o[0]) && (a_isreg(&o[1]) || o[1].kind == AOP_MEM)) {
        a_prefix(c, &o[1], w);
        a_emit(c, (unsigned int)(w == 1 ? 0x8A : 0x8B));
        a_modrm(c, o[0].reg, &o[1]);
        return 1;
    }
    cg_err(c->g, c->n, "unsupported mov operands");
    return 0;
}

static int asm_lea(AsmCtx *c, int sfx, AOp *o, int n)
{
    int w;
    if (!a_need(c, "lea", n, 2) || !a_isreg(&o[0]) || o[1].kind != AOP_MEM) {
        cg_err(c->g, c->n, "lea requires a register and a memory operand");
        return 0;
    }
    w = sfx ? sfx : (o[0].width == 2 ? 2 : 4);
    a_prefix(c, &o[1], w);
    a_emit(c, 0x8D);
    a_modrm(c, o[0].reg, &o[1]);
    return 1;
}

static int asm_pushpop(AsmCtx *c, int is_pop, int sfx, AOp *o, int n)
{
    int w;
    static const unsigned char pushseg[6] = { 0x06, 0x0E, 0x16, 0x1E, 0, 0 };
    static const unsigned char popseg[6] = { 0x07, 0, 0x17, 0x1F, 0, 0 };

    if (!a_need(c, is_pop ? "pop" : "push", n, 1))
        return 0;
    if (o[0].kind == AOP_SEG) {
        int s = o[0].reg;
        /* M19c: Intel syntax `push fs` defaults to the 16-bit segment push
         * (66 prefix), exactly like Clang/GAS; AT&T defaults to 32-bit. */
        if (sfx == 2 || (sfx == 0 && c->intel))
            a_emit(c, 0x66);
        if (s == 4) {
            a_emit(c, 0x0F);
            a_emit(c, (unsigned int)(is_pop ? 0xA1 : 0xA0));
        } else if (s == 5) {
            a_emit(c, 0x0F);
            a_emit(c, (unsigned int)(is_pop ? 0xA9 : 0xA8));
        } else if (is_pop && s == 1) {
            cg_err(c->g, c->n, "cannot pop cs");
        } else {
            a_emit(c, (unsigned int)(is_pop ? popseg[s] : pushseg[s]));
        }
        return 1;
    }
    if (a_isreg(&o[0])) {
        w = sfx ? sfx : (o[0].width == 2 ? 2 : 4);
        if (w == 2)
            a_emit(c, 0x66);
        a_emit(c, (unsigned int)((is_pop ? 0x58 : 0x50) + o[0].reg));
        return 1;
    }
    if (o[0].kind == AOP_MEM) {
        w = sfx ? sfx : (o[0].width == 2 ? 2 : 4);
        a_prefix(c, &o[0], w);
        a_emit(c, (unsigned int)(is_pop ? 0x8F : 0xFF));
        a_modrm(c, is_pop ? 0 : 6, &o[0]);
        return 1;
    }
    if (!is_pop && o[0].kind == AOP_IMM) {
        w = sfx ? sfx : 4;
        if (w == 2) {
            a_emit(c, 0x66);
            a_emit(c, 0x68);
            a_imm_value(c, &o[0], 2);
        } else if (a_imm8(&o[0])) {
            a_emit(c, 0x6A);
            a_emit(c, (unsigned int)o[0].disp);
        } else {
            a_emit(c, 0x68);
            a_imm_value(c, &o[0], 4);
        }
        return 1;
    }
    cg_err(c->g, c->n, "unsupported %s operand", is_pop ? "pop" : "push");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Conditions, branches and control flow                               */
/* ------------------------------------------------------------------ */

static int asm_cond(const char *s)
{
    static const struct {
        const char *n;
        int cc;
    } t[] = {
        { "o", 0 }, { "no", 1 }, { "b", 2 }, { "c", 2 }, { "nae", 2 },
        { "ae", 3 }, { "nb", 3 }, { "nc", 3 }, { "e", 4 }, { "z", 4 },
        { "ne", 5 }, { "nz", 5 }, { "be", 6 }, { "na", 6 },
        { "a", 7 }, { "nbe", 7 }, { "s", 8 }, { "ns", 9 },
        { "p", 10 }, { "pe", 10 }, { "np", 11 }, { "po", 11 },
        { "l", 12 }, { "nge", 12 }, { "ge", 13 }, { "nl", 13 },
        { "le", 14 }, { "ng", 14 }, { "g", 15 }, { "nle", 15 }
    };
    int i;
    for (i = 0; i < (int)(sizeof(t) / sizeof(t[0])); i++)
        if (strcmp(s, t[i].n) == 0)
            return t[i].cc;
    return -1;
}

static int asm_goto_index(AsmCtx *c, const char *name)
{
    const char *p;
    int id = 0, k = 0, n = 0;

    if (!c->n || !c->n->asm_is_goto || !name)
        return -1;
    if (strncmp(name, "__minicc_cgoto_", 15) != 0)
        return -1;
    p = name + 15;
    while (*p >= '0' && *p <= '9') { id = id * 10 + (*p - '0'); p++; n++; }
    if (n == 0 || *p != '_') return -1;
    p++;
    n = 0;
    while (*p >= '0' && *p <= '9') { k = k * 10 + (*p - '0'); p++; n++; }
    if (n == 0 || *p) return -1;
    if (id != c->id || k < 0 || k >= c->ngoto)
        return -1;
    return k;
}

static int asm_goto_label(AsmCtx *c, int k)
{
    if (c->tramp[k] >= 0)
        return c->tramp[k];
    return cg_lookup_c_label(c->g, c->n->asm_goto_labels[k]);
}

static void a_direct_branch(AsmCtx *c, int cc, const AOp *t, int is_call)
{
    int g = asm_goto_index(c, t->sym);
    if (g >= 0) {
        int lbl = asm_goto_label(c, g);
        if (cc >= 0)
            emit_jcc_label(c->g, cc, lbl);
        else if (is_call) {
            /* A `call` to an asm-goto label is not a normal GCC shape; emit a
             * relative call through the same internal label fixups. */
            cg_err(c->g, c->n, "call to an asm goto label is unsupported");
        } else {
            emit_jmp_label(c->g, lbl);
        }
        return;
    }
    if (cc >= 0) {
        a_emit(c, 0x0F);
        a_emit(c, (unsigned int)(0x80 | cc));
    } else {
        a_emit(c, (unsigned int)(is_call ? 0xE8 : 0xE9));
    }
    if (t->num >= 0) {
        a_rel_ref(c, NULL, t->num, t->dir, t->disp);
    } else if (t->sym) {
        a_rel_ref(c, t->sym, -1, 0, t->disp);
    } else {
        int off = a_off(c);
        a_emit32(c, (unsigned int)(t->disp - (off + 4)));
    }
}

static int asm_jcc(AsmCtx *c, int cc, AOp *o, int n)
{
    if (!a_need(c, "jcc", n, 1))
        return 0;
    if (o[0].kind != AOP_BRANCH && o[0].kind != AOP_IMM) {
        cg_err(c->g, c->n, "conditional jump needs a branch target");
        return 0;
    }
    a_direct_branch(c, cc, &o[0], 0);
    return 1;
}

static int asm_loop(AsmCtx *c, const char *m, AOp *o, int n)
{
    int opc;
    if (!a_need(c, m, n, 1))
        return 0;
    if (strcmp(m, "loop") == 0) opc = 0xE2;
    else if (strcmp(m, "loope") == 0 || strcmp(m, "loopz") == 0) opc = 0xE1;
    else if (strcmp(m, "loopne") == 0 || strcmp(m, "loopnz") == 0) opc = 0xE0;
    else if (strcmp(m, "jecxz") == 0 || strcmp(m, "jcxz") == 0) opc = 0xE3;
    else return 0;
    /* M19c: in 32-bit mode `jcxz` tests CX and needs the 67 address-size
     * prefix; `jecxz` is the unprefixed form. */
    if (strcmp(m, "jcxz") == 0)
        a_emit(c, 0x67);
    a_emit(c, (unsigned int)opc);
    if (o[0].num >= 0)
        a_rel8_ref(c, NULL, o[0].num, o[0].dir, o[0].disp);
    else if (o[0].sym)
        a_rel8_ref(c, o[0].sym, -1, 0, o[0].disp);
    else {
        int off = a_off(c);
        a_emit(c, (unsigned int)(o[0].disp - (off + 1)));
    }
    return 1;
}

static int asm_calljmp(AsmCtx *c, const char *m, AOp *o, int n)
{
    int is_call = strcmp(m, "call") == 0 || strcmp(m, "lcall") == 0;
    int is_far = strcmp(m, "ljmp") == 0 || strcmp(m, "lcall") == 0 ||
                 (n == 1 && o[0].kind == AOP_MEM && o[0].width == 6);
    int indirect, digit;

    if (is_far) {
        if (n != 1 && n != 2)
            return a_need(c, m, n, 2) ? 1 : 1;
    } else if (n != 1) {
        return a_need(c, m, n, 1) ? 1 : 1;
    }
    indirect = o[0].indirect || a_isreg(&o[0]) ||
               (o[0].kind == AOP_MEM);
    if (!indirect) {
        if (is_far) {
            if (n != 2) {
                cg_err(c->g, c->n, "far %s needs a segment and an offset",
                       is_call ? "call" : "jmp");
                return 0;
            }
            a_emit(c, (unsigned int)(strcmp(m, "ljmp") == 0 ? 0xEA : 0x9A));
            if (o[0].num >= 0)
                a_abs_ref(c, NULL, o[0].num, o[0].dir, o[0].disp);
            else if (o[0].sym)
                a_abs_ref(c, o[0].sym, -1, 0, o[0].disp);
            else
                a_emit32(c, (unsigned int)o[0].disp);
            a_emit16(c, (unsigned int)(o[1].disp & 0xFFFF));
            return 1;
        }
        a_direct_branch(c, -1, &o[0], is_call);
        return 1;
    }
    if (!a_isreg(&o[0]) && o[0].kind != AOP_MEM) {
        cg_err(c->g, c->n, "bad indirect %s operand", m);
        return 0;
    }
    if (is_call) digit = is_far ? 3 : 2;
    else digit = is_far ? 5 : 4;
    a_prefix(c, &o[0], 4);
    a_emit(c, 0xFF);
    a_modrm(c, digit, &o[0]);
    return 1;
}

static int asm_ret(AsmCtx *c, const char *m, AOp *o, int n)
{
    int far = strcmp(m, "lret") == 0 || strcmp(m, "retf") == 0;
    if (n == 0) {
        a_emit(c, far ? 0xCB : 0xC3);
        return 1;
    }
    if (n == 1 && o[0].kind == AOP_IMM) {
        a_emit(c, far ? 0xCA : 0xC2);
        a_emit16(c, (unsigned int)(o[0].disp & 0xFFFF));
        return 1;
    }
    cg_err(c->g, c->n, "bad ret operand");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Port I/O and string instructions                                    */
/* ------------------------------------------------------------------ */

static int asm_inout(AsmCtx *c, const char *m, AOp *o, int n)
{
    int w, is_out, port_imm;

    if (m[0] == 'i')
        is_out = 0;
    else
        is_out = 1;
    if (m[2] == 'b') w = 1;
    else if (m[2] == 'w') w = 2;
    else if (m[2] == 'l') w = 4;
    else {
        /* Generic `in`/`out`: width comes from the register operand. */
        if (!a_need(c, m, n, 2))
            return 0;
        w = is_out ? a_w(&o[1], 4) : a_w(&o[0], 4);
    }
    if (!a_need(c, m, n, 2))
        return 0;
    if (is_out) {
        port_imm = o[0].kind == AOP_IMM;
        a_prefix(c, NULL, w);
        /* M19c: word/dword port I/O uses E7/EF, not E6/EE + only 0x66. */
        a_emit(c, (unsigned int)(port_imm ? (w == 1 ? 0xE6 : 0xE7)
                                         : (w == 1 ? 0xEE : 0xEF)));
        if (port_imm)
            a_emit(c, (unsigned int)(o[0].disp & 0xFF));
    } else {
        port_imm = o[1].kind == AOP_IMM;
        a_prefix(c, NULL, w);
        a_emit(c, (unsigned int)(port_imm ? (w == 1 ? 0xE4 : 0xE5)
                                         : (w == 1 ? 0xEC : 0xED)));
        if (port_imm)
            a_emit(c, (unsigned int)(o[1].disp & 0xFF));
    }
    return 1;
}

static int asm_string(AsmCtx *c, const char *m, int n)
{
    static const struct {
        const char *n;
        unsigned char b0, b1;
    } t[] = {
        { "movsb", 0xA4, 0 }, { "movsw", 0x66, 0xA5 }, { "movsl", 0xA5, 0 },
        { "movsd", 0xA5, 0 }, { "stosb", 0xAA, 0 }, { "stosw", 0x66, 0xAB },
        { "stosl", 0xAB, 0 }, { "stosd", 0xAB, 0 }, { "lodsb", 0xAC, 0 },
        { "lodsw", 0x66, 0xAD }, { "lodsl", 0xAD, 0 }, { "lodsd", 0xAD, 0 },
        { "scasb", 0xAE, 0 }, { "scasw", 0x66, 0xAF }, { "scasl", 0xAF, 0 },
        { "scasd", 0xAF, 0 }, { "cmpsb", 0xA6, 0 }, { "cmpsw", 0x66, 0xA7 },
        { "cmpsl", 0xA7, 0 }, { "cmpsd", 0xA7, 0 }, { "insb", 0x6C, 0 },
        { "insw", 0x66, 0x6D }, { "insl", 0x6D, 0 }, { "insd", 0x6D, 0 },
        { "outsb", 0x6E, 0 }, { "outsw", 0x66, 0x6F }, { "outsl", 0x6F, 0 },
        { "outsd", 0x6F, 0 }
    };
    int i;
    for (i = 0; i < (int)(sizeof(t) / sizeof(t[0])); i++) {
        if (strcmp(m, t[i].n) == 0) {
            if (n != 0) {
                cg_err(c->g, c->n, "'%s' takes no operands", m);
                return 0;
            }
            a_emit(c, t[i].b0);
            if (t[i].b1)
                a_emit(c, t[i].b1);
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* System / descriptor instructions                                    */
/* ------------------------------------------------------------------ */

static int asm_system(AsmCtx *c, const char *m, AOp *o, int n)
{
    static const struct {
        const char *n;
        int group;
        int digit;
    } t[] = {
        { "sldt", 0x00, 0 }, { "str", 0x00, 1 }, { "lldt", 0x00, 2 },
        { "ltr", 0x00, 3 }, { "sgdt", 0x01, 0 }, { "sidt", 0x01, 1 },
        { "lgdt", 0x01, 2 }, { "lidt", 0x01, 3 }, { "smsw", 0x01, 4 },
        { "lmsw", 0x01, 6 }, { "invlpg", 0x01, 7 }
    };
    int i, w;
    for (i = 0; i < (int)(sizeof(t) / sizeof(t[0])); i++) {
        if (strcmp(m, t[i].n) != 0)
            continue;
        if (!a_need(c, m, n, 1))
            return 0;
        if (!a_isreg(&o[0]) && o[0].kind != AOP_MEM) {
            cg_err(c->g, c->n, "%s needs a register or memory operand", m);
            return 0;
        }
        w = o[0].width == 2 ? 2 : 4;
        a_prefix(c, &o[0], 1);
        if (t[i].group == 0x00 && (t[i].digit == 0 || t[i].digit == 1) &&
            w == 2)
            a_emit(c, 0x66);
        if (t[i].group == 0x01 && (t[i].digit == 4 || t[i].digit == 6) &&
            w == 2)
            a_emit(c, 0x66);
        a_emit(c, 0x0F);
        a_emit(c, (unsigned int)t[i].group);
        a_modrm(c, t[i].digit, &o[0]);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* x87 floating point                                                  */
/* ------------------------------------------------------------------ */

static int x87_split(const char *m, const char **base, char *sfx)
{
    static const char *const bases[] = {
        "fisttp", "fistp", "fist", "fild", "fldcw", "fld", "fstp", "fst",
        "faddp", "fadd", "fmulp", "fmul", "fsubrp", "fsubp", "fsubr",
        "fsub", "fdivrp", "fdivp", "fdivr", "fdiv", "fiadd", "fimul",
        "fisubr", "fisub", "fidivr", "fidiv", "fcompp", "fcomp", "fcomip",
        "fcomi", "fcom", "fucompp", "fucomp", "fucomip", "fucomi", "fucom",
        "fnstcw", "fstcw", "fnstsw", "fstsw", "fnsave", "fsave", "frstor",
        "fxch", "ffree"
    };
    int i;
    int best = -1;
    int bestlen = 0;

    for (i = 0; i < (int)(sizeof(bases) / sizeof(bases[0])); i++) {
        int l = (int)strlen(bases[i]);
        const char *r;
        if (strncmp(m, bases[i], (size_t)l) != 0 || l <= bestlen)
            continue;
        r = m + l;
        if (r[0] == 0 || strcmp(r, "s") == 0 || strcmp(r, "l") == 0 ||
            strcmp(r, "t") == 0 || strcmp(r, "w") == 0 ||
            strcmp(r, "ll") == 0 || strcmp(r, "q") == 0) {
            best = i;
            bestlen = l;
        }
    }
    if (best < 0)
        return 0;
    *base = bases[best];
    strcpy(sfx, m + bestlen);
    return 1;
}

static int x87_float_width(const char *sfx)
{
    if (strcmp(sfx, "l") == 0) return 8;
    if (strcmp(sfx, "t") == 0) return 10;
    return 4;
}

static int x87_int_width(const char *sfx)
{
    if (strcmp(sfx, "q") == 0 || strcmp(sfx, "ll") == 0) return 8;
    if (strcmp(sfx, "l") == 0) return 4;
    return 2;
}

static int x87_fw(const char *sfx, const AOp *m)
{
    int w;
    if (sfx[0])
        return x87_float_width(sfx);
    w = m->width;
    if (w == 4 || w == 8 || w == 10)
        return w;
    return 4;
}

static int x87_iw(const char *sfx, const AOp *m)
{
    int w;
    if (sfx[0])
        return x87_int_width(sfx);
    w = m->width;
    if (w == 2 || w == 4 || w == 8)
        return w;
    return 4;
}

static void x87_mem(AsmCtx *c, int op1, int op2, int digit, const AOp *m)
{
    a_prefix(c, m, 0);
    if (op1 == 0x9B) {
        a_emit(c, 0x9B);
        a_emit(c, (unsigned int)op2);
    } else {
        a_emit(c, (unsigned int)op1);
        if (op2)
            a_emit(c, (unsigned int)op2);
    }
    a_modrm(c, digit, m);
}

static int x87_mem_form(AsmCtx *c, const char *base, const char *sfx,
                        const AOp *m)
{
    int w;
    if (strcmp(base, "fld") == 0) {
        w = x87_fw(sfx, m);
        if (w == 4) { x87_mem(c, 0xD9, 0, 0, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDD, 0, 0, m); return 1; }
        if (w == 10) { x87_mem(c, 0xDB, 0, 5, m); return 1; }
    } else if (strcmp(base, "fst") == 0) {
        w = x87_fw(sfx, m);
        if (w == 4) { x87_mem(c, 0xD9, 0, 2, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDD, 0, 2, m); return 1; }
    } else if (strcmp(base, "fstp") == 0) {
        w = x87_fw(sfx, m);
        if (w == 4) { x87_mem(c, 0xD9, 0, 3, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDD, 0, 3, m); return 1; }
        if (w == 10) { x87_mem(c, 0xDB, 0, 7, m); return 1; }
    } else if (strcmp(base, "fild") == 0) {
        w = x87_iw(sfx, m);
        if (w == 2) { x87_mem(c, 0xDF, 0, 0, m); return 1; }
        if (w == 4) { x87_mem(c, 0xDB, 0, 0, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDF, 0, 5, m); return 1; }
    } else if (strcmp(base, "fist") == 0) {
        w = x87_iw(sfx, m);
        if (w == 2) { x87_mem(c, 0xDF, 0, 2, m); return 1; }
        if (w == 4) { x87_mem(c, 0xDB, 0, 2, m); return 1; }
    } else if (strcmp(base, "fistp") == 0) {
        w = x87_iw(sfx, m);
        if (w == 2) { x87_mem(c, 0xDF, 0, 3, m); return 1; }
        if (w == 4) { x87_mem(c, 0xDB, 0, 3, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDF, 0, 7, m); return 1; }
    } else if (strcmp(base, "fisttp") == 0) {
        w = x87_iw(sfx, m);
        if (w == 2) { x87_mem(c, 0xDF, 0, 1, m); return 1; }
        if (w == 4) { x87_mem(c, 0xDB, 0, 1, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDD, 0, 1, m); return 1; }
    } else if (strcmp(base, "fadd") == 0 || strcmp(base, "fmul") == 0 ||
               strcmp(base, "fsub") == 0 || strcmp(base, "fsubr") == 0 ||
               strcmp(base, "fdiv") == 0 || strcmp(base, "fdivr") == 0) {
        int digit = strcmp(base, "fadd") == 0 ? 0 :
                    strcmp(base, "fmul") == 0 ? 1 :
                    strcmp(base, "fsub") == 0 ? 4 :
                    strcmp(base, "fsubr") == 0 ? 5 :
                    strcmp(base, "fdiv") == 0 ? 6 : 7;
        w = x87_fw(sfx, m);
        if (w == 4) { x87_mem(c, 0xD8, 0, digit, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDC, 0, digit, m); return 1; }
    } else if (strcmp(base, "fcom") == 0 || strcmp(base, "fcomp") == 0) {
        int digit = strcmp(base, "fcom") == 0 ? 2 : 3;
        w = x87_fw(sfx, m);
        if (w == 4) { x87_mem(c, 0xD8, 0, digit, m); return 1; }
        if (w == 8) { x87_mem(c, 0xDC, 0, digit, m); return 1; }
    } else if (strcmp(base, "fiadd") == 0 || strcmp(base, "fimul") == 0 ||
               strcmp(base, "fisub") == 0 || strcmp(base, "fisubr") == 0 ||
               strcmp(base, "fidiv") == 0 || strcmp(base, "fidivr") == 0) {
        int digit = strcmp(base, "fiadd") == 0 ? 0 :
                    strcmp(base, "fimul") == 0 ? 1 :
                    strcmp(base, "fisub") == 0 ? 4 :
                    strcmp(base, "fisubr") == 0 ? 5 :
                    strcmp(base, "fidiv") == 0 ? 6 : 7;
        w = x87_iw(sfx, m);
        if (w == 2) { x87_mem(c, 0xDE, 0, digit, m); return 1; }
        if (w == 4) { x87_mem(c, 0xDA, 0, digit, m); return 1; }
    } else if (strcmp(base, "fldcw") == 0) {
        x87_mem(c, 0xD9, 0, 5, m); return 1;
    } else if (strcmp(base, "fnstcw") == 0) {
        x87_mem(c, 0xD9, 0, 7, m); return 1;
    } else if (strcmp(base, "fstcw") == 0) {
        x87_mem(c, 0x9B, 0xD9, 7, m); return 1;
    } else if (strcmp(base, "fnstsw") == 0) {
        x87_mem(c, 0xDD, 0, 7, m); return 1;
    } else if (strcmp(base, "fstsw") == 0) {
        x87_mem(c, 0x9B, 0xDD, 7, m); return 1;
    } else if (strcmp(base, "fnsave") == 0) {
        x87_mem(c, 0xDD, 0, 6, m); return 1;
    } else if (strcmp(base, "fsave") == 0) {
        x87_mem(c, 0x9B, 0xDD, 6, m); return 1;
    } else if (strcmp(base, "frstor") == 0) {
        x87_mem(c, 0xDD, 0, 4, m); return 1;
    }
    return 0;
}

static int asm_x87(AsmCtx *c, const char *m, AOp *o, int n)
{
    const char *base;
    char sfx[4];
    int i;

    if (!x87_split(m, &base, sfx)) {
        return 0;
    }

    if (n == 1 && o[0].kind == AOP_MEM)
        return x87_mem_form(c, base, sfx, &o[0]);

    if (n == 1 && o[0].kind == AOP_REG && o[0].reg == 0 &&
        o[0].width == 2) {
        if (strcmp(base, "fnstsw") == 0) { a_emit(c, 0xDF); a_emit(c, 0xE0); return 1; }
        if (strcmp(base, "fstsw") == 0) { a_emit(c, 0x9B); a_emit(c, 0xDF); a_emit(c, 0xE0); return 1; }
    }

    if (n == 0) {
        if (strcmp(base, "faddp") == 0) { a_emit(c, 0xDE); a_emit(c, 0xC1); return 1; }
        if (strcmp(base, "fmulp") == 0) { a_emit(c, 0xDE); a_emit(c, 0xC9); return 1; }
        /* M19c: in AT&T syntax GNU as also swaps the implied st(0),st(1)
         * forms of fsubp/fdivp (and their `r` counterparts). */
        if (strcmp(base, "fsubp") == 0) { a_emit(c, 0xDE); a_emit(c, c->intel ? 0xE9 : 0xE1); return 1; }
        if (strcmp(base, "fsubrp") == 0) { a_emit(c, 0xDE); a_emit(c, c->intel ? 0xE1 : 0xE9); return 1; }
        if (strcmp(base, "fdivp") == 0) { a_emit(c, 0xDE); a_emit(c, c->intel ? 0xF9 : 0xF1); return 1; }
        if (strcmp(base, "fdivrp") == 0) { a_emit(c, 0xDE); a_emit(c, c->intel ? 0xF1 : 0xF9); return 1; }
        if (strcmp(base, "fcompp") == 0) { a_emit(c, 0xDE); a_emit(c, 0xD9); return 1; }
        if (strcmp(base, "fucompp") == 0) { a_emit(c, 0xDA); a_emit(c, 0xE9); return 1; }
        if (strcmp(base, "fxch") == 0) { a_emit(c, 0xD9); a_emit(c, 0xC9); return 1; }
        if (strcmp(base, "fcom") == 0) { a_emit(c, 0xD8); a_emit(c, 0xD1); return 1; }
        if (strcmp(base, "fcomp") == 0) { a_emit(c, 0xD8); a_emit(c, 0xD9); return 1; }
        if (strcmp(base, "fnstsw") == 0) { a_emit(c, 0xDF); a_emit(c, 0xE0); return 1; }
        if (strcmp(base, "fstsw") == 0) { a_emit(c, 0x9B); a_emit(c, 0xDF); a_emit(c, 0xE0); return 1; }
        cg_err(c->g, c->n, "'%s' needs an operand", m);
        return 0;
    }

    if (n == 1 && o[0].kind == AOP_ST) {
        i = o[0].reg;
        if (strcmp(base, "fld") == 0) { a_emit(c, 0xD9); a_emit(c, (unsigned int)(0xC0 + i)); return 1; }
        if (strcmp(base, "fst") == 0) { a_emit(c, 0xDD); a_emit(c, (unsigned int)(0xD0 + i)); return 1; }
        if (strcmp(base, "fstp") == 0) { a_emit(c, 0xDD); a_emit(c, (unsigned int)(0xD8 + i)); return 1; }
        if (strcmp(base, "fxch") == 0) { a_emit(c, 0xD9); a_emit(c, (unsigned int)(0xC8 + i)); return 1; }
        if (strcmp(base, "ffree") == 0) { a_emit(c, 0xDD); a_emit(c, (unsigned int)(0xC0 + i)); return 1; }
        if (strcmp(base, "fcom") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xD0 + i)); return 1; }
        if (strcmp(base, "fcomp") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xD8 + i)); return 1; }
        if (strcmp(base, "fucom") == 0) { a_emit(c, 0xDD); a_emit(c, (unsigned int)(0xE0 + i)); return 1; }
        if (strcmp(base, "fucomp") == 0) { a_emit(c, 0xDD); a_emit(c, (unsigned int)(0xE8 + i)); return 1; }
        if (strcmp(base, "fcomi") == 0) { a_emit(c, 0xDB); a_emit(c, (unsigned int)(0xF0 + i)); return 1; }
        if (strcmp(base, "fcomip") == 0) { a_emit(c, 0xDF); a_emit(c, (unsigned int)(0xF0 + i)); return 1; }
        if (strcmp(base, "fucomi") == 0) { a_emit(c, 0xDB); a_emit(c, (unsigned int)(0xE8 + i)); return 1; }
        if (strcmp(base, "fucomip") == 0) { a_emit(c, 0xDF); a_emit(c, (unsigned int)(0xE8 + i)); return 1; }
        if (strcmp(base, "fadd") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xC0 + i)); return 1; }
        if (strcmp(base, "fmul") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xC8 + i)); return 1; }
        if (strcmp(base, "fsub") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xE0 + i)); return 1; }
        if (strcmp(base, "fsubr") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xE8 + i)); return 1; }
        if (strcmp(base, "fdiv") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xF0 + i)); return 1; }
        if (strcmp(base, "fdivr") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xF8 + i)); return 1; }
        cg_err(c->g, c->n, "bad x87 register operand for '%s'", m);
        return 0;
    }

    if (n == 2 && o[0].kind == AOP_ST && o[1].kind == AOP_ST) {
        int dst = o[0].reg;
        int src = o[1].reg;
        int dbase;
        if (strcmp(base, "faddp") == 0) { a_emit(c, 0xDE); a_emit(c, (unsigned int)(0xC0 + dst)); return 1; }
        if (strcmp(base, "fmulp") == 0) { a_emit(c, 0xDE); a_emit(c, (unsigned int)(0xC8 + dst)); return 1; }
        /* M19c: GNU as (and Clang's integrated assembler) swap the
         * non-commutative x87 mnemonic when the AT&T destination is st(i)
         * (i != 0): `fsubp %st,%st(1)` encodes FSUBRP st(1),st.  Match the
         * reference assembler exactly rather than "fixing" its oddity. */
        if (strcmp(base, "fsubp") == 0) {
            a_emit(c, 0xDE);
            a_emit(c, (unsigned int)((c->intel ? 0xE8 : 0xE0) + dst));
            return 1;
        }
        if (strcmp(base, "fsubrp") == 0) {
            a_emit(c, 0xDE);
            a_emit(c, (unsigned int)((c->intel ? 0xE0 : 0xE8) + dst));
            return 1;
        }
        if (strcmp(base, "fdivp") == 0) {
            a_emit(c, 0xDE);
            a_emit(c, (unsigned int)((c->intel ? 0xF8 : 0xF0) + dst));
            return 1;
        }
        if (strcmp(base, "fdivrp") == 0) {
            a_emit(c, 0xDE);
            a_emit(c, (unsigned int)((c->intel ? 0xF0 : 0xF8) + dst));
            return 1;
        }
        if (strcmp(base, "fadd") == 0) dbase = 0xC0;
        else if (strcmp(base, "fmul") == 0) dbase = 0xC8;
        else if (strcmp(base, "fsub") == 0) dbase = 0xE0;
        else if (strcmp(base, "fsubr") == 0) dbase = 0xE8;
        else if (strcmp(base, "fdiv") == 0) dbase = 0xF0;
        else if (strcmp(base, "fdivr") == 0) dbase = 0xF8;
        else dbase = -1;
        if (dbase >= 0) {
            if (dst == 0) {
                a_emit(c, 0xD8);
                a_emit(c, (unsigned int)(dbase + src));
            } else if (src == 0) {
                int rbase;
                /* AT&T: `fsub %st,%st(i)` assembles to FSUBR st(i),st (and
                 * vice versa); Intel keeps the written mnemonic. */
                if (strcmp(base, "fsub") == 0) rbase = c->intel ? 0xE8 : 0xE0;
                else if (strcmp(base, "fsubr") == 0) rbase = c->intel ? 0xE0 : 0xE8;
                else if (strcmp(base, "fdiv") == 0) rbase = c->intel ? 0xF8 : 0xF0;
                else if (strcmp(base, "fdivr") == 0) rbase = c->intel ? 0xF0 : 0xF8;
                else rbase = dbase;
                a_emit(c, 0xDC);
                a_emit(c, (unsigned int)(rbase + dst));
            } else {
                cg_err(c->g, c->n, "one x87 operand must be st(0)");
                return 0;
            }
            return 1;
        }
        if (strcmp(base, "fcom") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xD0 + src)); return 1; }
        if (strcmp(base, "fcomp") == 0) { a_emit(c, 0xD8); a_emit(c, (unsigned int)(0xD8 + src)); return 1; }
        if (strcmp(base, "fucom") == 0) { a_emit(c, 0xDD); a_emit(c, (unsigned int)(0xE0 + src)); return 1; }
        if (strcmp(base, "fucomp") == 0) { a_emit(c, 0xDD); a_emit(c, (unsigned int)(0xE8 + src)); return 1; }
        if (strcmp(base, "fcomi") == 0) { a_emit(c, 0xDB); a_emit(c, (unsigned int)(0xF0 + src)); return 1; }
        if (strcmp(base, "fcomip") == 0) { a_emit(c, 0xDF); a_emit(c, (unsigned int)(0xF0 + src)); return 1; }
        if (strcmp(base, "fucomi") == 0) { a_emit(c, 0xDB); a_emit(c, (unsigned int)(0xE8 + src)); return 1; }
        if (strcmp(base, "fucomip") == 0) { a_emit(c, 0xDF); a_emit(c, (unsigned int)(0xE8 + src)); return 1; }
    }

    cg_err(c->g, c->n, "unsupported x87 instruction form '%s'", m);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Simple opcode table and dispatcher                                  */
/* ------------------------------------------------------------------ */

static const struct {
    const char *n;
    unsigned char b0, b1, b2;
} asm_simple[] = {
    { "cli", 0xFA, 0, 0 }, { "sti", 0xFB, 0, 0 }, { "hlt", 0xF4, 0, 0 },
    { "cld", 0xFC, 0, 0 }, { "std", 0xFD, 0, 0 }, { "clc", 0xF8, 0, 0 },
    { "stc", 0xF9, 0, 0 }, { "cmc", 0xF5, 0, 0 }, { "nop", 0x90, 0, 0 },
    { "pause", 0xF3, 0x90, 0 }, { "ud2", 0x0F, 0x0B, 0 },
    { "cpuid", 0x0F, 0xA2, 0 }, { "rdtsc", 0x0F, 0x31, 0 },
    { "rdmsr", 0x0F, 0x32, 0 }, { "wrmsr", 0x0F, 0x30, 0 },
    { "wbinvd", 0x0F, 0x09, 0 }, { "invd", 0x0F, 0x08, 0 },
    { "clts", 0x0F, 0x06, 0 }, { "xlat", 0xD7, 0, 0 },
    { "xlatb", 0xD7, 0, 0 }, { "lahf", 0x9F, 0, 0 },
    { "sahf", 0x9E, 0, 0 }, { "cbw", 0x66, 0x98, 0 },
    { "cbtw", 0x66, 0x98, 0 }, { "cwde", 0x98, 0, 0 },
    { "cwtl", 0x98, 0, 0 }, { "cwd", 0x66, 0x99, 0 },
    { "cwtd", 0x66, 0x99, 0 }, { "cdq", 0x99, 0, 0 },
    { "cltd", 0x99, 0, 0 }, { "pusha", 0x60, 0, 0 },
    { "pushad", 0x60, 0, 0 }, { "popa", 0x61, 0, 0 },
    { "popad", 0x61, 0, 0 }, { "pushf", 0x9C, 0, 0 },
    { "pushfd", 0x9C, 0, 0 }, { "pushfl", 0x9C, 0, 0 },
    { "popf", 0x9D, 0, 0 }, { "popfd", 0x9D, 0, 0 },
    { "popfl", 0x9D, 0, 0 }, { "leave", 0xC9, 0, 0 },
    { "iret", 0xCF, 0, 0 }, { "iretl", 0xCF, 0, 0 },
    { "iretd", 0xCF, 0, 0 }, { "int3", 0xCC, 0, 0 },
    { "into", 0xCE, 0, 0 }, { "fwait", 0x9B, 0, 0 },
    { "wait", 0x9B, 0, 0 }, { "fninit", 0xDB, 0xE3, 0 },
    { "finit", 0x9B, 0xDB, 0xE3 }, { "fnclex", 0xDB, 0xE2, 0 },
    { "fclex", 0x9B, 0xDB, 0xE2 }, { "fldz", 0xD9, 0xEE, 0 },
    { "fld1", 0xD9, 0xE8, 0 }, { "fldpi", 0xD9, 0xEB, 0 },
    { "fldl2t", 0xD9, 0xE9, 0 }, { "fldl2e", 0xD9, 0xEA, 0 },
    { "fldlg2", 0xD9, 0xEC, 0 }, { "fldln2", 0xD9, 0xED, 0 },
    { "fsqrt", 0xD9, 0xFA, 0 }, { "fsin", 0xD9, 0xFE, 0 },
    { "fcos", 0xD9, 0xFF, 0 }, { "fsincos", 0xD9, 0xFB, 0 },
    { "fptan", 0xD9, 0xF2, 0 }, { "fpatan", 0xD9, 0xF3, 0 },
    { "fyl2x", 0xD9, 0xF1, 0 }, { "fyl2xp1", 0xD9, 0xF9, 0 },
    { "f2xm1", 0xD9, 0xF0, 0 }, { "fscale", 0xD9, 0xFD, 0 },
    { "fprem", 0xD9, 0xF8, 0 }, { "fprem1", 0xD9, 0xF5, 0 },
    { "frndint", 0xD9, 0xFC, 0 }, { "fabs", 0xD9, 0xE1, 0 },
    { "fchs", 0xD9, 0xE0, 0 }, { "ftst", 0xD9, 0xE4, 0 },
    { "fxam", 0xD9, 0xE5, 0 }, { "fnop", 0xD9, 0xD0, 0 },
    { "fdecstp", 0xD9, 0xF6, 0 }, { "fincstp", 0xD9, 0xF7, 0 }
};

static int asm_dispatch(AsmCtx *c, const char *m, int sfx, AOp *o, int n)
{
    int i, cc, digit;

    /* M19c: Clang's Intel-syntax assembler defaults `pushf`/`popf` to the
     * 16-bit forms (66 9C / 66 9D); AT&T syntax keeps the 32-bit forms. */
    if (c->intel && n == 0) {
        if (strcmp(m, "pushf") == 0) {
            a_emit(c, 0x66);
            a_emit(c, 0x9C);
            return 1;
        }
        if (strcmp(m, "popf") == 0) {
            a_emit(c, 0x66);
            a_emit(c, 0x9D);
            return 1;
        }
    }

    for (i = 0; i < (int)(sizeof(asm_simple) / sizeof(asm_simple[0])); i++) {
        if (strcmp(m, asm_simple[i].n) == 0) {
            if (n != 0)
                continue;
            a_emit(c, asm_simple[i].b0);
            if (asm_simple[i].b1)
                a_emit(c, asm_simple[i].b1);
            if (asm_simple[i].b2)
                a_emit(c, asm_simple[i].b2);
            return 1;
        }
    }

    if (m[0] == 'f')
        return asm_x87(c, m, o, n);

    if (m[0] == 'j' && asm_cond(m + 1) >= 0)
        return asm_jcc(c, asm_cond(m + 1), o, n);
    if (strncmp(m, "set", 3) == 0 && asm_cond(m + 3) >= 0) {
        cc = asm_cond(m + 3);
        if (!a_need(c, m, n, 1)) return 1;
        a_prefix(c, &o[0], 1);
        a_emit(c, 0x0F);
        a_emit(c, (unsigned int)(0x90 + cc));
        a_modrm(c, 0, &o[0]);
        return 1;
    }
    if (strncmp(m, "cmov", 4) == 0 && asm_cond(m + 4) >= 0) {
        int w;
        cc = asm_cond(m + 4);
        if (!a_need(c, m, n, 2)) return 1;
        w = a_w(&o[0], sfx ? sfx : 4);
        a_prefix(c, &o[1], w);
        a_emit(c, 0x0F);
        a_emit(c, (unsigned int)(0x40 + cc));
        a_modrm(c, o[0].reg, &o[1]);
        return 1;
    }

    if (strcmp(m, "int") == 0) {
        if (!a_need(c, "int", n, 1)) return 1;
        a_emit(c, 0xCD);
        a_emit(c, (unsigned int)(o[0].disp & 0xFF));
        return 1;
    }
    if (strcmp(m, "enter") == 0) {
        if (!a_need(c, "enter", n, 2)) return 1;
        a_emit(c, 0xC8);
        a_emit16(c, (unsigned int)(o[0].disp & 0xFFFF));
        a_emit(c, (unsigned int)(o[1].disp & 0x1F));
        return 1;
    }
    if (strcmp(m, "ret") == 0 || strcmp(m, "retl") == 0 ||
        strcmp(m, "retq") == 0 || strcmp(m, "lret") == 0 ||
        strcmp(m, "retf") == 0)
        return asm_ret(c, m, o, n);

    if (strncmp(m, "movz", 4) == 0 && strlen(m) == 6)
        return asm_movx(c, m, o, n);
    if (strncmp(m, "movs", 4) == 0 && strlen(m) == 6 &&
        (m[4] == 'b' || m[4] == 'w') && (m[5] == 'w' || m[5] == 'l'))
        return asm_movx(c, m, o, n);
    if (strcmp(m, "mov") == 0)
        return asm_mov(c, sfx, o, n);
    if (strcmp(m, "movzx") == 0 || strcmp(m, "movsx") == 0)
        return asm_movx(c, m, o, n);
    if (strcmp(m, "lea") == 0)
        return asm_lea(c, sfx, o, n);

    if (strcmp(m, "call") == 0 || strcmp(m, "jmp") == 0 ||
        strcmp(m, "lcall") == 0 || strcmp(m, "ljmp") == 0)
        return asm_calljmp(c, m, o, n);
    if (strcmp(m, "jecxz") == 0 || strcmp(m, "jcxz") == 0 ||
        strncmp(m, "loop", 4) == 0)
        return asm_loop(c, m, o, n);

    if (strcmp(m, "push") == 0)
        return asm_pushpop(c, 0, sfx, o, n);
    if (strcmp(m, "pop") == 0)
        return asm_pushpop(c, 1, sfx, o, n);

    digit = asm_alu_digit(m);
    if (digit >= 0)
        return asm_alu(c, digit, sfx, o, n);
    if (strcmp(m, "test") == 0)
        return asm_test(c, sfx, o, n);
    if (strcmp(m, "xchg") == 0)
        return asm_xchg(c, sfx, o, n);
    if (strcmp(m, "cmpxchg") == 0)
        return asm_cmpxchg(c, sfx, o, n, 0);
    if (strcmp(m, "xadd") == 0)
        return asm_cmpxchg(c, sfx, o, n, 1);
    if (strcmp(m, "cmpxchg8b") == 0) {
        if (!a_need(c, m, n, 1)) return 1;
        a_emit(c, 0x0F);
        a_emit(c, 0xC7);
        a_modrm(c, 1, &o[0]);
        return 1;
    }

    if (strcmp(m, "inc") == 0 || strcmp(m, "dec") == 0 ||
        strcmp(m, "not") == 0 || strcmp(m, "neg") == 0 ||
        strcmp(m, "mul") == 0 || strcmp(m, "div") == 0 ||
        strcmp(m, "idiv") == 0)
        return asm_unary(c, m, sfx, o, n);
    if (strcmp(m, "imul") == 0) {
        int w;
        if (n == 1)
            return asm_unary(c, m, sfx, o, n);
        if (n == 2 && a_isreg(&o[0]) && o[1].kind == AOP_IMM) {
            AOp tmp[2];
            tmp[0] = o[0];
            tmp[1] = o[1];
            w = a_w(&o[0], sfx);
            a_prefix(c, NULL, w);
            if (a_imm8(&o[1])) {
                a_emit(c, 0x6B);
                a_modrm(c, o[0].reg, &tmp[0]);
                a_emit(c, (unsigned int)o[1].disp);
            } else {
                a_emit(c, 0x69);
                a_modrm(c, o[0].reg, &tmp[0]);
                a_imm_value(c, &o[1], w == 2 ? 2 : 4);
            }
            return 1;
        }
        if (n == 2 && a_isreg(&o[0])) {
            w = a_w(&o[0], sfx);
            a_prefix(c, &o[1], w);
            a_emit(c, 0x0F);
            a_emit(c, 0xAF);
            a_modrm(c, o[0].reg, &o[1]);
            return 1;
        }
        if (n == 3 && a_isreg(&o[0]) &&
            (a_isreg(&o[1]) || o[1].kind == AOP_MEM) &&
            o[2].kind == AOP_IMM) {
            w = a_w(&o[0], sfx);
            a_prefix(c, NULL, w);
            if (a_imm8(&o[2])) {
                a_emit(c, 0x6B);
                a_modrm(c, o[0].reg, &o[1]);
                a_emit(c, (unsigned int)o[2].disp);
            } else {
                a_emit(c, 0x69);
                a_modrm(c, o[0].reg, &o[1]);
                a_imm_value(c, &o[2], w == 2 ? 2 : 4);
            }
            return 1;
        }
        cg_err(c->g, c->n, "unsupported imul form");
        return 1;
    }

    if (asm_shift(c, m, sfx, o, n))
        return 1;
    if (strcmp(m, "shld") == 0 || strcmp(m, "shrd") == 0)
        return asm_double_shift(c, m, sfx, o, n);
    if (strcmp(m, "bt") == 0 || strcmp(m, "bts") == 0 ||
        strcmp(m, "btr") == 0 || strcmp(m, "btc") == 0)
        return asm_bt(c, m, sfx, o, n);
    if (strcmp(m, "bsf") == 0 || strcmp(m, "bsr") == 0)
        return asm_bsx(c, m, o, n);
    if (strcmp(m, "bswap") == 0)
        return asm_bswap(c, o, n);

    if (strcmp(m, "in") == 0 || strcmp(m, "out") == 0)
        return asm_inout(c, m, o, n);
    if (strcmp(m, "inb") == 0 || strcmp(m, "inw") == 0 ||
        strcmp(m, "inl") == 0 || strcmp(m, "outb") == 0 ||
        strcmp(m, "outw") == 0 || strcmp(m, "outl") == 0)
        return asm_inout(c, m, o, n);

    if (asm_string(c, m, n))
        return 1;
    if (asm_system(c, m, o, n))
        return 1;

    return 0;
}

/* ------------------------------------------------------------------ */
/* Statement parsing                                                   */
/* ------------------------------------------------------------------ */

static int asm_is_branch_mnemonic(const char *m)
{
    char b[64];
    int len = (int)strlen(m);

    if (strcmp(m, "jmp") == 0 || strcmp(m, "call") == 0 ||
        strcmp(m, "ljmp") == 0 || strcmp(m, "lcall") == 0)
        return 1;
    if (m[0] == 'j' && asm_cond(m + 1) >= 0)
        return 1;
    if (strcmp(m, "jecxz") == 0 || strcmp(m, "jcxz") == 0)
        return 1;
    if (strncmp(m, "loop", 4) == 0)
        return 1;
    if (len > 2 && len < (int)sizeof(b) && m[len - 1] == 'l') {
        memcpy(b, m, (size_t)(len - 1));
        b[len - 1] = 0;
        if (strcmp(b, "jmp") == 0 || strcmp(b, "call") == 0 ||
            strcmp(b, "ljmp") == 0 || strcmp(b, "lcall") == 0)
            return 1;
    }
    return 0;
}

static int asm_split_operands(char *s, char **out, int max)
{
    int depth = 0;
    int quote = 0;
    int n = 0;
    char *start = s;
    char *p = s;

    while (*p) {
        int ch = (unsigned char)*p;
        if (quote) {
            if (ch == '\\' && p[1]) {
                p += 2;
                continue;
            }
            if (ch == quote)
                quote = 0;
        } else if (ch == '"' || ch == '\'') {
            quote = ch;
        } else if (ch == '(' || ch == '[' || ch == '{') {
            depth++;
        } else if (ch == ')' || ch == ']' || ch == '}') {
            if (depth > 0)
                depth--;
        } else if (ch == ',' && depth == 0) {
            *p = 0;
            if (n < max)
                out[n++] = asm_trim(start);
            start = p + 1;
        }
        p++;
    }
    if (n < max)
        out[n++] = asm_trim(start);
    return n;
}

static void asm_encode_stmt(AsmCtx *c, char *s)
{
    char *p;
    char mn[64];
    char base[64];
    char *opstr[4];
    AOp ops[4];
    int n, i, used, sfx, len;

    for (;;) {
        p = s;
        used = 0;
        while (asm_isalnum((unsigned char)*p) && used < (int)sizeof(mn) - 1)
            p++;
        used = (int)(p - s);
        if (used == 0 || used >= (int)sizeof(mn)) {
            cg_err(c->g, c->n, "bad assembly statement '%s'", s);
            return;
        }
        memcpy(mn, s, (size_t)used);
        mn[used] = 0;
        if (strcmp(mn, "lock") == 0) {
            a_emit(c, 0xF0);
        } else if (strcmp(mn, "rep") == 0 || strcmp(mn, "repe") == 0 ||
                   strcmp(mn, "repz") == 0) {
            a_emit(c, 0xF3);
        } else if (strcmp(mn, "repne") == 0 || strcmp(mn, "repnz") == 0) {
            a_emit(c, 0xF2);
        } else {
            break;
        }
        s = p;
        while (asm_ws((unsigned char)*s))
            s++;
        if (!*s) {
            cg_err(c->g, c->n, "assembly prefix '%s' has no instruction", mn);
            return;
        }
    }
    while (asm_ws((unsigned char)*p))
        p++;

    n = asm_split_operands(p, opstr, 4);
    if (n == 1 && opstr[0][0] == 0)
        n = 0;
    for (i = 0; i < n; i++) {
        asm_op_init(&ops[i]);
        if (c->intel) {
            if (!asm_intel_op(c, opstr[i], &ops[i],
                              asm_is_branch_mnemonic(mn)))
                return;
        } else {
            if (!asm_att_op(c, opstr[i], &ops[i],
                            asm_is_branch_mnemonic(mn)))
                return;
        }
    }
    if (!c->intel && strcmp(mn, "enter") != 0) {
        for (i = 0; i < n / 2; i++) {
            AOp t = ops[i];
            ops[i] = ops[n - 1 - i];
            ops[n - 1 - i] = t;
        }
    }

    if (asm_dispatch(c, mn, 0, ops, n))
        return;

    len = (int)strlen(mn);
    if (len > 2 && (mn[len - 1] == 'b' || mn[len - 1] == 'w' ||
                    mn[len - 1] == 'l')) {
        sfx = mn[len - 1] == 'b' ? 1 : (mn[len - 1] == 'w' ? 2 : 4);
        memcpy(base, mn, (size_t)(len - 1));
        base[len - 1] = 0;
        if (asm_dispatch(c, base, sfx, ops, n))
            return;
    }

    cg_err(c->g, c->n, "unsupported inline assembly instruction '%s'", mn);
}

static void asm_def_equ(AsmCtx *c, const char *name, int64_t value)
{
    AsmEqu *q = (AsmEqu *)cc_alloc(c->g->cc, (int)sizeof(AsmEqu));
    if (!q)
        return;
    q->name = asm_strdup(c->g, name);
    q->value = value;
    q->next = c->equs;
    c->equs = q;
}

static int asm_section_name(const char *s)
{
    while (asm_ws((unsigned char)*s))
        s++;
    if (strncmp(s, ".text", 5) == 0)
        return CG_SEC_TEXT;
    if (strncmp(s, ".rodata", 7) == 0)
        return CG_SEC_RODATA;
    if (strncmp(s, ".data", 5) == 0)
        return CG_SEC_DATA;
    if (strncmp(s, ".bss", 4) == 0)
        return CG_SEC_BSS;
    return -1;
}

static void asm_align_to(AsmCtx *c, int align, int fill)
{
    if (align < 1)
        align = 1;
    while ((a_off(c) % align) != 0)
        a_emit(c, (unsigned int)fill);
}

static void asm_emit_data_value(AsmCtx *c, int width, char *part)
{
    int64_t v = 0;
    const char *sym = NULL;
    int k;

    part = asm_trim(part);
    if (!*part)
        return;
    if (*part == '"') {
        const char *s = part + 1;
        while (*s && *s != '"') {
            int ch = (unsigned char)*s++;
            if (ch == '\\' && *s) {
                int e = (unsigned char)*s++;
                switch (e) {
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                case '0': ch = 0; break;
                case '\\': ch = '\\'; break;
                case '"': ch = '"'; break;
                default: ch = e; break;
                }
            }
            for (k = 0; k < width; k++)
                a_emit(c, (unsigned int)(ch >> (k * 8)));
        }
        return;
    }
    if (!asm_eval_sym(c, part, &v, &sym, 1)) {
        int lnum = -1, ldir = 0;
        if (asm_label_ref(part, &lnum, &ldir)) {
            if (width >= 4) {
                a_abs_ref(c, NULL, lnum, ldir, 0);
                for (k = 4; k < width; k++)
                    a_emit(c, 0);
            } else {
                for (k = 0; k < width; k++)
                    a_emit(c, 0);
            }
            return;
        }
        cg_err(c->g, c->n, "bad data expression '%s'", part);
        return;
    }
    if (sym) {
        if (width >= 4) {
            a_abs_ref(c, sym, -1, 0, (int)v);
            for (k = 4; k < width; k++)
                a_emit(c, 0);
        } else {
            for (k = 0; k < width; k++)
                a_emit(c, 0);
        }
        return;
    }
    for (k = 0; k < width; k++)
        a_emit(c, (unsigned int)(v >> (k * 8)));
}

static void asm_emit_data(AsmCtx *c, int width, char *args)
{
    char *parts[64];
    int n = asm_split_operands(args, parts, 64);
    int i;
    for (i = 0; i < n; i++)
        asm_emit_data_value(c, width, parts[i]);
}

static void asm_emit_ascii(AsmCtx *c, char *args, int nul)
{
    char *s = args;
    Buf b;
    buf_init(&b);
    for (;;) {
        while (*s && (asm_ws((unsigned char)*s) || *s == ','))
            s++;
        if (*s != '"')
            break;
        s++;
        while (*s && *s != '"') {
            int ch = (unsigned char)*s++;
            if (ch == '\\' && *s) {
                int e = (unsigned char)*s++;
                switch (e) {
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                case 'b': ch = '\b'; break;
                case 'f': ch = '\f'; break;
                case 'v': ch = '\v'; break;
                case 'a': ch = 7; break;
                case '\\': ch = '\\'; break;
                case '"': ch = '"'; break;
                case '\'': ch = '\''; break;
                case 'x': {
                    int hv = 0, k = 0;
                    while (k < 2 && *s) {
                        int h = (unsigned char)*s, d;
                        if (h >= '0' && h <= '9') d = h - '0';
                        else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                        else break;
                        hv = hv * 16 + d;
                        s++;
                        k++;
                    }
                    ch = hv;
                    break;
                }
                default:
                    if (e >= '0' && e <= '7') {
                        int ov = e - '0', k = 1;
                        while (k < 3 && *s >= '0' && *s <= '7') {
                            ov = ov * 8 + (*s - '0');
                            s++;
                            k++;
                        }
                        ch = ov;
                    } else {
                        ch = e;
                    }
                    break;
                }
            }
            buf_putc(&b, ch);
        }
        if (*s == '"')
            s++;
        if (nul)
            buf_putc(&b, 0);
    }
    {
        int i;
        for (i = 0; i < b.len; i++)
            a_emit(c, (unsigned int)(unsigned char)b.data[i]);
    }
    buf_free(&b);
}

static void asm_mark_global(AsmCtx *c, const char *name)
{
    AsmTopSym *p;
    Sym *s;
    if (!c->top || !c->topsyms)
        return;
    s = asm_top_sym_slow(c->g, c->topsyms, name, (int)strlen(name));
    if (!s)
        return;
    s->is_static = 0;
    for (p = *c->topsyms; p; p = p->next)
        if (strcmp(p->name, name) == 0)
            p->is_global = 1;
}

static void asm_directive(AsmCtx *c, char *s)
{
    char *p = s + 1;
    char name[64];
    char *arg;
    int used = 0;

    while (asm_isalnum((unsigned char)*p) && used < (int)sizeof(name) - 1)
        name[used++] = *p++;
    name[used] = 0;
    if (*p)
        p++;
    arg = asm_trim(p);

    if (strcmp(name, "intel_syntax") == 0) {
        c->intel = 1;
        c->prefix = strstr(arg, "prefix") && !strstr(arg, "noprefix");
        return;
    }
    if (strcmp(name, "att_syntax") == 0) {
        c->intel = 0;
        c->prefix = 1;
        return;
    }
    if (strcmp(name, "text") == 0) { c->sec = CG_SEC_TEXT; return; }
    if (strcmp(name, "data") == 0) { c->sec = CG_SEC_DATA; return; }
    if (strcmp(name, "rodata") == 0) { c->sec = CG_SEC_RODATA; return; }
    if (strcmp(name, "bss") == 0) { c->sec = CG_SEC_BSS; return; }
    if (strcmp(name, "section") == 0) {
        int s = asm_section_name(arg);
        if (s >= 0)
            c->sec = s;
        return;
    }
    if (strcmp(name, "type") == 0) {
        char *comma = strchr(arg, ',');
        if (comma && c->top && c->topsyms) {
            char nm[256];
            char *q = asm_trim(comma + 1);
            int k = 0;
            Sym *s;
            *comma = 0;
            while (asm_ws((unsigned char)arg[k]) && arg[k])
                k++;
            {
                char *start = arg + k;
                int n = (int)strlen(start);
                while (n > 0 && asm_ws((unsigned char)start[n - 1]))
                    n--;
                if (n >= (int)sizeof(nm))
                    n = (int)sizeof(nm) - 1;
                memcpy(nm, start, (size_t)n);
                nm[n] = 0;
            }
            s = asm_top_sym_slow(c->g, c->topsyms, nm, (int)strlen(nm));
            {
                AsmTopSym *p;
                for (p = *c->topsyms; p; p = p->next)
                    if (strcmp(p->name, nm) == 0) {
                        p->typed = 1;
                        break;
                    }
            }
            if (s) {
                if (*q == '@' || *q == '%')
                    q++;
                if (strcmp(q, "function") == 0)
                    s->kind = SYM_FUNC;
                else if (strcmp(q, "object") == 0)
                    s->kind = SYM_VAR;
            }
        }
        return;
    }
    if (strcmp(name, "code32") == 0 || strcmp(name, "code16") == 0 ||
        strcmp(name, "file") == 0 || strcmp(name, "ident") == 0 ||
        strcmp(name, "size") == 0 || strcmp(name, "org") == 0)
        return;
    if (strcmp(name, "globl") == 0 || strcmp(name, "global") == 0) {
        char *q = arg;
        while (*q) {
            char nm[256];
            int k = 0;
            while (*q && (asm_ws((unsigned char)*q) || *q == ','))
                q++;
            while (*q && !asm_ws((unsigned char)*q) && *q != ',' &&
                   k < (int)sizeof(nm) - 1)
                nm[k++] = *q++;
            nm[k] = 0;
            if (k)
                asm_mark_global(c, nm);
        }
        return;
    }
    if (strcmp(name, "local") == 0 || strcmp(name, "weak") == 0 ||
        strcmp(name, "extern") == 0)
        return;
    if (strcmp(name, "align") == 0 || strcmp(name, "balign") == 0) {
        char *comma = strchr(arg, ',');
        int64_t v = 0;
        const char *sy = NULL;
        int fill = c->sec == CG_SEC_TEXT ? 0x90 : 0;
        if (comma) {
            int64_t fv = 0;
            *comma = 0;
            if (asm_eval_sym(c, asm_trim(comma + 1), &fv, &sy, 0))
                fill = (int)fv & 0xFF;
        }
        if (asm_eval_sym(c, asm_trim(arg), &v, &sy, 0))
            asm_align_to(c, (int)v, fill);
        return;
    }
    if (strcmp(name, "p2align") == 0) {
        char *comma = strchr(arg, ',');
        int64_t v = 0;
        const char *sy = NULL;
        int fill = c->sec == CG_SEC_TEXT ? 0x90 : 0;
        if (comma) {
            int64_t fv = 0;
            *comma = 0;
            if (asm_eval_sym(c, asm_trim(comma + 1), &fv, &sy, 0))
                fill = (int)fv & 0xFF;
        }
        if (asm_eval_sym(c, asm_trim(arg), &v, &sy, 0)) {
            int a = (v >= 0 && v < 31) ? (1 << v) : 1;
            asm_align_to(c, a, fill);
        }
        return;
    }
    if (strcmp(name, "byte") == 0 || strcmp(name, "db") == 0) {
        asm_emit_data(c, 1, arg); return;
    }
    if (strcmp(name, "word") == 0 || strcmp(name, "short") == 0 ||
        strcmp(name, "hword") == 0 || strcmp(name, "value") == 0 ||
        strcmp(name, "2byte") == 0) {
        asm_emit_data(c, 2, arg); return;
    }
    if (strcmp(name, "long") == 0 || strcmp(name, "int") == 0 ||
        strcmp(name, "4byte") == 0) {
        asm_emit_data(c, 4, arg); return;
    }
    if (strcmp(name, "quad") == 0 || strcmp(name, "8byte") == 0) {
        asm_emit_data(c, 8, arg); return;
    }
    if (strcmp(name, "ascii") == 0) { asm_emit_ascii(c, arg, 0); return; }
    if (strcmp(name, "asciz") == 0 || strcmp(name, "string") == 0) {
        asm_emit_ascii(c, arg, 1);
        return;
    }
    if (strcmp(name, "zero") == 0 || strcmp(name, "space") == 0 ||
        strcmp(name, "skip") == 0) {
        char *comma = strchr(arg, ',');
        int64_t v = 0;
        const char *sy = NULL;
        int fill = 0;
        int i;
        if (comma)
            *comma = 0;
        if (asm_eval_sym(c, asm_trim(arg), &v, &sy, 0) && v > 0) {
            if (comma) {
                int64_t fv = 0;
                if (asm_eval_sym(c, asm_trim(comma + 1), &fv, &sy, 0))
                    fill = (int)fv & 0xFF;
            }
            for (i = 0; i < (int)v; i++)
                a_emit(c, (unsigned int)fill);
        }
        return;
    }
    if (strcmp(name, "equ") == 0 || strcmp(name, "set") == 0) {
        char *comma = strchr(arg, ',');
        int64_t v = 0;
        const char *sy = NULL;
        if (comma) {
            char *nm;
            *comma = 0;
            nm = asm_trim(arg);
            if (asm_eval_sym(c, asm_trim(comma + 1), &v, &sy, 0) && !sy)
                asm_def_equ(c, nm, v);
        }
        return;
    }
    if (strcmp(name, "comm") == 0 || strcmp(name, "lcomm") == 0) {
        char *comma = strchr(arg, ',');
        if (comma) {
            int64_t v = 0;
            const char *sy = NULL;
            char *nm;
            Sym *s;
            *comma = 0;
            nm = asm_trim(arg);
            if (c->top && asm_eval_sym(c, asm_trim(comma + 1), &v, &sy, 0) &&
                v > 0) {
                s = asm_top_sym_slow(c->g, c->topsyms, nm, (int)strlen(nm));
                if (s) {
                    s->is_defined = 1;
                    (void)cg_define_sym(c->g, s, CG_SEC_BSS,
                                        cg_sec_len(c->g, CG_SEC_BSS), (int)v);
                }
                {
                    int i;
                    for (i = 0; i < (int)v; i++)
                        cg_emit_sec8(c->g, CG_SEC_BSS, 0);
                }
            }
        }
        return;
    }
    /* Unknown directives are ignored, matching GNU as's tolerance for
     * toolchain annotations. */
}

static int asm_try_label(AsmCtx *c, char **ps)
{
    char *s = *ps;
    char *p;
    int num = 0;

    while (asm_ws((unsigned char)*s))
        s++;
    if (*s >= '0' && *s <= '9') {
        p = s;
        while (*p >= '0' && *p <= '9') {
            num = num * 10 + (*p - '0');
            p++;
        }
        if (*p == ':') {
            asm_def_label(c, NULL, num);
            *ps = asm_trim(p + 1);
            return 1;
        }
        return 0;
    }
    if (asm_isalpha((unsigned char)*s)) {
        p = s;
        while (asm_isalnum((unsigned char)*p))
            p++;
        if (*p == ':') {
            char save = *p;
            *p = 0;
            asm_def_label(c, s, -1);
            *p = save;
            *ps = asm_trim(p + 1);
            return 1;
        }
    }
    return 0;
}

static int asm_try_equ_assign(AsmCtx *c, char **ps)
{
    char *s = *ps;
    char *p = s;
    char nm[256];
    int n = 0;

    if (!asm_isalpha((unsigned char)*p))
        return 0;
    while (asm_isalnum((unsigned char)*p)) {
        if (n < (int)sizeof(nm) - 1)
            nm[n++] = *p;
        p++;
    }
    nm[n] = 0;
    while (asm_ws((unsigned char)*p))
        p++;
    if (*p == '=' && p[1] != '=') {
        int64_t v = 0;
        const char *sy = NULL;
        if (asm_eval_sym(c, asm_trim(p + 1), &v, &sy, 0) && !sy) {
            asm_def_equ(c, nm, v);
            return 1;
        }
    }
    return 0;
}

static void asm_statement(AsmCtx *c, char *s)
{
    while (asm_try_label(c, &s))
        ;
    s = asm_trim(s);
    if (!*s)
        return;
    if (*s == '.') {
        asm_directive(c, s);
        return;
    }
    if (asm_try_equ_assign(c, &s))
        return;
    asm_encode_stmt(c, s);
}

static void asm_assemble_text(AsmCtx *c, const char *text)
{
    const char *s = text ? text : "";
    Buf stmt;
    int quote = 0;
    int block = 0;

    buf_init(&stmt);
    while (*s) {
        int ch = (unsigned char)*s;
        if (block) {
            if (ch == '*' && s[1] == '/') {
                block = 0;
                s += 2;
            } else {
                s++;
            }
            continue;
        }
        if (quote) {
            buf_putc(&stmt, ch);
            if (ch == '\\' && s[1]) {
                s++;
                buf_putc(&stmt, (unsigned char)*s);
            } else if (ch == quote) {
                quote = 0;
            }
            s++;
            continue;
        }
        if (ch == '/' && s[1] == '*') {
            block = 1;
            s += 2;
            continue;
        }
        if (ch == '/' && s[1] == '/') {
            while (*s && *s != '\n')
                s++;
            continue;
        }
        if (ch == '#') {
            while (*s && *s != '\n')
                s++;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            quote = ch;
            buf_putc(&stmt, ch);
            s++;
            continue;
        }
        if (ch == '\n' || ch == ';' || ch == '\r') {
            if (stmt.len > 0) {
                buf_putc(&stmt, 0);
                c->seq++;
                asm_statement(c, stmt.data);
                stmt.len = 0;
            }
            s++;
            continue;
        }
        buf_putc(&stmt, ch);
        s++;
    }
    if (stmt.len > 0) {
        buf_putc(&stmt, 0);
        c->seq++;
        asm_statement(c, stmt.data);
    }
    buf_free(&stmt);
}

/* ------------------------------------------------------------------ */
/* GNU inline-asm template expansion                                   */
/* ------------------------------------------------------------------ */

static int asm_named_op(Node *n, const char *name, int len)
{
    int i;
    for (i = 0; i < n->asm_nops; i++)
        if (n->asm_ops[i].name[0] &&
            (int)strlen(n->asm_ops[i].name) == len &&
            strncmp(n->asm_ops[i].name, name, (size_t)len) == 0)
            return i;
    return -1;
}

static int asm_named_goto(Node *n, const char *name, int len)
{
    int i;
    for (i = 0; i < n->asm_ngoto; i++)
        if (n->asm_goto_labels[i] &&
            (int)strlen(n->asm_goto_labels[i]) == len &&
            strncmp(n->asm_goto_labels[i], name, (size_t)len) == 0)
            return i;
    return -1;
}

static void asm_expand_tmpl(AsmCtx *c, const char *s, Buf *out, int dialect);

static void asm_expand_braces(AsmCtx *c, const char *s, int len, Buf *out,
                              int dialect)
{
    const char *bar = NULL;
    int i;
    char *tmp;

    for (i = 0; i < len; i++)
        if (s[i] == '|') {
            bar = s + i;
            break;
        }
    if (!bar) {
        tmp = cc_strndup(c->g->cc, s, len);
        asm_expand_tmpl(c, tmp ? tmp : "", out, dialect);
        return;
    }
    if (dialect) {
        tmp = cc_strndup(c->g->cc, bar + 1, len - (int)(bar + 1 - s));
        asm_expand_tmpl(c, tmp ? tmp : "", out, dialect);
    } else {
        tmp = cc_strndup(c->g->cc, s, (int)(bar - s));
        asm_expand_tmpl(c, tmp ? tmp : "", out, dialect);
    }
}

static const char *asm_rname(int reg, int width, int high)
{
    if (reg < 0 || reg > 7)
        reg = 0;
    if (width == 1) {
        if (reg >= 4)
            return asm_r32n[reg];
        if (high)
            return asm_r8n[reg + 4];
        return asm_r8n[reg];
    }
    if (width == 2)
        return asm_r16n[reg];
    return asm_r32n[reg];
}

static int asm_mod_width(int mod, int def)
{
    switch (mod) {
    case 'b': return 1;
    case 'w': return 2;
    case 'k': return 4;
    case 'h': return 1;
    case 'q': return 4;
    default: break;
    }
    if (def == 1 || def == 2 || def == 4)
        return def;
    return 4;
}

static void asm_emit_imm_text(AsmOperand *op, int bare, Buf *out, int intel)
{
    if (!bare && !intel)
        buf_putc(out, '$');
    if (op->imm_has_val) {
        buf_printf(out, "%d", (int)op->imm_val);
    } else if (op->imm_sym) {
        const char *nm = op->imm_sym->asm_label ? op->imm_sym->asm_label
                                                : op->imm_sym->name;
        buf_puts(out, nm ? nm : "0");
    } else {
        buf_putc(out, '0');
    }
}

static void asm_expand_op(AsmCtx *c, AsmOperand *op, int mod, Buf *out,
                          int intel)
{
    int w, high = 0;
    const char *rn;

    if (op->is_x87) {
        buf_puts(out, intel ? "st(0)" : "%st(0)");
        return;
    }
    if (op->is_imm) {
        asm_emit_imm_text(op, mod == 'c', out, intel);
        return;
    }
    if (op->is_mem) {
        int reg = op->reg >= 0 ? op->reg : 0;
        if (intel) {
            buf_putc(out, '[');
            if (c->prefix)
                buf_putc(out, '%');
            buf_puts(out, asm_r32n[reg]);
            buf_putc(out, ']');
        } else {
            buf_putc(out, '(');
            buf_putc(out, '%');
            buf_puts(out, asm_r32n[reg]);
            buf_putc(out, ')');
        }
        return;
    }
    w = asm_mod_width(mod, op->width);
    high = mod == 'h';
    rn = asm_rname(op->reg >= 0 ? op->reg : 0, w, high);
    if (!intel)
        buf_putc(out, '%');
    buf_puts(out, rn);
}

static void asm_expand_index(AsmCtx *c, int idx, int mod, Buf *out,
                             int intel)
{
    Node *n = c->n;
    int gi = -1;
    char tok[64];

    if (mod == 'l') {
        if (idx >= n->asm_nops)
            gi = idx - n->asm_nops;
        else if (n->asm_nops == 0)
            gi = idx;
    }
    if (gi >= 0 && gi < n->asm_ngoto) {
        snprintf(tok, sizeof(tok), "__minicc_cgoto_%d_%d", c->id, gi);
        buf_puts(out, tok);
        return;
    }
    if (idx < 0 || idx >= n->asm_nops) {
        buf_putc(out, '%');
        buf_printf(out, "%d", idx);
        return;
    }
    asm_expand_op(c, &n->asm_ops[idx], mod, out, intel);
}

static void asm_expand_named(AsmCtx *c, const char *name, int len, int mod,
                             Buf *out, int intel)
{
    int idx = asm_named_op(c->n, name, len);
    if (idx >= 0) {
        asm_expand_index(c, idx, mod, out, intel);
        return;
    }
    idx = asm_named_goto(c->n, name, len);
    if (idx >= 0) {
        char tok[64];
        snprintf(tok, sizeof(tok), "__minicc_cgoto_%d_%d", c->id, idx);
        buf_puts(out, tok);
        return;
    }
    buf_puts(out, name);
}

static void asm_expand_tmpl(AsmCtx *c, const char *s, Buf *out, int dialect)
{
    while (*s) {
        /* M19c: an explicit `.att_syntax` / `.intel_syntax` directive in the
         * template changes how `%0`-style operands must be rendered even
         * though the enclosing -masm dialect differs.  Track it while
         * copying so every operand uses the assembler's current syntax. */
        if (*s == '.' && strncmp(s, ".att_syntax", 11) == 0)
            dialect = 0;
        else if (*s == '.' && strncmp(s, ".intel_syntax", 13) == 0)
            dialect = 1;
        if (*s == '{') {
            const char *end = strchr(s + 1, '}');
            if (end) {
                asm_expand_braces(c, s + 1, (int)(end - (s + 1)), out,
                                  dialect);
                s = end + 1;
                continue;
            }
        }
        if (*s != '%') {
            buf_putc(out, *s++);
            continue;
        }
        if (s[1] == '%') {
            buf_putc(out, '%');
            s += 2;
            continue;
        }
        if (s[1] == '=') {
            buf_printf(out, "%d", c->id);
            s += 2;
            continue;
        }
        if (s[1] == '|') {
            buf_putc(out, '|');
            s += 2;
            continue;
        }
        if (s[1] == '{') {
            const char *end = strchr(s + 2, '}');
            if (end) {
                asm_expand_braces(c, s + 2, (int)(end - (s + 2)), out,
                                  dialect);
                s = end + 1;
                continue;
            }
        }
        {
            int k = 1;
            int mod = 0;
            if ((s[1] == 'b' || s[1] == 'h' || s[1] == 'w' ||
                 s[1] == 'k' || s[1] == 'q' || s[1] == 'c' ||
                 s[1] == 'l') &&
                (s[2] == '[' || (s[2] >= '0' && s[2] <= '9'))) {
                mod = s[1];
                k = 2;
            }
            if (s[k] == '[') {
                const char *end = strchr(s + k + 1, ']');
                if (end) {
                    asm_expand_named(c, s + k + 1,
                                     (int)(end - (s + k + 1)), mod, out,
                                     dialect);
                    s = end + 1;
                    continue;
                }
            }
            if (s[k] >= '0' && s[k] <= '9') {
                int idx = 0;
                while (s[k] >= '0' && s[k] <= '9') {
                    idx = idx * 10 + (s[k] - '0');
                    k++;
                }
                asm_expand_index(c, idx, mod, out, dialect);
                s += k;
                continue;
            }
        }
        buf_putc(out, *s++);
    }
}

/* ------------------------------------------------------------------ */
/* Inline assembly operand allocation and lowering                     */
/* ------------------------------------------------------------------ */

static int asm_imm_range_ok(const char *cons, int64_t v)
{
    const char *p;
    for (p = cons; *p; p++) {
        switch (*p) {
        case 'I': if (v >= 0 && v <= 31) return 1; break;
        case 'J': if (v >= 0 && v <= 63) return 1; break;
        case 'K': if (v >= -128 && v <= 127) return 1; break;
        case 'M': if (v >= 0 && v <= 3) return 1; break;
        case 'N': if (v >= 0 && v <= 255) return 1; break;
        case 'i':
        case 'n':
        case 'g': return 1;
        default: break;
        }
    }
    return 0;
}

static int asm_alloc_one(int *used, int *forced, unsigned int clob,
                         int qonly)
{
    static const int all[6] = { 0, 1, 2, 3, 6, 7 };
    int i;
    int lim = qonly ? 4 : 6;

    (void)forced;
    for (i = 0; i < lim; i++) {
        int r = all[i];
        if (used[r])
            continue;
        if (clob & (1u << r))
            continue;
        used[r] = 1;
        return r;
    }
    return -1;
}

static void asm_load_slot_reg(CgGen *g, int reg, int slot)
{
    emit8(g, 0x8B);
    emit8(g, (unsigned int)(0x85 | (reg << 3)));
    emit32(g, (unsigned int)slot);
}

static void asm_store_slot_reg(CgGen *g, int reg, int slot)
{
    emit8(g, 0x89);
    emit8(g, (unsigned int)(0x85 | (reg << 3)));
    emit32(g, (unsigned int)slot);
}

static void asm_fp_store_slot(CgGen *g, int width, int slot)
{
    if (width == 4) {
        emit8(g, 0xD9);
        emit8(g, 0x9D);
    } else {
        emit8(g, 0xDD);
        emit8(g, 0x9D);
    }
    emit32(g, (unsigned int)slot);
}

static void asm_fp_load_slot(CgGen *g, int width, int slot)
{
    if (width == 4) {
        emit8(g, 0xD9);
        emit8(g, 0x85);
    } else {
        emit8(g, 0xDD);
        emit8(g, 0x85);
    }
    emit32(g, (unsigned int)slot);
}

static void asm_alloc_ops(CgGen *g, Node *n)
{
    int used[8];
    int forced[8];
    unsigned int clob = n->asm_clobber_mask;
    int i;

    memset(used, 0, sizeof(used));
    memset(forced, 0, sizeof(forced));

    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        const char *cs = op->cons;
        int fixed = -1, hasr = 0, hasm = 0, hasimm = 0, qonly = 0;
        int is64 = 0, isx = 0;

        op->is_mem = 0;
        op->is_imm = 0;
        op->is_x87 = 0;
        op->reg = -1;
        op->reg_hi = -1;
        if (op->match_op >= 0)
            continue;
        while (*cs == '=' || *cs == '+' || *cs == '&')
            cs++;
        for (; *cs; cs++) {
            switch (*cs) {
            case 'a': fixed = 0; break;
            case 'c': fixed = 1; break;
            case 'd': fixed = 2; break;
            case 'b': fixed = 3; break;
            case 'S': fixed = 6; break;
            case 'D': fixed = 7; break;
            case 'r':
            case 'R': hasr = 1; break;
            case 'q':
            case 'Q': hasr = 1; qonly = 1; break;
            case 'm':
            case 'o':
            case 'V': hasm = 1; break;
            case 'i':
            case 'n':
            case 'I':
            case 'J':
            case 'K':
            case 'M':
            case 'N': hasimm = 1; break;
            case 'g': hasr = 1; hasm = 1; hasimm = 1; break;
            case 'A': is64 = 1; break;
            case 't':
            case 'f': isx = 1; break;
            default: break;
            }
        }
        (void)qonly;
        if (isx) {
            op->is_x87 = 1;
            continue;
        }
        if (is64) {
            /* `A` selects EDX:EAX for a 64-bit value, but EAX only for a
             * 32-bit value.  Frame slots are negative [ebp+off] offsets, so
             * -1 is the "no high half" sentinel (not `< 0`). */
            op->reg = 0;
            used[0] = 1;
            forced[0] = 1;
            if (op->slot_hi != -1) {
                op->reg_hi = 2;
                op->width = 8;
                used[2] = 1;
                forced[2] = 1;
            } else {
                op->reg_hi = -1;
                op->width = 4;
            }
            continue;
        }
        if (fixed >= 0) {
            if (hasimm && op->imm_has_val &&
                asm_imm_range_ok(op->cons, op->imm_val)) {
                op->is_imm = 1;
                continue;
            }
            op->reg = fixed;
            used[fixed] = 1;
            forced[fixed] = 1;
            continue;
        }
        if (hasimm && !hasr && !hasm) {
            op->is_imm = 1;
            continue;
        }
        if (hasm && !hasr) {
            op->is_mem = 1;
            continue;
        }
        if (hasimm && !hasr) {
            op->is_imm = 1;
            continue;
        }
        if (hasr) {
            if (hasimm && op->imm_has_val && !strchr(op->cons, 'r') &&
                !strchr(op->cons, 'R') && !strchr(op->cons, 'q') &&
                !strchr(op->cons, 'Q')) {
                op->is_imm = 1;
                continue;
            }
            continue;
        }
        /* No recognised class: treat as a general register. */
        hasr = 1;
    }

    /* Pass 1: inputs and memory addresses. */
    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        int is_in = !op->is_out || strchr(op->cons, '+') != NULL;
        int qonly = strchr(op->cons, 'q') != NULL ||
                    strchr(op->cons, 'Q') != NULL ||
                    (!op->is_mem && op->width == 1);
        if (op->match_op >= 0 || op->is_imm || op->is_x87 || op->reg >= 0)
            continue;
        if (!op->is_mem && !is_in)
            continue;
        op->reg = asm_alloc_one(used, forced, clob, qonly);
        if (op->reg < 0) {
            cg_err(g, n, "inline assembly has no free register");
            op->reg = 0;
            used[0] = 1;
        }
    }
    /* Pass 2: output-only registers (early-clobber safe by construction). */
    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        int qonly = strchr(op->cons, 'q') != NULL ||
                    strchr(op->cons, 'Q') != NULL ||
                    (!op->is_mem && op->width == 1);
        if (op->match_op >= 0 || op->is_imm || op->is_x87 ||
            op->is_mem || op->reg >= 0)
            continue;
        if (!op->is_out)
            continue;
        op->reg = asm_alloc_one(used, forced, clob, qonly);
        if (op->reg < 0) {
            cg_err(g, n, "inline assembly has no free register");
            op->reg = 0;
            used[0] = 1;
        }
    }
    /* Matching constraints share the matched operand's allocation. */
    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        AsmOperand *m;
        if (op->match_op < 0 || op->match_op >= n->asm_nops)
            continue;
        m = &n->asm_ops[op->match_op];
        op->is_mem = m->is_mem;
        op->is_imm = m->is_imm;
        op->is_x87 = m->is_x87;
        op->reg = m->reg;
        op->reg_hi = m->reg_hi;
        op->slot = m->slot;
        op->slot_hi = m->slot_hi;
        op->width = m->width;
    }
}

static void asm_store_output(CgGen *g, AsmOperand *op)
{
    if (!op->is_out || op->is_mem || op->is_imm)
        return;
    if (op->is_x87) {
        if (op->width == 4 || op->width == 8)
            asm_fp_store_slot(g, op->width, op->slot);
        else
            cg_err(g, NULL, "long double inline assembly output unsupported");
        return;
    }
    if (op->reg_hi >= 0) {
        asm_store_slot_reg(g, op->reg_hi, op->slot_hi);
        asm_store_slot_reg(g, op->reg, op->slot);
    } else if (op->reg >= 0) {
        asm_store_slot_reg(g, op->reg, op->slot);
    }
}

static void asm_commit_output(CgGen *g, AsmOperand *op)
{
    if (!op->is_out || op->is_mem || op->is_imm)
        return;
    if (op->is_x87) {
        if (op->width != 4 && op->width != 8) {
            cg_err(g, NULL, "long double inline assembly output unsupported");
            return;
        }
        cg_gen_addr(g, op->expr);
        emit_push_eax(g);
        asm_fp_load_slot(g, op->width, op->slot);
        emit_pop_eax(g);
        if (op->width == 4) {
            emit8(g, 0xD9);
            emit8(g, 0x18);
        } else {
            emit8(g, 0xDD);
            emit8(g, 0x18);
        }
        return;
    }
    if (op->reg_hi >= 0) {
        cg_gen_addr(g, op->expr);
        emit_push_eax(g);
        asm_load_slot_reg(g, 0, op->slot);
        asm_load_slot_reg(g, 2, op->slot_hi);
        emit8(g, 0x59);                 /* pop ecx */
        emit8(g, 0x89);
        emit8(g, 0x01);                 /* mov [ecx], eax */
        emit8(g, 0x89);
        emit8(g, 0x51);
        emit8(g, 0x04);                 /* mov [ecx+4], edx */
        return;
    }
    if (op->reg < 0)
        return;
    cg_gen_addr(g, op->expr);
    emit_push_eax(g);
    asm_load_slot_reg(g, 1, op->slot);  /* ecx = value */
    emit_pop_eax(g);
    if (op->width == 1) {
        emit8(g, 0x88);
        emit8(g, 0x08);
    } else if (op->width == 2) {
        emit8(g, 0x66);
        emit8(g, 0x89);
        emit8(g, 0x08);
    } else {
        emit8(g, 0x89);
        emit8(g, 0x08);
    }
}

static void asm_push_saved(CgGen *g, int push)
{
    if (push) {
        emit8(g, 0x53);
        emit8(g, 0x56);
        emit8(g, 0x57);
    }
}

static void asm_pop_saved(CgGen *g, int push)
{
    if (push) {
        emit8(g, 0x5F);
        emit8(g, 0x5E);
        emit8(g, 0x5B);
    }
}

void cg_gen_asm(CgGen *g, Node *n)
{
    AsmCtx c;
    Buf tmplbuf;
    int push = 0, i, k;
    int need_tramp = 0;
    int has_outputs = 0;
    int done = -1;
    const char *tmpl;

    if (!g || !n)
        return;
    if (!n->asm_extended) {
        push = 1;
    } else {
        asm_alloc_ops(g, n);
    }

    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        if (op->reg == 3 || op->reg == 6 || op->reg == 7 ||
            op->reg_hi == 3 || op->reg_hi == 6 || op->reg_hi == 7)
            push = 1;
        if (op->is_out && !op->is_mem && !op->is_imm &&
            (op->reg >= 0 || op->is_x87))
            has_outputs = 1;
    }
    if (n->asm_clobber_mask & ((1u << 3) | (1u << 6) | (1u << 7)))
        push = 1;
    tmpl = n->asm_text ? n->asm_text : "";
    if (strstr(tmpl, "cpuid") || strstr(tmpl, "rep") ||
        strstr(tmpl, "pusha") || strstr(tmpl, "popa") ||
        strstr(tmpl, "pushad") || strstr(tmpl, "popad"))
        push = 1;

    memset(&c, 0, sizeof(c));
    c.g = g;
    c.n = n;
    c.top = 0;
    c.sec = CG_SEC_TEXT;
    c.intel = n->asm_dialect >= 0 ? n->asm_dialect : g->out->asm_intel;
    c.prefix = 0;
    c.id = ++g->next_asm_id;
    c.ngoto = n->asm_ngoto;
    for (k = 0; k < 30; k++)
        c.tramp[k] = -1;

    need_tramp = n->asm_is_goto && (push || has_outputs);
    if (need_tramp) {
        for (k = 0; k < n->asm_ngoto; k++) {
            if (n->asm_goto_labels[k]) {
                (void)cg_lookup_c_label(g, n->asm_goto_labels[k]);
                c.tramp[k] = cg_new_label(g);
            }
        }
    } else if (n->asm_is_goto) {
        for (k = 0; k < n->asm_ngoto; k++)
            if (n->asm_goto_labels[k])
                (void)cg_lookup_c_label(g, n->asm_goto_labels[k]);
    }

    buf_init(&tmplbuf);
    if (n->asm_extended)
        asm_expand_tmpl(&c, tmpl, &tmplbuf, c.intel);
    else
        buf_puts(&tmplbuf, tmpl);

    /* 1. Evaluate inputs and memory addresses into frame slots. */
    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        int is_in = !op->is_out || strchr(op->cons, '+') != NULL;
        if (op->is_imm)
            continue;
        if (op->is_mem) {
            cg_gen_addr(g, op->expr);
            emit_mov_ebp_disp_eax(g, op->slot);
            continue;
        }
        if (op->is_x87) {
            if (is_in) {
                cg_fp_gen_expr(g, op->expr);
                if (op->width == 4 || op->width == 8)
                    asm_fp_store_slot(g, op->width, op->slot);
            }
            continue;
        }
        if (is_in) {
            if (op->width == 8) {
                cg_i64_gen_expr(g, op->expr);
                asm_store_slot_reg(g, 0, op->slot);
                asm_store_slot_reg(g, 2, op->slot_hi);
            } else {
                cg_gen_expr(g, op->expr);
                emit_mov_ebp_disp_eax(g, op->slot);
            }
        }
    }

    /* 2. Preserve callee-saved registers. */
    asm_push_saved(g, push);

    /* 3. Load input registers and memory base registers. */
    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        int is_in = !op->is_out || strchr(op->cons, '+') != NULL;
        if (op->is_x87 || op->is_imm || op->reg < 0)
            continue;
        if (op->is_mem || is_in) {
            asm_load_slot_reg(g, op->reg, op->slot);
            if (op->reg_hi >= 0)
                asm_load_slot_reg(g, op->reg_hi, op->slot_hi);
        }
    }
    /* Load x87 inputs last so earlier input evaluations cannot disturb ST(0). */
    for (i = 0; i < n->asm_nops; i++) {
        AsmOperand *op = &n->asm_ops[i];
        int is_in = !op->is_out || strchr(op->cons, '+') != NULL;
        if (op->is_x87 && is_in && (op->width == 4 || op->width == 8))
            asm_fp_load_slot(g, op->width, op->slot);
    }

    /* 4. Assemble the expanded template. */
    asm_assemble_text(&c, tmplbuf.data ? tmplbuf.data : "");
    asm_flush_fixes(&c);

    /* 5. Normal fallthrough epilogue. */
    for (i = 0; i < n->asm_nops; i++)
        asm_store_output(g, &n->asm_ops[i]);
    asm_pop_saved(g, push);
    for (i = 0; i < n->asm_nops; i++)
        asm_commit_output(g, &n->asm_ops[i]);

    if (need_tramp) {
        done = cg_new_label(g);
        emit_jmp_label(g, done);
        for (k = 0; k < n->asm_ngoto; k++) {
            int lbl;
            if (!n->asm_goto_labels[k] || c.tramp[k] < 0)
                continue;
            cg_place_label(g, c.tramp[k]);
            for (i = 0; i < n->asm_nops; i++)
                asm_store_output(g, &n->asm_ops[i]);
            asm_pop_saved(g, push);
            for (i = 0; i < n->asm_nops; i++)
                asm_commit_output(g, &n->asm_ops[i]);
            lbl = cg_lookup_c_label(g, n->asm_goto_labels[k]);
            emit_jmp_label(g, lbl);
        }
        cg_place_label(g, done);
    }

    buf_free(&tmplbuf);
}

/* ------------------------------------------------------------------ */
/* File-scope assembly (`asm("...")` and `.s` / `.S` input)            */
/* ------------------------------------------------------------------ */

void cg_gen_top_asms(CgGen *g)
{
    TopAsm *ta;
    AsmTopSym *syms = NULL;
    int sec = CG_SEC_TEXT;

    if (!g || !g->cc)
        return;
    for (ta = g->cc->top_asms; ta; ta = ta->next) {
        AsmCtx c;
        memset(&c, 0, sizeof(c));
        c.g = g;
        c.n = NULL;
        c.top = 1;
        c.sec = sec;
        c.intel = ta->dialect >= 0 ? ta->dialect : g->out->asm_intel;
        c.prefix = 0;
        c.id = ++g->next_asm_id;
        c.topsyms = &syms;
        asm_assemble_text(&c, ta->text ? ta->text : "");
        asm_flush_fixes(&c);
        sec = c.sec;
    }
}
