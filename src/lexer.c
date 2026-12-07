/* MiniCC compiler frontend - shared utilities, arena, diagnostics and lexer.
 *
 * 100% original MIT code.  All code in this file is freestanding-safe: it
 * includes only <string.h>, <stdio.h>, <stdarg.h> and minicc.h, which are
 * available both from the host C library and from c/minicc/rt/include.
 */
#include "minicc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Buf                                                                 */
/* ------------------------------------------------------------------ */

void buf_init(Buf *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(Buf *b)
{
    if (b->data)
        free(b->data);
    buf_init(b);
}

void buf_reserve(Buf *b, int extra)
{
    int need;
    int cap;
    char *p;

    if (extra <= 0)
        return;
    need = b->len + extra + 1;
    if (need <= b->cap)
        return;

    cap = b->cap ? b->cap : 64;
    while (cap < need)
        cap *= 2;
    p = (char *)realloc(b->data, (size_t)cap);
    if (!p) {
        /* Out of memory: keep the old buffer usable. */
        return;
    }
    b->data = p;
    b->cap = cap;
}

void buf_putc(Buf *b, int c)
{
    buf_reserve(b, 1);
    if (!b->data || b->len + 1 >= b->cap)
        return;
    b->data[b->len++] = (char)c;
    b->data[b->len] = '\0';
}

void buf_put(Buf *b, const void *p, int n)
{
    if (n <= 0)
        return;
    buf_reserve(b, n);
    if (!b->data || b->len + n >= b->cap)
        return;
    memcpy(b->data + b->len, p, (size_t)n);
    b->len += n;
    b->data[b->len] = '\0';
}

void buf_puts(Buf *b, const char *s)
{
    if (!s)
        return;
    buf_put(b, s, (int)strlen(s));
}

void buf_printf(Buf *b, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof(tmp))
        n = (int)sizeof(tmp) - 1;
    buf_put(b, tmp, n);
}

/* ------------------------------------------------------------------ */
/* Token vectors                                                       */
/* ------------------------------------------------------------------ */

void tokvec_init(TokenVec *v)
{
    v->data = NULL;
    v->len = 0;
    v->cap = 0;
}

void tokvec_free(TokenVec *v)
{
    if (v->data)
        free(v->data);
    tokvec_init(v);
}

static Token *tokvec_slot(TokenVec *v)
{
    Token *p;

    if (v->len >= v->cap) {
        int cap = v->cap ? v->cap * 2 : 32;
        p = (Token *)realloc(v->data, (size_t)cap * sizeof(Token));
        if (!p)
            return NULL;
        v->data = p;
        v->cap = cap;
    }
    p = &v->data[v->len++];
    memset(p, 0, sizeof(*p));
    return p;
}

void tokvec_push(TokenVec *v, const Token *t)
{
    Token *p = tokvec_slot(v);
    if (p)
        *p = *t;
}

void tokvec_push_copy(TokenVec *v, const Token *t, const Token *loc)
{
    Token *p = tokvec_slot(v);
    if (!p)
        return;
    *p = *t;
    if (loc) {
        p->file = loc->file;
        p->line = loc->line;
        p->col = loc->col;
        p->at_bol = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Arena and strings                                                   */
/* ------------------------------------------------------------------ */

void *cc_alloc(CcState *cc, int size)
{
    ArenaBlock *blk;
    void *p;
    int need;

    if (size <= 0)
        size = 1;
    size = (size + 7) & ~7;
    blk = cc->arena;
    if (!blk || blk->used + size > blk->cap) {
        int cap = size > 8192 ? size : 8192;
        blk = (ArenaBlock *)calloc(1, sizeof(ArenaBlock));
        if (!blk) {
            cc_error(cc, cc->cur_file ? cc->cur_file : "<memory>",
                     cc->cur_line ? cc->cur_line : 1,
                     cc->cur_col ? cc->cur_col : 1,
                     "arena allocation failed (%d bytes)", size);
            return NULL;
        }
        blk->data = (char *)calloc(1, (size_t)cap);
        if (!blk->data) {
            free(blk);
            cc_error(cc, cc->cur_file ? cc->cur_file : "<memory>",
                     cc->cur_line ? cc->cur_line : 1,
                     cc->cur_col ? cc->cur_col : 1,
                     "arena data allocation failed (%d bytes)", cap);
            return NULL;
        }
        blk->cap = cap;
        blk->used = 0;
        blk->next = cc->arena;
        cc->arena = blk;
    }
    need = blk->used;
    blk->used += size;
    p = blk->data + need;
    memset(p, 0, (size_t)size);
    return p;
}

char *cc_strndup(CcState *cc, const char *s, int len)
{
    char *p;

    if (len < 0)
        len = 0;
    p = (char *)cc_alloc(cc, len + 1);
    if (!p)
        return NULL;
    if (len && s)
        memcpy(p, s, (size_t)len);
    p[len] = '\0';
    return p;
}

char *cc_strdup(CcState *cc, const char *s)
{
    if (!s)
        s = "";
    return cc_strndup(cc, s, (int)strlen(s));
}

/* ------------------------------------------------------------------ */
/* Diagnostics                                                         */
/* ------------------------------------------------------------------ */

void cc_set_diag(CcState *cc, void (*fn)(void *ud, const char *msg), void *ud)
{
    cc->diag_fn = fn;
    cc->diag_ud = ud;
}

int cc_error_count(const CcState *cc)
{
    return cc->error_count;
}

static void cc_vdiag(CcState *cc, const char *file, int line, int col,
                     const char *severity, const char *fmt, va_list ap)
{
    char buf[1200];
    char msg[1024];
    int prefix;

    if (!file)
        file = "<input>";
    if (line < 0)
        line = 0;
    if (col < 0)
        col = 0;
    prefix = snprintf(buf, sizeof(buf), "%s:%d:%d: %s: ",
                      file, line, col, severity);
    if (prefix < 0)
        prefix = 0;
    if ((size_t)prefix >= sizeof(buf))
        prefix = (int)sizeof(buf) - 1;

    vsnprintf(msg, sizeof(msg), fmt, ap);
    msg[sizeof(msg) - 1] = '\0';

    {
        int mlen = (int)strlen(msg);
        int room = (int)sizeof(buf) - prefix - 1;
        if (room < 0)
            room = 0;
        if (mlen > room)
            mlen = room;
        memcpy(buf + prefix, msg, (size_t)mlen);
        buf[prefix + mlen] = '\0';
    }

    cc->cur_file = file;
    cc->cur_line = line;
    cc->cur_col = col;

    if (cc->diag_fn)
        cc->diag_fn(cc->diag_ud, buf);
    else
        fprintf(stderr, "%s\n", buf);
}

void cc_error(CcState *cc, const char *file, int line, int col,
              const char *fmt, ...)
{
    va_list ap;

    cc->error_count++;
    if (cc->error_count > CC_MAX_ERRORS)
        return;

    va_start(ap, fmt);
    cc_vdiag(cc, file, line, col, "error", fmt, ap);
    va_end(ap);
}

void cc_warn(CcState *cc, const char *file, int line, int col,
             const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    cc_vdiag(cc, file, line, col, "warning", fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------ */
/* Token spelling                                                      */
/* ------------------------------------------------------------------ */

const char *cc_tok_text(TokKind kind)
{
    switch (kind) {
    case TK_EOF:        return "<eof>";
    case TK_IDENT:      return "<ident>";
    case TK_NUM:        return "<number>";
    case TK_FNUM:       return "<float>";
    case TK_STR:        return "<string>";
    case TK_NL:         return "\n";
    case TK_LPAREN:     return "(";
    case TK_RPAREN:     return ")";
    case TK_LBRACE:     return "{";
    case TK_RBRACE:     return "}";
    case TK_LBRACKET:   return "[";
    case TK_RBRACKET:   return "]";
    case TK_SEMI:       return ";";
    case TK_COMMA:      return ",";
    case TK_DOT:        return ".";
    case TK_ARROW:      return "->";
    case TK_ELLIPSIS:   return "...";
    case TK_PLUS:       return "+";
    case TK_MINUS:      return "-";
    case TK_STAR:       return "*";
    case TK_SLASH:      return "/";
    case TK_PERCENT:    return "%";
    case TK_AMP:        return "&";
    case TK_PIPE:       return "|";
    case TK_CARET:      return "^";
    case TK_LAND:       return "&&";
    case TK_LOR:        return "||";
    case TK_TILDE:      return "~";
    case TK_BANG:       return "!";
    case TK_QUESTION:   return "?";
    case TK_COLON:      return ":";
    case TK_ASSIGN:     return "=";
    case TK_EQ:         return "==";
    case TK_NE:         return "!=";
    case TK_LT:         return "<";
    case TK_LE:         return "<=";
    case TK_GT:         return ">";
    case TK_GE:         return ">=";
    case TK_SHL:        return "<<";
    case TK_SHR:        return ">>";
    case TK_INC:        return "++";
    case TK_DEC:        return "--";
    case TK_ADD_ASSIGN: return "+=";
    case TK_SUB_ASSIGN: return "-=";
    case TK_MUL_ASSIGN: return "*=";
    case TK_DIV_ASSIGN: return "/=";
    case TK_MOD_ASSIGN: return "%=";
    case TK_AND_ASSIGN: return "&=";
    case TK_OR_ASSIGN:  return "|=";
    case TK_XOR_ASSIGN: return "^=";
    case TK_SHL_ASSIGN: return "<<=";
    case TK_SHR_ASSIGN: return ">>=";
    case TK_HASH:       return "#";
    case TK_HASHHASH:   return "##";
    case TK_PLACEMARKER: return "<placemarker>";
    case TK_STRAY:      return "<stray>";
    }
    return "?";
}

/* ------------------------------------------------------------------ */
/* Type helpers                                                        */
/* ------------------------------------------------------------------ */

Type *cc_type_ptr(CcState *cc, Type *base)
{
    Type *t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    t->kind = TY_PTR;
    t->base = base;
    t->size = 4;
    t->align = 4;
    t->is_complete = 1;
    t->array_len = -1;
    return t;
}

Type *cc_type_array(CcState *cc, Type *base, int len)
{
    Type *t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    t->kind = TY_ARRAY;
    t->base = base;
    t->array_len = len;
    t->align = base ? base->align : 1;
    if (len >= 0 && base) {
        if (base->size > 0 && len > 0x7FFFFFFF / base->size) {
            cc_error(cc, cc->cur_file ? cc->cur_file : "<input>",
                     cc->cur_line ? cc->cur_line : 1,
                     cc->cur_col ? cc->cur_col : 1,
                     "array size overflow");
            t->size = 0;
            t->is_complete = 0;
        } else {
            t->size = base->size * len;
            t->is_complete = base->is_complete ? 1u : 0u;
        }
    } else {
        t->size = 0;
        t->is_complete = 0;
        t->is_unsized = 1;
    }
    return t;
}

Type *cc_type_func(CcState *cc, Type *ret, Type **params, int nparams,
                   int variadic)
{
    Type *t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    Type **copy = NULL;
    int i;

    t->kind = TY_FUNC;
    t->base = ret;
    t->size = 1;
    t->align = 1;
    t->is_complete = 1;
    t->is_variadic = variadic ? 1u : 0u;
    t->nparams = nparams;
    if (nparams > 0) {
        copy = (Type **)cc_alloc(cc, nparams * (int)sizeof(Type *));
        for (i = 0; i < nparams; i++)
            copy[i] = params[i];
    }
    t->params = copy;
    t->array_len = -1;
    return t;
}

Type *cc_type_qual(CcState *cc, Type *base, int is_const)
{
    Type *t;

    if (!base)
        return base;
    if (!is_const)
        return base;
    t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    *t = *base;
    t->is_const = 1;
    t->qual_clones = NULL;
    t->qual_clone_next = NULL;
    if (base->kind == TY_STRUCT || base->kind == TY_UNION ||
        base->kind == TY_ENUM) {
        Type *owner = base->qual_owner ? base->qual_owner : base;
        t->qual_owner = owner;
        t->qual_clone_next = owner->qual_clones;
        owner->qual_clones = t;
    } else {
        t->qual_owner = NULL;
    }
    return t;
}

/* ISO C23 6.2.5 `_BitInt(N)` bit-precise integer type (M10c).
 *
 * i386 System V ABI size/alignment:
 *   1..8     -> 1 byte, align 1
 *   9..16    -> 2 bytes, align 2
 *   17..32   -> 4 bytes, align 4
 *   33..64   -> 8 bytes, align 4
 *   65..256  -> ceil(N/32)*4 bytes, align 4
 * The type is deliberately distinct from every standard integer type; only
 * the (width, signedness) pair participates in compatibility. */
Type *cc_type_bitint(CcState *cc, int width, int is_unsigned)
{
    Type *t = (Type *)cc_alloc(cc, (int)sizeof(Type));

    if (width < 1)
        width = 1;
    if (width > CC_BITINT_MAXWIDTH)
        width = CC_BITINT_MAXWIDTH;
    t->kind = TY_BITINT;
    t->bitint_width = width;
    t->is_unsigned = is_unsigned ? 1u : 0u;
    t->is_complete = 1;
    t->array_len = -1;
    if (width <= 8) {
        t->size = 1;
        t->align = 1;
    } else if (width <= 16) {
        t->size = 2;
        t->align = 2;
    } else if (width <= 32) {
        t->size = 4;
        t->align = 4;
    } else if (width <= 64) {
        t->size = 8;
        t->align = 4;
    } else {
        t->size = ((width + 31) / 32) * 4;
        t->align = 4;
    }
    return t;
}

int cc_is_bitint(Type *ty)
{
    return ty && ty->kind == TY_BITINT;
}

int cc_bitint_wide(Type *ty)
{
    return ty && ty->kind == TY_BITINT && ty->bitint_width > 64;
}

/* C11 `_Atomic` qualified type (M8d).  The qualifier clones the type so the
 * unqualified spelling used elsewhere is unaffected.  A 64-bit atomic object
 * is strengthened to 8-byte alignment so `lock cmpxchg8b` never sees an
 * unaligned operand. */
Type *cc_type_atomic(CcState *cc, Type *base)
{
    Type *t;

    if (!base)
        return base;
    t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    *t = *base;
    t->is_atomic = 1;
    t->qual_clones = NULL;
    t->qual_clone_next = NULL;
    if (base->kind == TY_STRUCT || base->kind == TY_UNION ||
        base->kind == TY_ENUM) {
        Type *owner = base->qual_owner ? base->qual_owner : base;
        t->qual_owner = owner;
        t->qual_clone_next = owner->qual_clones;
        owner->qual_clones = t;
    } else {
        t->qual_owner = NULL;
    }
    if (t->kind == TY_LLONG && t->align < 8)
        t->align = 8;
    return t;
}

Type *cc_decay(CcState *cc, Type *ty)
{
    if (!ty || !cc)
        return ty;
    if (ty->kind == TY_ARRAY)
        return cc_type_ptr(cc, ty->base);
    if (ty->kind == TY_FUNC)
        return cc_type_ptr(cc, ty);
    return ty;
}

Type *cc_type_member(Type *ty, const char *name)
{
    Member *m;

    if (!ty || !name)
        return NULL;
    if (ty->kind != TY_STRUCT && ty->kind != TY_UNION)
        return NULL;
    for (m = ty->members; m; m = m->next) {
        if (m->name && strcmp(m->name, name) == 0)
            return m->type;
    }
    /* C11 6.7.2.1p13: members of an anonymous struct/union are promoted to
     * the enclosing aggregate, so a lookup that misses the direct members
     * continues inside every unnamed aggregate member. */
    for (m = ty->members; m; m = m->next) {
        Type *found;
        if (m->name || m->is_bitfield || !m->type)
            continue;
        if (m->type->kind != TY_STRUCT && m->type->kind != TY_UNION)
            continue;
        found = cc_type_member(m->type, name);
        if (found)
            return found;
    }
    return NULL;
}

int cc_type_size(Type *ty)
{
    return ty ? ty->size : 0;
}

int cc_type_align(Type *ty)
{
    if (!ty || ty->align <= 1)
        return 1;
    return ty->align;
}

int cc_is_integer(Type *ty)
{
    if (!ty)
        return 0;
    switch (ty->kind) {
    case TY_BOOL:
    case TY_CHAR:
    case TY_SHORT:
    case TY_INT:
    case TY_LONG:
    case TY_LLONG:
    case TY_ENUM:
    case TY_BITINT:
        return 1;
    default:
        return 0;
    }
}

int cc_is_pointer(Type *ty)
{
    return ty && ty->kind == TY_PTR;
}

int cc_is_float(Type *ty)
{
    return ty && (ty->kind == TY_FLOAT || ty->kind == TY_DOUBLE);
}

int cc_is_complex(Type *ty)
{
    return ty && (ty->kind == TY_CFLOAT || ty->kind == TY_CDOUBLE);
}

int cc_is_arith(Type *ty)
{
    return cc_is_integer(ty) || cc_is_float(ty) || cc_is_complex(ty);
}

int cc_is_scalar(Type *ty)
{
    /* C23 nullptr_t behaves like a pointer for truth-value testing,
     * conditional operators and logical operators (M9a). */
    return cc_is_arith(ty) || cc_is_pointer(ty) ||
           (ty && ty->kind == TY_NULLPTR);
}

int cc_align_up(int v, int align)
{
    if (align <= 1)
        return v;
    return (v + align - 1) / align * align;
}

/* ------------------------------------------------------------------ */
/* CcState lifecycle                                                   */
/* ------------------------------------------------------------------ */

static Type *mk_prim(CcState *cc, TypeKind kind, int size, int align,
                     int is_unsigned)
{
    Type *t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    t->kind = kind;
    t->size = size;
    t->align = align;
    t->is_unsigned = is_unsigned ? 1u : 0u;
    t->is_complete = 1;
    t->array_len = -1;
    return t;
}

CcState *cc_new(void)
{
    CcState *cc = (CcState *)calloc(1, sizeof(CcState));

    if (!cc)
        return NULL;

    cc->next_str_label = 1;

    cc->ty_void = mk_prim(cc, TY_VOID, 0, 1, 0);
    cc->ty_bool = mk_prim(cc, TY_BOOL, 1, 1, 1);
    cc->ty_char = mk_prim(cc, TY_CHAR, 1, 1, 0);
    /* C11 6.2.5p15: plain char, signed char and unsigned char are three
     * distinct types.  `signed char` gets its own copy in the parser. */
    if (cc->ty_char)
        cc->ty_char->is_plain_char = 1;
    cc->ty_uchar = mk_prim(cc, TY_CHAR, 1, 1, 1);
    cc->ty_short = mk_prim(cc, TY_SHORT, 2, 2, 0);
    cc->ty_ushort = mk_prim(cc, TY_SHORT, 2, 2, 1);
    cc->ty_int = mk_prim(cc, TY_INT, 4, 4, 0);
    cc->ty_uint = mk_prim(cc, TY_INT, 4, 4, 1);
    cc->ty_long = mk_prim(cc, TY_LONG, 4, 4, 0);
    cc->ty_ulong = mk_prim(cc, TY_LONG, 4, 4, 1);
    cc->ty_llong = mk_prim(cc, TY_LLONG, 8, 4, 0);
    cc->ty_ullong = mk_prim(cc, TY_LLONG, 8, 4, 1);
    cc->ty_float = mk_prim(cc, TY_FLOAT, 4, 4, 0);
    cc->ty_double = mk_prim(cc, TY_DOUBLE, 8, 4, 0);
    /* ISO C23 6.2.5p16: a complex type has the same representation and
     * alignment requirements as an array of two elements of the
     * corresponding real type. */
    cc->ty_cfloat = mk_prim(cc, TY_CFLOAT, 8, 4, 0);
    cc->ty_cdouble = mk_prim(cc, TY_CDOUBLE, 16, 4, 0);
    cc->ty_nullptr = mk_prim(cc, TY_NULLPTR, 4, 4, 0);

    (void)cc_add_include_dir(cc, ".");

    /* Predefined macros (function implemented in preproc.c). */
    (void)cc_define_macro(cc, "__MINIOS__", "1");
    (void)cc_define_macro(cc, "__MINICC__", "1");
    (void)cc_define_macro(cc, "__i386__", "1");
    (void)cc_define_macro(cc, "__STDC__", "1");
    (void)cc_define_macro(cc, "__STDC_HOSTED__", "0");
    /* M8e: __STDC_VERSION__ (ISO C17) and the C11 feature macros
     * (defined in preproc.c). */
    cc_predefine_std_macros(cc);
    /* M15a: snapshot __DATE__ / __TIME__ for the first translation unit. */
    cc_init_datetime(cc);
    return cc;
}

void cc_free(CcState *cc)
{
    ArenaBlock *blk;
    Macro *m;

    if (!cc)
        return;

    for (m = cc->macros; m; m = m->next)
        tokvec_free(&m->body);

    blk = cc->arena;
    while (blk) {
        ArenaBlock *next = blk->next;
        free(blk->data);
        free(blk);
        blk = next;
    }
    free(cc);
}

int cc_add_include_dir(CcState *cc, const char *dir)
{
    if (!cc || !dir)
        return -1;
    if (cc->n_include_dirs >= CC_MAX_INCLUDE_DIRS)
        return -1;
    cc->include_dirs[cc->n_include_dirs++] = cc_strdup(cc, dir);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Lexer                                                               */
/* ------------------------------------------------------------------ */

typedef struct Lexer {
    CcState *cc;
    const char *file;
    const char *src;
    int len;
    int pos;
    int line;
    int col;
    int bol;
    int space;
    int failed;
} Lexer;

static int is_ident_start(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_ident_cont(int c)
{
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

static int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

static int is_hex(int c)
{
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int hex_val(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return 0;
}

/* C23 6.4.4.1/6.4.4.2 digit separators.  A quote is a separator only when it
 * sits between two digits of the current base; this keeps `1'a'` a number
 * followed by a character constant and rejects malformed forms such as
 * `1''0`, `0x'1` or `1'`. */
static int digit_in_base(int c, int base)
{
    if (base == 16)
        return is_hex(c);
    if (base == 8)
        return c >= '0' && c <= '7';
    if (base == 2)
        return c == '0' || c == '1';
    return is_digit(c);
}

static int src_sep_at(const char *s, int len, int i, int base)
{
    if (!s || i <= 0 || i + 1 >= len || s[i] != '\'')
        return 0;
    return digit_in_base((unsigned char)s[i - 1], base) &&
           digit_in_base((unsigned char)s[i + 1], base);
}

static int lex_peek(Lexer *L, int n)
{
    int i = L->pos + n;
    if (i < 0 || i >= L->len)
        return -1;
    return (unsigned char)L->src[i];
}

static void lex_adv(Lexer *L)
{
    if (L->pos >= L->len)
        return;
    if (L->src[L->pos] == '\n') {
        L->line++;
        L->col = 1;
    } else {
        L->col++;
    }
    L->pos++;
}

static void lex_error(Lexer *L, int line, int col, const char *msg)
{
    cc_error(L->cc, L->file, line, col, "%s", msg);
    L->failed = 1;
}

static Token *lex_emit(TokenVec *out, Lexer *L, TokKind kind)
{
    Token *t = tokvec_slot(out);
    if (!t)
        return NULL;
    t->kind = kind;
    t->file = L->file;
    t->line = L->line;
    t->col = L->col;
    t->text = (char *)cc_tok_text(kind);
    t->len = (int)strlen(t->text);
    t->at_bol = L->bol ? 1 : 0;
    t->space_before = L->space ? 1 : 0;
    L->bol = 0;
    L->space = 0;
    return t;
}

static void lex_emit_text(TokenVec *out, Lexer *L, TokKind kind, char *text,
                          int len)
{
    Token *t = lex_emit(out, L, kind);
    if (!t)
        return;
    t->text = text;
    t->len = len;
}

/* M8c literal metadata: an item in the intermediate literal unit list either
 * holds a Unicode code point (0..0x10FFFF) or, with this bit set, the value
 * of a numeric escape (\xNN, octal, \a..\v, \0), which is a code unit of the
 * target encoding rather than a code point. */
#define LIT_NUMERIC 0x80000000u

/* Decode one UTF-8 encoded character from the source text and advance past
 * it.  Invalid or truncated sequences fall back to the lead byte so byte
 * oriented sources keep working. */
static int lex_utf8_char(Lexer *L)
{
    int c = lex_peek(L, 0);
    int n;
    int cp;
    int i;

    if (c < 0x80) {
        lex_adv(L);
        return c;
    }
    if ((c & 0xE0) == 0xC0) {
        n = 2;
        cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        n = 3;
        cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        n = 4;
        cp = c & 0x07;
    } else {
        lex_adv(L);
        return c;
    }
    for (i = 1; i < n; i++) {
        int cc = lex_peek(L, i);
        if (cc < 0 || (cc & 0xC0) != 0x80) {
            lex_adv(L);
            return c;
        }
        cp = (cp << 6) | (cc & 0x3F);
    }
    for (i = 0; i < n; i++)
        lex_adv(L);
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return c;               /* not text after all: keep the lead byte */
    return cp;
}

/* Append the UTF-8 encoding of `cp` (which may be a surrogate: WTF-8 is used
 * for the intermediate spelling of prefixed literals). */
static void utf8_put_cp(Buf *b, unsigned int cp)
{
    if (cp < 0x80) {
        buf_putc(b, (int)cp);
    } else if (cp < 0x800) {
        buf_putc(b, (int)(0xC0u | (cp >> 6)));
        buf_putc(b, (int)(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000) {
        buf_putc(b, (int)(0xE0u | (cp >> 12)));
        buf_putc(b, (int)(0x80u | ((cp >> 6) & 0x3Fu)));
        buf_putc(b, (int)(0x80u | (cp & 0x3Fu)));
    } else {
        buf_putc(b, (int)(0xF0u | ((cp >> 18) & 0x07u)));
        buf_putc(b, (int)(0x80u | ((cp >> 12) & 0x3Fu)));
        buf_putc(b, (int)(0x80u | ((cp >> 6) & 0x3Fu)));
        buf_putc(b, (int)(0x80u | (cp & 0x3Fu)));
    }
}

/* Decode one escape sequence.  The current character is the one after the
 * backslash.  *numeric is set for numeric/simple escapes (the value is a code
 * unit of the target encoding) and cleared for universal character names,
 * whose value is a Unicode code point. */
static unsigned int lex_escape(Lexer *L, int *ok, int *numeric)
{
    int c = lex_peek(L, 0);
    unsigned int v;
    int n;
    int need;

    *ok = 1;
    *numeric = 1;
    if (c < 0) {
        *ok = 0;
        return 0;
    }
    lex_adv(L);
    switch (c) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case 'a': return '\a';
    case 'b': return '\b';
    case 'f': return '\f';
    case 'v': return '\v';
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case '?': return '?';
    case '0': case '1': case '2': case '3':
    case '4': case '5': case '6': case '7':
        v = (unsigned int)(c - '0');
        n = 1;
        while (n < 3 && lex_peek(L, 0) >= '0' && lex_peek(L, 0) <= '7') {
            v = v * 8u + (unsigned int)(lex_peek(L, 0) - '0');
            lex_adv(L);
            n++;
        }
        return v & 0xFFu;
    case 'x':
        v = 0;
        n = 0;
        while (is_hex(lex_peek(L, 0))) {
            v = v * 16u + (unsigned int)hex_val(lex_peek(L, 0));
            lex_adv(L);
            n++;
        }
        if (n == 0) {
            lex_error(L, L->line, L->col,
                      "\\x used with no following hex digits");
            *ok = 0;
        }
        return v;
    case 'u':
    case 'U':
        /* C11 6.4.3: \uXXXX and \UXXXXXXXX universal character names. */
        need = (c == 'u') ? 4 : 8;
        v = 0;
        n = 0;
        while (n < need && is_hex(lex_peek(L, 0))) {
            v = v * 16u + (unsigned int)hex_val(lex_peek(L, 0));
            lex_adv(L);
            n++;
        }
        if (n != need) {
            lex_error(L, L->line, L->col,
                      "incomplete universal character name");
            *ok = 0;
            return 0;
        }
        if (v > 0x10FFFFu) {
            lex_error(L, L->line, L->col,
                      "universal character name is out of range");
            *ok = 0;
        } else if (v >= 0xD800u && v <= 0xDFFFu) {
            lex_error(L, L->line, L->col,
                      "universal character name cannot specify a surrogate");
            *ok = 0;
        }
        *numeric = 0;
        return v;
    default:
        /* Unknown escape: the standard leaves this implementation-defined.
         * Keep the character itself, which matches common compilers. */
        return (unsigned int)c;
    }
}

static void lit_push(Buf *b, unsigned int u)
{
    buf_put(b, &u, 4);
}

static unsigned int lit_unit(Buf *b, int i)
{
    unsigned int u = 0;

    if (b && b->data && (i + 1) * 4 <= b->len)
        memcpy(&u, b->data + i * 4, 4);
    return u;
}

/* Scan the body of a quoted literal (the opening quote is consumed by the
 * caller).  Items are appended to `units` as described by LIT_NUMERIC. */
static int lex_literal_body(Lexer *L, int quote, Buf *units, int *closed)
{
    int n = 0;

    *closed = 0;
    while (lex_peek(L, 0) >= 0) {
        int c = lex_peek(L, 0);
        if (c == quote) {
            lex_adv(L);
            *closed = 1;
            break;
        }
        if (c == '\n')
            break;
        if (c == '\\') {
            int ok;
            int numeric;
            unsigned int v;
            lex_adv(L);
            v = lex_escape(L, &ok, &numeric);
            if (!ok)
                continue;
            lit_push(units, numeric ? (LIT_NUMERIC | (v & 0x7FFFFFFFu)) : v);
            n++;
        } else {
            lit_push(units, (unsigned int)lex_utf8_char(L));
            n++;
        }
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Floating-point literal conversion                                   */
/*                                                                     */
/* strtod() is not part of c/minicc/rt/include, so the lexer carries a  */
/* small freestanding converter that handles decimal literals           */
/* (3.14, .5, 1., 1e5, 1.5e-3, 2.5E+10) and C99/C23 hexadecimal ones    */
/* (0x1.8p+1, 0x1p-4, 0X1.fp2).  Scaling by powers of ten uses binary   */
/* decomposition so every factor is representable exactly up to 1e256.  */
/* ------------------------------------------------------------------ */

/* 10^0 .. 10^27 are exactly representable in the x87 64-bit significand. */
static const long double pow10_exact[28] = {
    1e0L,  1e1L,  1e2L,  1e3L,  1e4L,  1e5L,  1e6L,  1e7L,
    1e8L,  1e9L,  1e10L, 1e11L, 1e12L, 1e13L, 1e14L, 1e15L,
    1e16L, 1e17L, 1e18L, 1e19L, 1e20L, 1e21L, 1e22L, 1e23L,
    1e24L, 1e25L, 1e26L, 1e27L
};

/* Scale an integer significand by a power of ten in x87 64-bit precision and
 * round to double exactly once.  A single exact table entry is used whenever
 * possible, so values such as 405403.5 are bit-exact. */
static double scale_pow10_wide(uint64_t imant, int e)
{
    static const long double p10[] = {
        1e1L, 1e2L, 1e4L, 1e8L, 1e16L, 1e32L, 1e64L, 1e128L,
        1e256L, 1e512L, 1e1024L, 1e2048L, 1e4096L
    };
    long double v = (long double)imant;
    int neg = 0;
    int i;

    if (imant == 0)
        return 0.0;
    if (e < 0) {
        neg = 1;
        e = -e;
    }
    if (e <= 27)
        return (double)(neg ? v / pow10_exact[e] : v * pow10_exact[e]);
    if (e > 4900)
        e = 4900;               /* saturates to 0.0 / inf like double range */
    for (i = 0; i < (int)(sizeof(p10) / sizeof(p10[0])) && e > 0; i++) {
        if (e & 1) {
            if (neg)
                v /= p10[i];
            else
                v *= p10[i];
        }
        e >>= 1;
    }
    return (double)v;
}

/* Decimal literal conversion.  On i386 the x87 precision control is raised to
 * 64 bits for the significand scaling so an 18-digit integer mantissa is
 * converted without a second rounding; the caller's control word is restored
 * afterwards.
 *
 * The x87 control-word manipulation is written as GNU inline assembly, which
 * only a real assembler-backed compiler (clang, the stage 1 host/guest build)
 * can assemble.  MiniCC itself compiles this file in the M13a stage 2
 * self-compilation, and it has no inline-assembly support, so it defines
 * __MINICC__ and takes the portable path; MiniOS user tasks already run the
 * x87 with a 53-bit significand (control word 0x027F), so the fallback simply
 * scales with the default precision. */
#if defined(__i386__) && !defined(__MINICC__)
#define MINICC_X87_WIDE_DECIMAL 1
#endif

static double cc_decimal_double(uint64_t imant, int exp10, int neg)
{
    double r;
#ifdef MINICC_X87_WIDE_DECIMAL
    unsigned short old;
    unsigned short cw;

    __asm__ volatile ("fnstcw %0" : "=m"(old));
    cw = (unsigned short)((old & 0xFCFFu) | 0x0300u);
    __asm__ volatile ("fldcw %0" : : "m"(cw));
#endif
    r = scale_pow10_wide(imant, exp10);
#ifdef MINICC_X87_WIDE_DECIMAL
    __asm__ volatile ("fldcw %0" : : "m"(old));
#endif
    return neg ? -r : r;
}

static double scale_pow2(double v, int e)
{
    int neg = 0;

    if (e < 0) {
        neg = 1;
        e = -e;
    }
    if (e > 4000)
        e = 4000;
    while (e-- > 0) {
        if (neg)
            v /= 2.0;
        else
            v *= 2.0;
    }
    return v;
}

double cc_parse_double(const char *s, int len)
{
    int i = 0;
    int neg = 0;
    int is_hex_lit = 0;
    double mant = 0.0;
    uint64_t imant = 0;
    int exp10 = 0;
    int exp2 = 0;
    int ndigits = 0;
    int idigits = 0;

    if (!s || len <= 0)
        return 0.0;

    while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
    if (i < len && (s[i] == '+' || s[i] == '-')) {
        neg = (s[i] == '-');
        i++;
    }

    if (i + 1 < len && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
        is_hex_lit = 1;
        i += 2;
    }

    if (is_hex_lit) {
        while (i < len) {
            int d;
            if (s[i] == '\'') {     /* C23 digit separator */
                i++;
                continue;
            }
            if (!is_hex((unsigned char)s[i]))
                break;
            d = hex_val((unsigned char)s[i]);
            if (ndigits < 13) {
                mant = mant * 16.0 + (double)d;
                if (d || ndigits)
                    ndigits++;
            } else {
                exp2 += 4;
            }
            i++;
        }
        if (i < len && s[i] == '.') {
            i++;
            while (i < len) {
                int d;
                if (s[i] == '\'') {
                    i++;
                    continue;
                }
                if (!is_hex((unsigned char)s[i]))
                    break;
                d = hex_val((unsigned char)s[i]);
                if (ndigits < 13) {
                    mant = mant * 16.0 + (double)d;
                    if (d || ndigits)
                        ndigits++;
                    exp2 -= 4;
                }
                i++;
            }
        }
        if (i < len && (s[i] == 'p' || s[i] == 'P')) {
            int esign = 1;
            int ev = 0;
            i++;
            if (i < len && (s[i] == '+' || s[i] == '-')) {
                if (s[i] == '-')
                    esign = -1;
                i++;
            }
            while (i < len) {
                if (s[i] == '\'') {
                    i++;
                    continue;
                }
                if (!is_digit((unsigned char)s[i]))
                    break;
                if (ev < 100000)
                    ev = ev * 10 + (s[i] - '0');
                i++;
            }
            exp2 += esign * ev;
        }
        return neg ? -scale_pow2(mant, exp2) : scale_pow2(mant, exp2);
    }

    while (i < len) {
        int d;
        if (s[i] == '\'') {
            i++;
            continue;
        }
        if (!is_digit((unsigned char)s[i]))
            break;
        d = s[i] - '0';
        if (idigits < 18) {
            imant = imant * 10u + (uint64_t)(unsigned int)d;
            if (d || idigits)
                idigits++;
        } else {
            exp10++;
        }
        i++;
    }
    if (i < len && s[i] == '.') {
        i++;
        while (i < len) {
            int d;
            if (s[i] == '\'') {
                i++;
                continue;
            }
            if (!is_digit((unsigned char)s[i]))
                break;
            d = s[i] - '0';
            if (idigits < 18) {
                imant = imant * 10u + (uint64_t)(unsigned int)d;
                if (d || idigits)
                    idigits++;
                exp10--;
            }
            i++;
        }
    }
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        int esign = 1;
        int ev = 0;
        i++;
        if (i < len && (s[i] == '+' || s[i] == '-')) {
            if (s[i] == '-')
                esign = -1;
            i++;
        }
        while (i < len) {
            if (s[i] == '\'') {
                i++;
                continue;
            }
            if (!is_digit((unsigned char)s[i]))
                break;
            if (ev < 100000)
                ev = ev * 10 + (s[i] - '0');
            i++;
        }
        exp10 += esign * ev;
    }

    /* Convert the up-to-18-digit integer mantissa exactly (a single rounding
     * for significands that fit in 53 bits) and apply the decimal exponent
     * with exact powers of ten, so literals such as 405403.5 land on the
     * exact IEEE-754 double instead of being 1 ULP off. */
    return cc_decimal_double(imant, exp10, neg);
}

static void lex_number(Lexer *L, TokenVec *out)
{
    int start = L->pos;
    int line = L->line;
    int col = L->col;
    int base = 10;
    int decimal = 1;
    int is_unsigned = 0;
    int is_llong = 0;
    int n_l = 0;
    int n_u = 0;
    int n_wb = 0;
    int saw_l_gap = 0;
    int has_u = 0;
    int overflow = 0;
    uint64_t v = 0;
    uint64_t maxv = ~(uint64_t)0;
    int any = 0;
    int bad_num = 0;
    int has_wb = 0;
    uint32_t bw[CC_BITINT_MAXWORDS];
    int big_over = 0;
    int bi;
    int bitint_width = 0;

    for (bi = 0; bi < CC_BITINT_MAXWORDS; bi++)
        bw[bi] = 0;

    if (lex_peek(L, 0) == '0') {
        if (lex_peek(L, 1) == 'x' || lex_peek(L, 1) == 'X') {
            base = 16;
            decimal = 0;
            lex_adv(L);
            lex_adv(L);
            if (!is_hex(lex_peek(L, 0))) {
                /* Defer: `0x` is a valid pp-number and may become a real
                 * constant after `##` pasting (e.g. GLUE(0x, FF)). */
                bad_num = 1;
            }
        } else if (lex_peek(L, 1) == 'b' || lex_peek(L, 1) == 'B') {
            /* C23 6.4.4.1 binary integer constant. */
            base = 2;
            decimal = 0;
            lex_adv(L);
            lex_adv(L);
            if (!digit_in_base(lex_peek(L, 0), 2)) {
                bad_num = 1;
            }
        } else {
            base = 8;
            decimal = 0;
            lex_adv(L);
            any = 1;
        }
    }

    for (;;) {
        int c = lex_peek(L, 0);
        int d;
        if (c == '\'' && src_sep_at(L->src, L->len, L->pos, base)) {
            lex_adv(L);             /* C23 digit separator */
            continue;
        }
        if (base == 16) {
            if (!is_hex(c))
                break;
            d = hex_val(c);
        } else {
            if (!is_digit(c))
                break;
            d = c - '0';
            if (d >= base) {
                cc_error(L->cc, L->file, L->line, L->col,
                         "invalid digit '%c' in %s constant", c,
                         base == 2 ? "binary" : "octal");
                L->failed = 1;
                lex_adv(L);
                any = 1;
                continue;
            }
        }
        if (v > (maxv - (uint64_t)d) / (uint64_t)base)
            overflow = 1;
        v = v * (uint64_t)base + (uint64_t)d;
        /* Also accumulate the full value into 32-bit words so wb/uwb
         * literals keep every bit up to 256 (M10c). */
        {
            uint64_t carry = (uint64_t)d;
            int wi;
            for (wi = 0; wi < CC_BITINT_MAXWORDS; wi++) {
                uint64_t t = (uint64_t)bw[wi] * (uint64_t)base + carry;
                bw[wi] = (uint32_t)t;
                carry = t >> 32;
            }
            if (carry)
                big_over = 1;
        }
        lex_adv(L);
        any = 1;
    }

    /* Integer suffixes in any order: U, L, LL, UL, LU, ULL, LLU, ...
     * ISO C23 adds the bit-precise suffixes wb/WB (signed) and
     * uwb/UWB/wbu/WBU (unsigned); they may not be combined with L. */
    while (1) {
        int c = lex_peek(L, 0);
        int c1 = lex_peek(L, 1);
        int c2 = lex_peek(L, 2);
        if ((c == 'u' || c == 'U') &&
            (c1 == 'w' || c1 == 'W') && (c2 == 'b' || c2 == 'B')) {
            if (n_l > 0)
                saw_l_gap = 1;
            has_u = 1;
            n_u++;
            has_wb = 1;
            n_wb++;
            lex_adv(L);
            lex_adv(L);
            lex_adv(L);
        } else if ((c == 'w' || c == 'W') && (c1 == 'b' || c1 == 'B')) {
            if (n_l > 0)
                saw_l_gap = 1;
            has_wb = 1;
            n_wb++;
            lex_adv(L);
            lex_adv(L);
            if (lex_peek(L, 0) == 'u' || lex_peek(L, 0) == 'U') {
                has_u = 1;
                n_u++;
                lex_adv(L);
            }
        } else if (c == 'u' || c == 'U') {
            if (n_l > 0)
                saw_l_gap = 1;
            has_u = 1;
            n_u++;
            lex_adv(L);
        } else if (c == 'l' || c == 'L') {
            if (saw_l_gap)
                bad_num = 1;
            n_l++;
            lex_adv(L);
        } else {
            break;
        }
    }
    if (n_l > 2 || n_u > 1 || n_wb > 1 || (has_wb && n_l > 0)) {
        /* Deferred pp-number diagnostics, see the bad_num field. */
        bad_num = 1;
    }
    if (is_ident_cont(lex_peek(L, 0))) {
        bad_num = 1;
        while (is_ident_cont(lex_peek(L, 0)))
            lex_adv(L);
    }

    if (!any)
        v = 0;

    if (has_wb) {
        int last = -1;
        int nbits = 0;
        int wi;
        for (wi = CC_BITINT_MAXWORDS - 1; wi >= 0; wi--) {
            if (bw[wi]) {
                last = wi;
                break;
            }
        }
        if (last >= 0) {
            int b = 31;
            while (b > 0 && !(bw[last] & (1u << b)))
                b--;
            nbits = last * 32 + b + 1;
        }
        if (has_u)
            bitint_width = nbits < 1 ? 1 : nbits;
        else {
            bitint_width = nbits + 1;
            if (bitint_width < 2)
                bitint_width = 2;
        }
        if (big_over || bitint_width > CC_BITINT_MAXWIDTH) {
            cc_error(L->cc, L->file, line, col,
                     "integer constant is too large for a %d-bit _BitInt",
                     CC_BITINT_MAXWIDTH);
            L->failed = 1;
            if (bitint_width > CC_BITINT_MAXWIDTH)
                bitint_width = CC_BITINT_MAXWIDTH;
        }
        is_unsigned = has_u ? 1 : 0;
        is_llong = 0;
    } else {
        if (overflow) {
            cc_error(L->cc, L->file, line, col,
                     "integer constant is too large for 64-bit MiniCC");
            L->failed = 1;
        }

        /* C99/C23 6.4.4.1 literal typing (ILP32: int == long == 32 bits). */
        is_unsigned = has_u ? 1 : 0;
        if (n_l >= 2) {
            is_llong = 1;
            if (!has_u && v > 0x7fffffffffffffffULL)
                is_unsigned = 1;
        } else if (!has_u) {
            if (v <= 0x7fffffffULL) {
                /* int / long */
            } else if (decimal) {
                is_llong = 1;
                if (v > 0x7fffffffffffffffULL)
                    is_unsigned = 1;
            } else {
                if (v <= 0xffffffffULL) {
                    is_unsigned = 1;    /* unsigned int */
                } else if (v <= 0x7fffffffffffffffULL) {
                    is_llong = 1;       /* long long */
                } else {
                    is_llong = 1;       /* unsigned long long */
                    is_unsigned = 1;
                }
            }
        } else {
            /* U suffix: unsigned int, or unsigned long long when too large. */
            if (v > 0xffffffffULL)
                is_llong = 1;
        }
    }

    {
        Token *t = lex_emit(out, L, TK_NUM);
        if (t) {
            t->line = line;
            t->col = col;
            t->text = cc_strndup(L->cc, L->src + start, L->pos - start);
            t->len = L->pos - start;
            t->ival = (int64_t)v;
            t->is_unsigned = is_unsigned;
            t->is_llong = is_llong;
            /* C11 6.4.4.1: one 'l'/'L' suffix selects long (or unsigned long);
             * ILP32 int and long share a representation, but _Generic and
             * type compatibility still distinguish them. */
            t->is_long = (n_l == 1 && !is_llong);
            t->bad_num = bad_num;
            if (has_wb) {
                t->bitint_width = bitint_width;
                t->is_big_lit = 1;
                for (bi = 0; bi < CC_BITINT_MAXWORDS; bi++)
                    t->big_words[bi] = bw[bi];
                t->ival = (int64_t)((uint64_t)bw[0] |
                                    ((uint64_t)bw[1] << 32));
            }
        }
    }
}

/* Does the token starting at the current position have floating-point
 * syntax?  Handles decimal (".5", "1.", "1e5") and hexadecimal
 * ("0x1.8p+1", "0x1p-4") forms. */
static int lex_float_start(Lexer *L)
{
    int i = L->pos;

    if (i + 1 < L->len && L->src[i] == '0' &&
        (L->src[i + 1] == 'x' || L->src[i + 1] == 'X')) {
        i += 2;
        while (i < L->len &&
               (is_hex((unsigned char)L->src[i]) ||
                src_sep_at(L->src, L->len, i, 16)))
            i++;
        if (i < L->len && L->src[i] == '.')
            return 1;
        if (i < L->len && (L->src[i] == 'p' || L->src[i] == 'P'))
            return 1;
        return 0;
    }
    while (i < L->len &&
           (is_digit((unsigned char)L->src[i]) ||
            src_sep_at(L->src, L->len, i, 10)))
        i++;
    if (i < L->len && L->src[i] == '.')
        return 1;
    if (i < L->len && (L->src[i] == 'e' || L->src[i] == 'E')) {
        int j = i + 1;
        if (j < L->len && (L->src[j] == '+' || L->src[j] == '-'))
            j++;
        if (j < L->len && (is_digit((unsigned char)L->src[j]) ||
                           src_sep_at(L->src, L->len, j, 10)))
            return 1;
    }
    return 0;
}

/* Scan a floating-point constant and emit TK_FNUM. */
static void lex_float(Lexer *L, TokenVec *out)
{
    int start = L->pos;
    int line = L->line;
    int col = L->col;
    int is_hex_lit = 0;
    int is_float_lit = 0;
    double v;

    if (lex_peek(L, 0) == '0' &&
        (lex_peek(L, 1) == 'x' || lex_peek(L, 1) == 'X'))
        is_hex_lit = 1;

    if (is_hex_lit) {
        int hex_digs = 0;
        lex_adv(L);
        lex_adv(L);
        while (is_hex(lex_peek(L, 0)) ||
               src_sep_at(L->src, L->len, L->pos, 16)) {
            if (is_hex(lex_peek(L, 0)))
                hex_digs = 1;
            lex_adv(L);
        }
        if (lex_peek(L, 0) == '.') {
            lex_adv(L);
            while (is_hex(lex_peek(L, 0)) ||
                   src_sep_at(L->src, L->len, L->pos, 16)) {
                if (is_hex(lex_peek(L, 0)))
                    hex_digs = 1;
                lex_adv(L);
            }
        }
        if (!hex_digs)
            lex_error(L, line, col,
                      "hexadecimal floating constant requires hex digits");
        if (lex_peek(L, 0) == 'p' || lex_peek(L, 0) == 'P') {
            lex_adv(L);
            if (lex_peek(L, 0) == '+' || lex_peek(L, 0) == '-')
                lex_adv(L);
            if (!is_digit(lex_peek(L, 0)))
                lex_error(L, line, col,
                          "hexadecimal floating constant requires an exponent");
            while (is_digit(lex_peek(L, 0)) ||
                   src_sep_at(L->src, L->len, L->pos, 10))
                lex_adv(L);
        } else {
            lex_error(L, line, col,
                      "hexadecimal floating constant requires a 'p' exponent");
        }
    } else {
        while (is_digit(lex_peek(L, 0)) ||
               src_sep_at(L->src, L->len, L->pos, 10))
            lex_adv(L);
        if (lex_peek(L, 0) == '.') {
            lex_adv(L);
            while (is_digit(lex_peek(L, 0)) ||
                   src_sep_at(L->src, L->len, L->pos, 10))
                lex_adv(L);
        }
        if (lex_peek(L, 0) == 'e' || lex_peek(L, 0) == 'E') {
            lex_adv(L);
            if (lex_peek(L, 0) == '+' || lex_peek(L, 0) == '-')
                lex_adv(L);
            if (!is_digit(lex_peek(L, 0)))
                lex_error(L, line, col, "exponent has no digits");
            while (is_digit(lex_peek(L, 0)) ||
                   src_sep_at(L->src, L->len, L->pos, 10))
                lex_adv(L);
        }
    }

    if (lex_peek(L, 0) == 'f' || lex_peek(L, 0) == 'F') {
        is_float_lit = 1;
        lex_adv(L);
    } else if (lex_peek(L, 0) == 'l' || lex_peek(L, 0) == 'L') {
        /* 'l'/'L' selects long double, which MiniOS maps to double. */
        lex_adv(L);
    }
    if (is_ident_cont(lex_peek(L, 0))) {
        lex_error(L, line, col, "invalid suffix on floating constant");
        while (is_ident_cont(lex_peek(L, 0)))
            lex_adv(L);
    }

    v = cc_parse_double(L->src + start, L->pos - start);
    {
        Token *t = lex_emit(out, L, TK_FNUM);
        if (t) {
            t->line = line;
            t->col = col;
            t->text = cc_strndup(L->cc, L->src + start, L->pos - start);
            t->len = L->pos - start;
            t->fval = is_float_lit ? (double)(float)v : v;
            t->is_float_lit = is_float_lit;
        }
    }
}

/* C11 6.4.4.4 character constant.  `enc` is the optional u/U/L prefix. */
static void lex_char(Lexer *L, TokenVec *out, StrEnc enc, int line, int col)
{
    Buf units;
    int closed = 0;
    int n;
    int i;
    int64_t value = 0;

    buf_init(&units);
    lex_adv(L); /* opening quote */
    n = lex_literal_body(L, '\'', &units, &closed);
    if (!closed) {
        cc_error(L->cc, L->file, line, col, "unterminated character constant");
        L->failed = 1;
    }
    if (n == 0) {
        cc_error(L->cc, L->file, line, col, "empty character constant");
        L->failed = 1;
    }

    if (enc == STR_NONE) {
        uint32_t v = 0;
        for (i = 0; i < n; i++) {
            unsigned int u = lit_unit(&units, i);
            if (u & LIT_NUMERIC) {
                v = (v << 8) | ((u & 0x7FFFFFFFu) & 0xFFu);
            } else {
                Buf tmp;
                int k;
                buf_init(&tmp);
                utf8_put_cp(&tmp, u);
                for (k = 0; k < tmp.len; k++)
                    v = (v << 8) | (uint32_t)(unsigned char)tmp.data[k];
                buf_free(&tmp);
            }
        }
        value = (int64_t)(int32_t)v;
    } else {
        unsigned int u;
        if (n != 1)
            cc_error(L->cc, L->file, line, col,
                     "character constant with a prefix must contain "
                     "exactly one character");
        u = lit_unit(&units, 0);
        value = (int64_t)((u & LIT_NUMERIC) ? (u & 0x7FFFFFFFu) : u);
        if (enc == STR_UTF16 && value > 0xFFFF) {
            cc_error(L->cc, L->file, line, col,
                     "character constant is too large for char16_t");
            L->failed = 1;
        }
        /* ISO C23 6.4.4.4p10: a UTF-8 character constant is a single
         * unsigned char code unit, so the code point must fit in 0x7F. */
        if (enc == STR_UTF8 && value > 0x7F) {
            cc_error(L->cc, L->file, line, col,
                     "UTF-8 character constant is too large for a single "
                     "code unit");
            L->failed = 1;
        }
    }
    buf_free(&units);

    {
        Token *t = lex_emit(out, L, TK_NUM);
        if (t) {
            t->line = line;
            t->col = col;
            t->text = cc_strdup(L->cc, "<char>");
            t->len = 6;
            t->ival = value;
            t->str_enc = (int)enc;
            t->is_unsigned = (enc == STR_UTF8 || enc == STR_UTF16 ||
                              enc == STR_UTF32);
            t->is_llong = 0;
        }
    }
}

/* C11 6.4.5 string literal with an optional u8/u/U/L prefix. */
static void lex_string(Lexer *L, TokenVec *out, StrEnc enc, int line, int col)
{
    Buf units;
    Buf text;
    int closed = 0;
    int n;
    int i;
    unsigned int *copy;

    buf_init(&units);
    buf_init(&text);
    lex_adv(L); /* opening quote */
    n = lex_literal_body(L, '"', &units, &closed);
    if (!closed) {
        cc_error(L->cc, L->file, line, col, "unterminated string literal");
        L->failed = 1;
    }

    /* Best-effort UTF-8 spelling for stringification and diagnostics.  The
     * exact encoded bytes are rebuilt from `units` by the parser, so this
     * text never decides the final representation. */
    for (i = 0; i < n; i++) {
        unsigned int u = lit_unit(&units, i);
        if (u & LIT_NUMERIC) {
            unsigned int v = u & 0x7FFFFFFFu;
            if ((enc == STR_NONE || enc == STR_UTF8) && v <= 0xFFu) {
                buf_putc(&text, (int)v);
            } else if (v <= 0x10FFFFu) {
                utf8_put_cp(&text, v);
            } else {
                buf_putc(&text, '?');
            }
        } else {
            utf8_put_cp(&text, u);
        }
    }
    buf_putc(&text, 0);

    copy = (unsigned int *)cc_alloc(L->cc, (n > 0 ? n : 1) * 4);
    if (copy && n > 0 && units.data)
        memcpy(copy, units.data, (size_t)n * 4);

    {
        Token *t = lex_emit(out, L, TK_STR);
        if (t) {
            t->line = line;
            t->col = col;
            t->text = cc_strndup(L->cc, text.data ? text.data : "", text.len - 1);
            t->len = text.len; /* includes NUL */
            t->str_enc = (int)enc;
            t->units = copy;
            t->nunits = n;
        }
    }
    buf_free(&units);
    buf_free(&text);
}

static void lex_punct(Lexer *L, TokenVec *out)
{
    int start = L->pos;
    int line = L->line;
    int col = L->col;
    int c = lex_peek(L, 0);
    int d = lex_peek(L, 1);
    int e = lex_peek(L, 2);
    int f = lex_peek(L, 3);
    int digraph = 0;
    TokKind kind = TK_EOF;

    switch (c) {
    case '(': kind = TK_LPAREN; lex_adv(L); break;
    case ')': kind = TK_RPAREN; lex_adv(L); break;
    case '{': kind = TK_LBRACE; lex_adv(L); break;
    case '}': kind = TK_RBRACE; lex_adv(L); break;
    case '[': kind = TK_LBRACKET; lex_adv(L); break;
    case ']': kind = TK_RBRACKET; lex_adv(L); break;
    case ';': kind = TK_SEMI; lex_adv(L); break;
    case ',': kind = TK_COMMA; lex_adv(L); break;
    case '?': kind = TK_QUESTION; lex_adv(L); break;
    case '~': kind = TK_TILDE; lex_adv(L); break;
    case ':':
        /* ISO C23 6.4.6 digraph `:>` -> `]`. */
        if (d == '>') { kind = TK_RBRACKET; digraph = 1; lex_adv(L); lex_adv(L); }
        else { kind = TK_COLON; lex_adv(L); }
        break;
    case '.':
        if (d == '.' && e == '.') {
            kind = TK_ELLIPSIS;
            lex_adv(L); lex_adv(L); lex_adv(L);
        } else {
            kind = TK_DOT;
            lex_adv(L);
        }
        break;
    case '+':
        if (d == '+') { kind = TK_INC; lex_adv(L); lex_adv(L); }
        else if (d == '=') { kind = TK_ADD_ASSIGN; lex_adv(L); lex_adv(L); }
        else { kind = TK_PLUS; lex_adv(L); }
        break;
    case '-':
        if (d == '-') { kind = TK_DEC; lex_adv(L); lex_adv(L); }
        else if (d == '=') { kind = TK_SUB_ASSIGN; lex_adv(L); lex_adv(L); }
        else if (d == '>') { kind = TK_ARROW; lex_adv(L); lex_adv(L); }
        else { kind = TK_MINUS; lex_adv(L); }
        break;
    case '*':
        if (d == '=') { kind = TK_MUL_ASSIGN; lex_adv(L); lex_adv(L); }
        else { kind = TK_STAR; lex_adv(L); }
        break;
    case '/':
        if (d == '=') { kind = TK_DIV_ASSIGN; lex_adv(L); lex_adv(L); }
        else { kind = TK_SLASH; lex_adv(L); }
        break;
    case '%':
        /* ISO C23 6.4.6 digraphs: `%:%:` -> `##`, `%:` -> `#`,
         * `%>` -> `}`.  The longest spelling must be tried first. */
        if (d == ':' && e == '%' && f == ':') {
            kind = TK_HASHHASH; digraph = 1;
            lex_adv(L); lex_adv(L); lex_adv(L); lex_adv(L);
        } else if (d == ':') {
            kind = TK_HASH; digraph = 1;
            lex_adv(L); lex_adv(L);
        } else if (d == '>') {
            kind = TK_RBRACE; digraph = 1;
            lex_adv(L); lex_adv(L);
        } else if (d == '=') { kind = TK_MOD_ASSIGN; lex_adv(L); lex_adv(L); }
        else { kind = TK_PERCENT; lex_adv(L); }
        break;
    case '&':
        if (d == '&') { kind = TK_LAND; lex_adv(L); lex_adv(L); }
        else if (d == '=') { kind = TK_AND_ASSIGN; lex_adv(L); lex_adv(L); }
        else { kind = TK_AMP; lex_adv(L); }
        break;
    case '|':
        if (d == '|') { kind = TK_LOR; lex_adv(L); lex_adv(L); }
        else if (d == '=') { kind = TK_OR_ASSIGN; lex_adv(L); lex_adv(L); }
        else { kind = TK_PIPE; lex_adv(L); }
        break;
    case '^':
        if (d == '=') { kind = TK_XOR_ASSIGN; lex_adv(L); lex_adv(L); }
        else { kind = TK_CARET; lex_adv(L); }
        break;
    case '!':
        if (d == '=') { kind = TK_NE; lex_adv(L); lex_adv(L); }
        else { kind = TK_BANG; lex_adv(L); }
        break;
    case '=':
        if (d == '=') { kind = TK_EQ; lex_adv(L); lex_adv(L); }
        else { kind = TK_ASSIGN; lex_adv(L); }
        break;
    case '<':
        /* ISO C23 6.4.6 digraphs: `<:` -> `[`, `<%` -> `{`. */
        if (d == ':') { kind = TK_LBRACKET; digraph = 1; lex_adv(L); lex_adv(L); }
        else if (d == '%') { kind = TK_LBRACE; digraph = 1; lex_adv(L); lex_adv(L); }
        else if (d == '=') { kind = TK_LE; lex_adv(L); lex_adv(L); }
        else if (d == '<') {
            if (e == '=') { kind = TK_SHL_ASSIGN; lex_adv(L); lex_adv(L); lex_adv(L); }
            else { kind = TK_SHL; lex_adv(L); lex_adv(L); }
        } else { kind = TK_LT; lex_adv(L); }
        break;
    case '>':
        if (d == '=') { kind = TK_GE; lex_adv(L); lex_adv(L); }
        else if (d == '>') {
            if (e == '=') { kind = TK_SHR_ASSIGN; lex_adv(L); lex_adv(L); lex_adv(L); }
            else { kind = TK_SHR; lex_adv(L); lex_adv(L); }
        } else { kind = TK_GT; lex_adv(L); }
        break;
    case '#':
        if (d == '#') { kind = TK_HASHHASH; lex_adv(L); lex_adv(L); }
        else { kind = TK_HASH; lex_adv(L); }
        break;
    default:
        /* Keep unknown characters as a token instead of failing here: an
         * `#if 0` group may legally contain arbitrary non-C text (SQLite's
         * amalgamation embeds a Tcl script).  The preprocessor reports the
         * ISO diagnostic only when such a token survives into active code. */
        kind = TK_STRAY;
        lex_adv(L);
        break;
    }
    /* Preserve the original digraph spelling (`<:`, `%:%:`, ...) so that
     * # stringification matches the source and Clang, which spells a digraph
     * token exactly as written. */
    if (digraph) {
        char *text = cc_strndup(L->cc, L->src + start, L->pos - start);
        lex_emit_text(out, L, kind, text, L->pos - start);
    } else {
        lex_emit(out, L, kind);
    }
    if (out->len > 0) {
        out->data[out->len - 1].line = line;
        out->data[out->len - 1].col = col;
    }
}

int cc_lex(CcState *cc, const char *file, const char *src, int len,
           TokenVec *out)
{
    Lexer L;

    L.cc = cc;
    L.file = file;
    L.src = src;
    L.len = len;
    L.pos = 0;
    L.line = 1;
    L.col = 1;
    L.bol = 1;
    L.space = 1;
    L.failed = 0;

    while (L.pos < L.len) {
        int c = lex_peek(&L, 0);

        if (c == '\\' && (lex_peek(&L, 1) == '\n' ||
                          (lex_peek(&L, 1) == '\r' && lex_peek(&L, 2) == '\n'))) {
            lex_adv(&L);
            if (lex_peek(&L, 0) == '\r')
                lex_adv(&L);
            if (lex_peek(&L, 0) == '\n')
                lex_adv(&L);
            /* Logical line continues: do not reset bol. */
            continue;
        }

        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            L.space = 1;
            lex_adv(&L);
            continue;
        }

        if (c == '\n') {
            lex_emit(out, &L, TK_NL);
            lex_adv(&L);
            L.bol = 1;
            L.space = 1;
            continue;
        }

        if (c == '/' && lex_peek(&L, 1) == '/') {
            L.space = 1;
            lex_adv(&L);
            lex_adv(&L);
            while (lex_peek(&L, 0) >= 0) {
                int ch = lex_peek(&L, 0);
                if (ch == '\\' &&
                    (lex_peek(&L, 1) == '\n' ||
                     (lex_peek(&L, 1) == '\r' && lex_peek(&L, 2) == '\n'))) {
                    lex_adv(&L);
                    if (lex_peek(&L, 0) == '\r')
                        lex_adv(&L);
                    if (lex_peek(&L, 0) == '\n')
                        lex_adv(&L);
                    continue;
                }
                if (ch == '\n')
                    break;
                lex_adv(&L);
            }
            continue;
        }

        if (c == '/' && lex_peek(&L, 1) == '*') {
            int line = L.line;
            int col = L.col;
            int closed = 0;
            lex_adv(&L);
            lex_adv(&L);
            L.space = 1;
            while (lex_peek(&L, 0) >= 0) {
                if (lex_peek(&L, 0) == '*' && lex_peek(&L, 1) == '/') {
                    lex_adv(&L);
                    lex_adv(&L);
                    closed = 1;
                    break;
                }
                if (lex_peek(&L, 0) == '\n') {
                    lex_adv(&L);
                    L.bol = 1;
                } else {
                    lex_adv(&L);
                }
            }
            if (!closed) {
                cc_error(cc, file, line, col, "unterminated block comment");
                L.failed = 1;
            }
            continue;
        }

        /* C11 6.4.5 / 6.4.4.4: u8"", u"", U"", L"" string literals and
         * u'', U'', L'' character literals.  A prefix that is not directly
         * followed by a quote stays an ordinary identifier. */
        {
            int d1 = lex_peek(&L, 1);
            int d2 = lex_peek(&L, 2);
            StrEnc enc = STR_NONE;
            int plen = 0;

            if (c == 'u' && d1 == '8' && (d2 == '"' || d2 == '\'')) {
                enc = STR_UTF8;
                plen = 2;
            } else if (c == 'u' && (d1 == '"' || d1 == '\'')) {
                enc = STR_UTF16;
                plen = 1;
            } else if (c == 'U' && (d1 == '"' || d1 == '\'')) {
                enc = STR_UTF32;
                plen = 1;
            } else if (c == 'L' && (d1 == '"' || d1 == '\'')) {
                enc = STR_WIDE;
                plen = 1;
            }
            if (plen > 0) {
                int line = L.line;
                int col = L.col;
                int k;
                for (k = 0; k < plen; k++)
                    lex_adv(&L);
                if (lex_peek(&L, 0) == '"')
                    lex_string(&L, out, enc, line, col);
                else
                    lex_char(&L, out, enc, line, col);
                continue;
            }
        }

        if (is_ident_start(c)) {
            int start = L.pos;
            int line = L.line;
            int col = L.col;
            char *text;

            while (is_ident_cont(lex_peek(&L, 0)))
                lex_adv(&L);
            text = cc_strndup(cc, L.src + start, L.pos - start);
            lex_emit_text(out, &L, TK_IDENT, text, L.pos - start);
            if (out->len > 0) {
                out->data[out->len - 1].line = line;
                out->data[out->len - 1].col = col;
            }
            continue;
        }

        if (is_digit(c)) {
            if (lex_float_start(&L))
                lex_float(&L, out);
            else
                lex_number(&L, out);
            continue;
        }

        /* ".5" is a floating-point constant, while ".member" and "..."
         * keep their punctuation meaning. */
        if (c == '.' && is_digit(lex_peek(&L, 1))) {
            lex_float(&L, out);
            continue;
        }

        if (c == '\'') {
            lex_char(&L, out, STR_NONE, L.line, L.col);
            continue;
        }

        if (c == '"') {
            lex_string(&L, out, STR_NONE, L.line, L.col);
            continue;
        }

        lex_punct(&L, out);
    }

    {
        Token eof;
        memset(&eof, 0, sizeof(eof));
        eof.kind = TK_EOF;
        eof.file = file;
        eof.line = L.line;
        eof.col = L.col;
        eof.text = (char *)cc_tok_text(TK_EOF);
        eof.at_bol = 1;
        tokvec_push(out, &eof);
    }
    return L.failed ? -1 : 0;
}
