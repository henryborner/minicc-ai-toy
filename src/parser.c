/* MiniCC compiler frontend - recursive-descent parser and type checker.
 *
 * 100% original MIT code.  Covers the MiniCC Tier 1 language:
 *   void/_Bool/char/short/int/long, pointers, arrays, functions and function
 *   pointers, struct/union/enum/typedef, const/static/extern, prototypes and
 *   variadic calls, C99 block declarations, all statements, the full operator
 *   precedence ladder, sizeof/casts, initializers and constant expressions.
 *
 * Diagnostics use the file:line:col: error: ... format and never abort.
 */
#include "minicc.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Parser context                                                      */
/* ------------------------------------------------------------------ */

typedef struct Scope {
    Sym *syms;
    Type *tags;
    struct Scope *parent;
} Scope;

typedef struct ParamDecl {
    Type *type;
    char *name;
    Sym *sym;           /* prototype-scope symbol so later VLA bounds can
                         * reference earlier parameters (M7d) */
    const char *file;
    int line;
    int col;
    struct ParamDecl *next;
} ParamDecl;

typedef enum DeclKind {
    D_NAME = 0,
    D_PTR,
    D_ARRAY,
    D_FUNC,
    D_PAREN
} DeclKind;

typedef struct Decl {
    DeclKind kind;
    struct Decl *inner;
    int array_len;
    int ptr_const;
    int ptr_atomic;         /* C11 `_Atomic` on the pointer qualifier list */
    struct Node *len_expr;  /* non-const array length expression (M7d) */
    ParamDecl *params;
    int nparams;
    int variadic;
    char *name;
    const char *file;
    int line;
    int col;
} Decl;

typedef struct Parser {
    CcState *cc;
    Token *toks;
    int ntok;
    int pos;
    int failed;

    Scope *scope;
    Sym *func;
    int loop_depth;
    int switch_depth;
    int frame_off;
    int param_off;

    Node *labels;
    Node *gotos;
    Decl *last_func_decl;
    Node *block;        /* ND_BLOCK currently being parsed (M7d) */
} Parser;

/* C23 6.7.12 attribute semantics collected from `[[...]]` sequences. */
typedef struct Attrs {
    int noreturn;
    int nodiscard;
    int deprecated;
    /* M17a GNU attributes that affect layout: `packed` on an aggregate and
     * `aligned(N)` on a type/object/field.  `aligned` is folded into the same
     * plumbing as C11 `_Alignas`; every other GNU attribute is ignored. */
    int packed;
    int aligned;
    char *deprecated_msg;
    char *nodiscard_msg;
} Attrs;

typedef struct DeclSpec {
    Type *type;
    Attrs attrs;
    int is_typedef;
    int is_static;
    int is_extern;
    int is_const;
    int saw_any;
    int is_inline;      /* C99 function specifier (M7d) */
    int is_noreturn;    /* C11 _Noreturn function specifier (M8a) */
    int is_thread_local;/* C11 _Thread_local storage class (M8a) */
    int is_auto;        /* C11 _Thread_local conflict detection (M8a);
                         * C23 type inference when no type specifier (M10a) */
    int is_auto_infer;  /* `auto` with no explicit type specifier (M10a) */
    int is_constexpr;   /* C23 `constexpr` storage-class specifier (M10b) */
    int is_register;
    int is_atomic;      /* C11 `_Atomic` type qualifier (M8d) */
    int anon_aggregate; /* specifier was an untagged struct/union definition
                         * eligible for an anonymous member (M8a) */
    int align_req;       /* C11 `_Alignas` requested alignment (M8b); 0 = none */
    int gnu_align;       /* M17a `__attribute__((aligned(N)))` request; kept
                          * separate so a GNU attribute on a function parameter
                          * is ignored instead of diagnosed like _Alignas. */
} DeclSpec;

/* Effective object/field alignment request: C11 `_Alignas` or GNU
 * `__attribute__((aligned(N)))`, whichever is stricter (M17a). */
static int ds_align_of(const DeclSpec *ds)
{
    int a = ds->align_req;
    if (ds->gnu_align > a)
        a = ds->gnu_align;
    return a;
}

/* Forward declarations for mutually recursive parsing. */
static Node *parse_expression(Parser *p);
static Node *parse_assignment(Parser *p);
static Node *parse_conditional(Parser *p);
static Node *parse_statement(Parser *p);
static Node *parse_compound(Parser *p, int new_scope);
static Node *parse_local_decl(Parser *p);
static Node *parse_cast(Parser *p);
static DeclSpec parse_declspec(Parser *p, int allow_storage);
static Decl *parse_declarator(Parser *p, int allow_abstract);
static Type *apply_decl(Parser *p, Type *base, Decl *d);
static Type *parse_type_name(Parser *p);
static Type *parse_struct_union(Parser *p, int is_union);
static Type *parse_enum(Parser *p);
static InitItem *parse_init_value(Parser *p, Type *ty, int off, int flat_ok);
static int alloc_temp(Parser *p, int size, int align);
static int alloc_local(Parser *p, Type *ty);
static Node *parse_compound_literal(Parser *p, Type *ty, Token *tok,
                                    int force_static, int is_constexpr);
static Node *parse_postfix_ops(Parser *p, Node *e);
static StrLit *parse_string_literal(Parser *p);
static void parse_static_assert(Parser *p);
static Node *parse_generic(Parser *p);
static Node *parse_atomic_builtin(Parser *p, Token *tok);
static Node *parse_unreachable_builtin(Parser *p, Token *tok);
static Node *parse_ckd_builtin(Parser *p, Token *tok);
static Node *parse_va_start_builtin(Parser *p, Token *tok);
static Node *parse_complex_builtin(Parser *p, Token *tok);
static int check_alignas_type(Parser *p, Token *t, Type *ty, int a);
static int is_declspec_start(Parser *p, Token *t);
static int is_type_name_start(Parser *p, Token *t);

/* ------------------------------------------------------------------ */
/* Token access                                                        */
/* ------------------------------------------------------------------ */

static Token *cur(Parser *p)
{
    if (p->pos >= p->ntok)
        return &p->toks[p->ntok - 1];
    return &p->toks[p->pos];
}

static Token *peek(Parser *p, int n)
{
    int i = p->pos + n;
    if (i >= p->ntok)
        i = p->ntok - 1;
    if (i < 0)
        i = 0;
    return &p->toks[i];
}

static int at(Parser *p, TokKind k)
{
    return cur(p)->kind == k;
}

static int at_kw(Parser *p, const char *s)
{
    return cur(p)->kind == TK_IDENT && strcmp(cur(p)->text, s) == 0;
}

static Token *advance(Parser *p)
{
    Token *t = cur(p);
    if (p->pos < p->ntok - 1)
        p->pos++;
    return t;
}

static int accept(Parser *p, TokKind k)
{
    if (at(p, k)) {
        advance(p);
        return 1;
    }
    return 0;
}

static int accept_kw(Parser *p, const char *s)
{
    if (at_kw(p, s)) {
        advance(p);
        return 1;
    }
    return 0;
}

static void perrf(Parser *p, Token *t, const char *fmt, ...)
{
    char msg[768];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    msg[sizeof(msg) - 1] = '\0';
    cc_error(p->cc, t->file, t->line, t->col, "%s", msg);
    p->failed = 1;
}

static int expect(Parser *p, TokKind k, const char *what)
{
    if (accept(p, k))
        return 1;
    perrf(p, cur(p), "expected %s", what);
    return 0;
}

static char *expect_ident(Parser *p, const char *what)
{
    char *name;
    if (!at(p, TK_IDENT)) {
        perrf(p, cur(p), "expected %s", what);
        return NULL;
    }
    name = advance(p)->text;
    return name;
}

/* ------------------------------------------------------------------ */
/* Scopes and symbols                                                  */
/* ------------------------------------------------------------------ */

static void enter_scope(Parser *p)
{
    Scope *s = (Scope *)cc_alloc(p->cc, (int)sizeof(Scope));
    s->parent = p->scope;
    p->scope = s;
}

static void leave_scope(Parser *p)
{
    if (p->scope)
        p->scope = p->scope->parent;
}

static void add_sym(Parser *p, Sym *s)
{
    if (p->scope) {
        s->next = p->scope->syms;
        p->scope->syms = s;
    } else {
        s->next_global = p->cc->globals;
        p->cc->globals = s;
    }
}

static Sym *find_scoped(Parser *p, const char *name)
{
    Scope *sc;
    Sym *s;

    if (!name)
        return NULL;
    for (sc = p->scope; sc; sc = sc->parent) {
        for (s = sc->syms; s; s = s->next) {
            if (s->name && strcmp(s->name, name) == 0)
                return s;
        }
    }
    for (s = p->cc->globals; s; s = s->next_global) {
        if (s->tu_hidden)
            continue;
        if (s->name && strcmp(s->name, name) == 0)
            return s;
    }
    return NULL;
}

/* File-scope name lookup for declarations: skips names that belong to an
 * earlier translation unit (M13a `tu_hidden`). */
static Sym *find_global(Parser *p, const char *name)
{
    Sym *s;

    for (s = p->cc->globals; s; s = s->next_global) {
        if (s->tu_hidden)
            continue;
        if (s->name && strcmp(s->name, name) == 0)
            return s;
    }
    return NULL;
}

/* ISO C 6.2.1p4: an inner block may redeclare (hide) a name from an outer
 * scope.  This is the current-scope lookup used for redeclaration
 * diagnostics: at file scope it searches the global namespace, inside a
 * block only that block's own declarations. */
static Sym *find_this_scope(Parser *p, const char *name)
{
    Sym *s;

    if (!name)
        return NULL;
    if (!p->scope)
        return find_global(p, name);
    for (s = p->scope->syms; s; s = s->next) {
        if (s->name && strcmp(s->name, name) == 0)
            return s;
    }
    return NULL;
}

static Sym *find_typedef(Parser *p, const char *name)
{
    Sym *s = find_scoped(p, name);
    return (s && s->kind == SYM_TYPEDEF) ? s : NULL;
}

/* Public lookup used by the code generator, the UMP1 emitter and the host
 * tests.  It deliberately sees every symbol ever defined, including
 * `tu_hidden` ones from earlier translation units (M13a), because the code
 * generator must still emit those `static` definitions. */
Sym *cc_find_global(CcState *cc, const char *name)
{
    Sym *s;

    if (!cc || !name)
        return NULL;
    for (s = cc->globals; s; s = s->next_global) {
        if (s->name && strcmp(s->name, name) == 0)
            return s;
    }
    return NULL;
}

static Type *find_tag_here(Parser *p, const char *name)
{
    Type *t;
    if (p->scope) {
        for (t = p->scope->tags; t; t = t->tag_next) {
            if (t->tag_name && strcmp(t->tag_name, name) == 0)
                return t;
        }
        return NULL;
    }
    return cc_find_tag(p->cc, name);
}

static Type *find_tag_scoped(Parser *p, const char *name)
{
    Scope *sc;
    Type *t;

    for (sc = p->scope; sc; sc = sc->parent) {
        for (t = sc->tags; t; t = t->tag_next) {
            if (t->tag_name && strcmp(t->tag_name, name) == 0)
                return t;
        }
    }
    for (t = p->cc->tags; t; t = t->tag_next) {
        if (t->tag_name && strcmp(t->tag_name, name) == 0)
            return t;
    }
    return NULL;
}

Type *cc_find_tag(CcState *cc, const char *name)
{
    Type *t;

    if (!cc || !name)
        return NULL;
    for (t = cc->tags; t; t = t->tag_next) {
        if (t->tag_name && strcmp(t->tag_name, name) == 0)
            return t;
    }
    return NULL;
}

static void add_tag(Parser *p, Type *t)
{
    if (p->scope) {
        t->tag_next = p->scope->tags;
        p->scope->tags = t;
    } else {
        t->tag_next = p->cc->tags;
        p->cc->tags = t;
    }
}

/* A qualified aggregate is represented by a shallow copy of the tagged type
 * (see cc_type_qual), so completing the tag later must also complete every
 * clone.  Otherwise `const struct S *p;` followed by `struct S { ... };`
 * would leave `p` pointing at an object with no members. */
static void publish_tag_completion(Type *ty)
{
    Type *q;

    if (!ty)
        return;
    for (q = ty->qual_clones; q; q = q->qual_clone_next) {
        q->members = ty->members;
        q->n_members = ty->n_members;
        q->size = ty->size;
        q->align = ty->align;
        q->is_complete = ty->is_complete;
        q->is_unsigned = ty->is_unsigned;
        q->has_fixed_under = ty->has_fixed_under;
        q->enum_under = ty->enum_under;
        q->enum_defined = ty->enum_defined;
    }
}

static Sym *new_sym(Parser *p, const char *name, SymKind kind, Type *ty)
{
    Sym *s = (Sym *)cc_alloc(p->cc, (int)sizeof(Sym));
    s->name = cc_strdup(p->cc, name);
    s->kind = kind;
    s->type = ty;
    s->param_index = -1;
    s->tu_decl = p->cc->tu_id;
    return s;
}

/* C23 6.7.12 semantics for one declared symbol. */
static void attrs_apply_sym(Sym *s, const Attrs *a)
{
    if (!s || !a)
        return;
    if (a->noreturn)
        s->is_noreturn = 1;
    if (a->nodiscard) {
        s->is_nodiscard = 1;
        if (a->nodiscard_msg)
            s->nodiscard_msg = a->nodiscard_msg;
    }
    if (a->deprecated) {
        s->is_deprecated = 1;
        if (a->deprecated_msg)
            s->deprecated_msg = a->deprecated_msg;
    }
}

static void attrs_apply_type(Type *ty, const Attrs *a)
{
    if (!ty || !a)
        return;
    if (a->nodiscard)
        ty->is_nodiscard = 1;
    /* M17a: GNU layout attributes only make sense on aggregates here.  A bare
     * `aligned(N)` on a scalar declaration is handled through DeclSpec's
     * align_req (exactly like _Alignas), never by mutating a shared primitive
     * Type object. */
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        if (a->packed)
            ty->is_packed = 1;
        if (a->aligned > ty->align)
            ty->align = a->aligned;
    }
}

/* ------------------------------------------------------------------ */
/* Type helpers                                                        */
/* ------------------------------------------------------------------ */

static Type *tag_canonical(Type *t)
{
    return (t && t->qual_owner) ? t->qual_owner : t;
}

/* ISO C11 6.7.2.2 / ISO C23 6.7.2.2: every completed enumerated type is
 * compatible with its underlying integer type (the fixed underlying type
 * `enum_under` when specified or widened past int, otherwise `int` or
 * `unsigned int` matching the i386 GCC/Clang ABI).  Two distinct enum tags
 * are never compatible with each other. */
static int enum_compat_int(Type *en, Type *other)
{
    Type *u;

    if (!en || !other || en->kind != TY_ENUM || other->kind == TY_ENUM)
        return 0;
    if (!en->is_complete)
        return 0;
    u = en->enum_under;
    if (u) {
        if (other->kind != u->kind || other->is_unsigned != u->is_unsigned)
            return 0;
        /* ISO C23 6.2.5: plain `char`, `signed char` and `unsigned char`
         * are three distinct types.  A fixed underlying `char` is therefore
         * compatible only with plain char, not with either explicit
         * signedness spelling (signedness alone already differs for
         * `unsigned char`).  Declaration merging and _Generic both need this
         * exact rule, so it is unconditional. */
        if (u->kind == TY_CHAR &&
            other->is_plain_char != u->is_plain_char)
            return 0;
        if (u->kind == TY_BITINT && other->bitint_width != u->bitint_width)
            return 0;
        return 1;
    }
    return other->kind == TY_INT && other->is_unsigned == en->is_unsigned;
}

static int type_compat(Type *a, Type *b)
{
    int i;

    if (!a || !b)
        return a == b;
    if (a == b)
        return 1;
    /* C11 6.2.7: an atomic type is never compatible with the corresponding
     * non-atomic type (M8d). */
    if (a->is_atomic != b->is_atomic)
        return 0;
    if (a->kind == TY_ENUM && b->kind != TY_ENUM)
        return enum_compat_int(a, b);
    if (b->kind == TY_ENUM && a->kind != TY_ENUM)
        return enum_compat_int(b, a);
    if (a->kind != b->kind)
        return 0;
    if (a->is_unsigned != b->is_unsigned)
        return 0;

    switch (a->kind) {
    case TY_PTR:
        return type_compat(a->base, b->base);
    case TY_ARRAY:
        if (a->array_len >= 0 && b->array_len >= 0 &&
            a->array_len != b->array_len)
            return 0;
        return type_compat(a->base, b->base);
    case TY_FUNC:
        /* nparams==0 && variadic marks an old-style () declaration. */
        if ((a->nparams == 0 && a->is_variadic) ||
            (b->nparams == 0 && b->is_variadic))
            return type_compat(a->base, b->base);
        if (a->nparams != b->nparams)
            return 0;
        if (a->is_variadic != b->is_variadic)
            return 0;
        if (!type_compat(a->base, b->base))
            return 0;
        for (i = 0; i < a->nparams; i++) {
            if (!type_compat(a->params[i], b->params[i]))
                return 0;
        }
        return 1;
    case TY_STRUCT:
    case TY_UNION:
        if (a == b)
            return 1;
        /* A const-qualified aggregate is a shallow clone of the same
         * struct/union type (M10b): it shares the member list and tag name
         * with the original, so it stays compatible with it. */
        return a->members == b->members && a->n_members == b->n_members &&
               a->tag_name == b->tag_name;
    case TY_ENUM:
        return tag_canonical(a) == tag_canonical(b);
    /* ISO C23 `_BitInt(N)`: bit-precise types are compatible only when both
     * the width and the signedness match.  They are distinct from every
     * standard integer type (M10c). */
    case TY_BITINT:
        return a->bitint_width == b->bitint_width;
    default:
        return 1;
    }
}

static int ptr_compat(Type *a, Type *b)
{
    if (!a || !b || a->kind != TY_PTR || b->kind != TY_PTR)
        return 0;
    if (!a->base || !b->base)
        return 1;
    if (a->base->kind == TY_VOID || b->base->kind == TY_VOID)
        return 1;
    return type_compat(a->base, b->base);
}

/* ISO C 6.5.16.1 and 6.5.9 make pointers to differently signed versions of
 * the same integer type incompatible, but GCC ("-Wpointer-sign") and Clang
 * treat the conversion as a warning rather than a hard error.  Report whether
 * `a` and `b` point to integer types that agree in kind, size and atomicity
 * and differ only in `is_unsigned`.  Top-level qualifiers on the pointed-to
 * types are ignored, matching the usual qualification-conversion rules. */
static int ptr_signedness_only(Type *a, Type *b)
{
    Type *pa;
    Type *pb;

    if (!a || !b || a->kind != TY_PTR || b->kind != TY_PTR)
        return 0;
    pa = a->base;
    pb = b->base;
    if (!pa || !pb || !cc_is_integer(pa) || !cc_is_integer(pb))
        return 0;
    if (pa->kind == TY_ENUM || pb->kind == TY_ENUM ||
        pa->kind == TY_BITINT || pb->kind == TY_BITINT)
        return 0;
    return pa->kind == pb->kind && pa->size == pb->size &&
           pa->is_atomic == pb->is_atomic &&
           pa->is_unsigned != pb->is_unsigned;
}

/* Accept a pointer conversion that differs only in target signedness with the
 * GCC/Clang-style warning.  Returns 1 when the diagnostic was emitted. */
static int ptr_sign_warn(Parser *p, Token *tok, Type *a, Type *b)
{
    if (!ptr_signedness_only(a, b))
        return 0;
    cc_warn(p->cc, tok ? tok->file : NULL, tok ? tok->line : 0,
            tok ? tok->col : 0, "pointer targets differ in signedness");
    return 1;
}

/* Lvalue conversion drops the top-level `_Atomic` qualifier (C11 6.3.2.1,
 * M8d).  The object's type keeps the flag so code generation still knows it
 * must emit atomic instructions; expression result types use this copy. */
static Type *strip_atomic(CcState *cc, Type *t)
{
    Type *r;

    if (!t || !t->is_atomic)
        return t;
    r = (Type *)cc_alloc(cc, (int)sizeof(Type));
    *r = *t;
    r->is_atomic = 0;
    return r;
}

static Type *promote_int(CcState *cc, Type *t)
{
    if (!t)
        return cc->ty_int;
    /* ISO C 6.3.1.1(2): a bit-field promotes to `int` when an int can
     * represent every value it can hold (as restricted by its width), and to
     * `unsigned int` otherwise.  On ILP32 that means:
     *   - signed bit-fields of width 1..32 promote to int;
     *   - unsigned bit-fields of width 1..31 promote to int (their maximum
     *     2^width - 1 <= INT_MAX);
     *   - unsigned bit-fields of width 32 promote to unsigned int;
     *   - wider bit-fields keep their declared (64-bit) type.
     * C23 `_BitInt(N)` bit-fields do not undergo the standard promotions. */
    if (t->bitfield_width > 0 && t->kind != TY_BITINT) {
        int w = t->bitfield_width;
        if (w > 32)
            return strip_atomic(cc, t);
        if (w >= 32 && t->is_unsigned)
            return cc->ty_uint;
        return cc->ty_int;
    }
    switch (t->kind) {
    case TY_BOOL:
    case TY_CHAR:
    case TY_SHORT:
        return cc->ty_int;
    case TY_ENUM:
        /* C23 fixed-underlying enums promote to their underlying integer
         * type; the ordinary enum keeps the historical signed-int behavior
         * (M10a). */
        if (t->size == 8)
            return t->is_unsigned ? cc->ty_ullong : cc->ty_llong;
        if (t->size == 4)
            return t->is_unsigned ? cc->ty_uint : cc->ty_int;
        return cc->ty_int;
    case TY_BITINT:
        /* ISO C23 6.3.1.1: bit-precise integer types are never promoted to
         * int; `_BitInt(5) + _BitInt(5)` has type `_BitInt(5)` (M10c). */
        return strip_atomic(cc, t);
    default:
        return strip_atomic(cc, t);
    }
}

/* Effective integer width used by the C23 usual arithmetic conversions.
 * Standard character/short/bool types have already been promoted before this
 * helper is consulted, so only int/long/long long and enum reach it. */
static int int_conv_width(Type *t)
{
    if (!t)
        return 32;
    if (t->kind == TY_BOOL)
        return 1;
    if (t->kind == TY_BITINT)
        return t->bitint_width;
    if (t->kind == TY_ENUM) {
        if (t->has_fixed_under && t->enum_under)
            return int_conv_width(t->enum_under);
        return 32;
    }
    if (t->size == 8)
        return 64;
    return 32;
}

static Type *usual_arith(CcState *cc, Type *a, Type *b)
{
    /* ISO C23 6.3.1.8: if either operand has complex type, the result is
     * complex.  The corresponding real type is double if either operand is
     * double / long double / double _Complex, otherwise float. */
    if (cc_is_complex(a) || cc_is_complex(b)) {
        int wide = 0;
        if (a && (a->kind == TY_DOUBLE || a->kind == TY_CDOUBLE))
            wide = 1;
        if (b && (b->kind == TY_DOUBLE || b->kind == TY_CDOUBLE))
            wide = 1;
        return wide ? cc->ty_cdouble : cc->ty_cfloat;
    }
    /* C99 6.3.1.8: TY_DOUBLE dominates TY_FLOAT, which dominates all
     * integer types (including the 64-bit ones). */
    if (cc_is_float(a) || cc_is_float(b)) {
        if ((a && a->kind == TY_DOUBLE) || (b && b->kind == TY_DOUBLE))
            return cc->ty_double;
        return cc->ty_float;
    }
    a = promote_int(cc, a);
    b = promote_int(cc, b);
    /* ISO C23 6.3.1.8 bit-precise integer rules (M10c): integer promotions
     * do not apply to `_BitInt`, so the greater effective width wins and an
     * equal-width unsigned operand makes the result unsigned.  A standard
     * operand of greater width keeps its own standard type (this is the
     * conversion-rank rule, since `_BitInt(N)` ranks between the standard
     * types of nearby widths). */
    if ((a && a->kind == TY_BITINT) || (b && b->kind == TY_BITINT)) {
        int aw = int_conv_width(a);
        int bw = int_conv_width(b);
        int au = a->is_unsigned ? 1 : 0;
        int bu = b->is_unsigned ? 1 : 0;
        if (aw > bw)
            return a->kind == TY_BITINT
                       ? cc_type_bitint(cc, aw, au)
                       : a;
        if (bw > aw)
            return b->kind == TY_BITINT
                       ? cc_type_bitint(cc, bw, bu)
                       : b;
        /* Equal widths: unsigned wins; the bit-precise type has the higher
         * conversion rank on a tie. */
        if (a->kind == TY_BITINT)
            return cc_type_bitint(cc, aw, au || bu);
        return cc_type_bitint(cc, bw, au || bu);
    }
    /* C99 6.3.1.8.  On ILP32 signed long long can represent every value of
     * unsigned int / unsigned long, so only unsigned long long forces an
     * unsigned 64-bit result. */
    if (a->kind == TY_LLONG || b->kind == TY_LLONG) {
        int au = (a->kind == TY_LLONG && a->is_unsigned);
        int bu = (b->kind == TY_LLONG && b->is_unsigned);
        if (au || bu)
            return cc->ty_ullong;
        return cc->ty_llong;
    }
    if (a->kind == TY_LONG || b->kind == TY_LONG ||
        a->kind == TY_PTR || b->kind == TY_PTR)
        return (a->is_unsigned || b->is_unsigned) ? cc->ty_ulong : cc->ty_long;
    if (a->is_unsigned || b->is_unsigned)
        return cc->ty_uint;
    return cc->ty_int;
}

static int is_null_const(Node *n)
{
    if (!n)
        return 0;
    if (n->kind == ND_NUM)
        return n->ival == 0;
    if (n->kind == ND_CAST)
        return is_null_const(n->lhs);
    return 0;
}

/* C23 6.2.5: nullptr_t is a distinct scalar type.  Unlike an integer zero it
 * may only be used implicitly where a pointer, bool or nullptr_t is wanted. */
static int is_nullptr_type(Type *t)
{
    return t && t->kind == TY_NULLPTR;
}

static int is_nullptr_expr(Node *n)
{
    return n && is_nullptr_type(n->type);
}

static int nullptr_target_ok(Type *dst)
{
    return dst && (dst->kind == TY_PTR || dst->kind == TY_BOOL ||
                   dst->kind == TY_NULLPTR);
}

static int assign_ok(Type *dst, Type *src, Node *src_expr)
{
    if (!dst || !src)
        return 0;
    if (dst->kind == TY_VOID)
        return 1;
    if (dst->kind == TY_STRUCT || dst->kind == TY_UNION)
        return src->kind == dst->kind && type_compat(dst, src);
    if (dst->kind == TY_PTR) {
        if (src->kind == TY_PTR)
            return ptr_compat(dst, src);
        if (src->kind == TY_NULLPTR)
            return 1;
        if (cc_is_integer(src))
            return is_null_const(src_expr);
        return 0;
    }
    if (dst->kind == TY_NULLPTR)
        return src->kind == TY_NULLPTR || is_null_const(src_expr);
    if (dst->kind == TY_BOOL && src->kind == TY_NULLPTR)
        return 1;
    /* Arithmetic conversions: integer <-> float/double and float <-> double
     * follow C99 6.3.1.8 / 6.3.1.5. */
    if (cc_is_arith(dst) && cc_is_arith(src))
        return 1;
    return 0;
}

static int is_lvalue(Node *n)
{
    if (!n)
        return 0;
    switch (n->kind) {
    case ND_VAR:
        return n->sym && n->sym->kind == SYM_VAR;
    case ND_STR:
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

static int is_modifiable(Node *n)
{
    Type *t;
    if (!is_lvalue(n))
        return 0;
    t = n->type;
    if (!t)
        return 0;
    if (t->is_const)
        return 0;
    if (t->kind == TY_ARRAY || t->kind == TY_FUNC)
        return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Attribute / qualifier skipping                                      */
/* ------------------------------------------------------------------ */

static void skip_balanced(Parser *p)
{
    int depth = 0;
    if (!at(p, TK_LPAREN))
        return;
    while (!at(p, TK_EOF)) {
        if (at(p, TK_LPAREN)) {
            depth++;
            advance(p);
        } else if (at(p, TK_RPAREN)) {
            depth--;
            advance(p);
            if (depth <= 0)
                return;
        } else {
            advance(p);
        }
    }
}

/* M17a: consume one GNU attribute (`packed`, `aligned(N)`, `unused`,
 * `format(...)`, ...) and fold the layout-relevant ones into `attrs`.
 * Every other attribute is parsed and ignored, so c-testsuite, SQLite and the
 * MiniOS kernel keep compiling unchanged. */
static void parse_gnu_attribute_one(Parser *p, Attrs *attrs)
{
    Token *t = cur(p);
    const char *name;
    int is_packed;
    int is_aligned;

    if (t->kind != TK_IDENT) {
        advance(p);
        return;
    }
    name = t->text;
    advance(p);
    is_packed = (strcmp(name, "packed") == 0 ||
                 strcmp(name, "__packed__") == 0 ||
                 strcmp(name, "__packed") == 0);
    is_aligned = (strcmp(name, "aligned") == 0 ||
                  strcmp(name, "__aligned__") == 0 ||
                  strcmp(name, "__aligned") == 0);

    if (at(p, TK_LPAREN)) {
        if (is_aligned) {
            int64_t v = 0;
            int uns = 0;
            Node *e;
            advance(p); /* '(' */
            e = parse_assignment(p);
            if (!e || !cc_eval_const(p->cc, e, &v, &uns)) {
                perrf(p, t, "attribute 'aligned' requires an integer "
                            "constant expression");
            } else if (v > 0 && (v & (v - 1)) == 0) {
                if (v > 4096)
                    v = 4096;
                if ((int)v > attrs->aligned)
                    attrs->aligned = (int)v;
            } else if (v != 0) {
                perrf(p, t, "attribute 'aligned' value must be a power of 2");
            }
            /* Tolerate extra arguments (GCC accepts `aligned(N, M)`). */
            while (!at(p, TK_EOF) && !at(p, TK_RPAREN))
                advance(p);
            expect(p, TK_RPAREN, "')'");
        } else {
            skip_balanced(p);
        }
    }
    if (is_packed && attrs)
        attrs->packed = 1;
    if (is_aligned && attrs && attrs->aligned == 0)
        attrs->aligned = 16;    /* bare `aligned`: GCC's useful maximum */
}

/* Parse `__attribute__(( ... ))` (or the single-parenthesis variant). */
static void parse_gnu_attribute_clause(Parser *p, Attrs *attrs)
{
    advance(p); /* __attribute__ */
    if (!at(p, TK_LPAREN))
        return;
    advance(p); /* outer '(' */
    if (at(p, TK_LPAREN)) {
        advance(p); /* inner '(' */
        while (!at(p, TK_EOF) && !at(p, TK_RPAREN)) {
            parse_gnu_attribute_one(p, attrs);
            if (accept(p, TK_COMMA))
                continue;
            break;
        }
        expect(p, TK_RPAREN, "')'");
    } else {
        parse_gnu_attribute_one(p, attrs);
    }
    expect(p, TK_RPAREN, "')'");
}

static void skip_attributes(Parser *p)
{
    for (;;) {
        if (at_kw(p, "__attribute__") || at_kw(p, "__attribute")) {
            parse_gnu_attribute_clause(p, NULL);
        } else if (at_kw(p, "__declspec")) {
            advance(p);
            skip_balanced(p);
        } else if (at_kw(p, "__asm__") || at_kw(p, "__asm")) {
            advance(p);
            skip_balanced(p);
        } else if (at_kw(p, "__extension__")) {
            advance(p);
        } else {
            break;
        }
    }
}

/* C23 6.7.12: `[[...]]` is recognized in the parser only (the lexer keeps
 * TK_LBRACKET unchanged so nested indexing such as `a[b[i]]` is untouched).
 * Two adjacent '[' tokens open an attribute-specifier-sequence. */
static int at_attr_open(Parser *p)
{
    return at(p, TK_LBRACKET) && peek(p, 1)->kind == TK_LBRACKET;
}

/* M17a: any attribute prefix (C23 `[[...]]`, GNU `__attribute__`, or
 * `__declspec`) that may precede a declaration. */
static int at_attr_prefix(Parser *p)
{
    return at_attr_open(p) || at_kw(p, "__attribute__") ||
           at_kw(p, "__attribute") || at_kw(p, "__declspec");
}

static int attr_name_is(const char *name, const char *std)
{
    int n;

    if (!name || !std)
        return 0;
    if (strcmp(name, std) == 0)
        return 1;
    n = (int)strlen(std);
    return name[0] == '_' && name[1] == '_' &&
           strncmp(name + 2, std, (size_t)n) == 0 &&
           strcmp(name + 2 + n, "__") == 0;
}

/* Parse a balanced attribute argument clause, returning the first string
 * literal (used by [[deprecated("reason")]] / [[nodiscard("reason")]]). */
static char *parse_attr_args(Parser *p)
{
    char *msg = NULL;
    int depth = 0;

    if (!at(p, TK_LPAREN))
        return NULL;
    while (!at(p, TK_EOF)) {
        if (at(p, TK_LPAREN)) {
            depth++;
            advance(p);
        } else if (at(p, TK_RPAREN)) {
            depth--;
            advance(p);
            if (depth == 0)
                break;
        } else if (at(p, TK_STR) && !msg) {
            StrLit *s = parse_string_literal(p);
            if (s)
                msg = s->data;
        } else {
            advance(p);
        }
    }
    return msg;
}

static void parse_attribute_sequences(Parser *p, Attrs *attrs)
{
    while (at_attr_open(p)) {
        Token *open = cur(p);
        advance(p); /* '[' */
        advance(p); /* '[' */

        if (accept(p, TK_RBRACKET)) {
            expect(p, TK_RBRACKET, "']'");
            continue;
        }

        for (;;) {
            char *name = NULL;
            char *msg;
            int vendor = 0;

            if (at(p, TK_IDENT)) {
                name = advance(p)->text;
                if (at(p, TK_COLON) && peek(p, 1)->kind == TK_COLON) {
                    advance(p);
                    advance(p);
                    vendor = 1;
                    name = expect_ident(p, "attribute name");
                }
            } else {
                perrf(p, cur(p), "expected an attribute name");
                while (!at(p, TK_EOF) && !at(p, TK_RBRACKET))
                    advance(p);
                break;
            }

            msg = parse_attr_args(p);

            if (!vendor && name) {
                if (attr_name_is(name, "noreturn") ||
                    attr_name_is(name, "_Noreturn"))
                    attrs->noreturn = 1;
                else if (attr_name_is(name, "nodiscard")) {
                    attrs->nodiscard = 1;
                    if (msg && !attrs->nodiscard_msg)
                        attrs->nodiscard_msg = msg;
                } else if (attr_name_is(name, "deprecated")) {
                    attrs->deprecated = 1;
                    if (msg && !attrs->deprecated_msg)
                        attrs->deprecated_msg = msg;
                }
                /* maybe_unused / fallthrough / unsequenced / reproducible
                 * and unknown or vendor attributes are accepted cleanly. */
            }

            if (accept(p, TK_COMMA))
                continue;
            break;
        }

        if (!expect(p, TK_RBRACKET, "']'"))
            return;
        if (!expect(p, TK_RBRACKET, "']'"))
            return;
        (void)open;
    }
}

/* Consume a mixture of C23 [[...]] attributes and GNU __attribute__ forms. */
static void parse_attributes(Parser *p, Attrs *attrs)
{
    for (;;) {
        if (at_attr_open(p)) {
            parse_attribute_sequences(p, attrs);
            continue;
        }
        if (at_kw(p, "__attribute__") || at_kw(p, "__attribute") ||
            at_kw(p, "__declspec") || at_kw(p, "__asm__") ||
            at_kw(p, "__asm") || at_kw(p, "__extension__")) {
            if (at_kw(p, "__attribute__") || at_kw(p, "__attribute"))
                parse_gnu_attribute_clause(p, attrs);
            else
                skip_attributes(p);
            continue;
        }
        break;
    }
}

/* Does an attribute prefix introduce a declaration (rather than a label or
 * a statement such as `[[fallthrough]];`)?  Used by compound-statement
 * parsing to route C23 block items correctly. */
static int attrs_then_declspec(Parser *p)
{
    int save = p->pos;
    Attrs tmp;
    int r;

    memset(&tmp, 0, sizeof(tmp));
    parse_attributes(p, &tmp);
    r = is_declspec_start(p, cur(p));
    p->pos = save;
    return r;
}

static int is_basic_type_kw(const char *s)
{
    static const char *const kws[] = {
        "void", "_Bool", "bool", "char", "short", "int", "long",
        "signed", "unsigned", "float", "double", "struct", "union",
        "enum", "_Complex", "__signed__", "__signed",
        "__minicc_nullptr_t", "typeof", "typeof_unqual", "__typeof__",
        "__typeof", "_BitInt"
    };
    unsigned int i;
    for (i = 0; i < sizeof(kws) / sizeof(kws[0]); i++) {
        if (strcmp(kws[i], s) == 0)
            return 1;
    }
    return 0;
}

static int is_declspec_start(Parser *p, Token *t)
{
    const char *s;

    if (!t || t->kind != TK_IDENT)
        return 0;
    s = t->text;
    if (is_basic_type_kw(s))
        return 1;
    if (strcmp(s, "const") == 0 || strcmp(s, "volatile") == 0 ||
        strcmp(s, "restrict") == 0 || strcmp(s, "__const") == 0 ||
        strcmp(s, "__volatile__") == 0 || strcmp(s, "__restrict") == 0 ||
        strcmp(s, "__restrict__") == 0)
        return 1;
    if (strcmp(s, "typedef") == 0 || strcmp(s, "static") == 0 ||
        strcmp(s, "extern") == 0 || strcmp(s, "auto") == 0 ||
        strcmp(s, "register") == 0 || strcmp(s, "inline") == 0 ||
        strcmp(s, "__inline") == 0 || strcmp(s, "__inline__") == 0 ||
        strcmp(s, "_Noreturn") == 0 || strcmp(s, "_Thread_local") == 0 ||
        strcmp(s, "thread_local") == 0 ||
        strcmp(s, "__thread") == 0 || strcmp(s, "_Alignas") == 0 ||
        strcmp(s, "alignas") == 0 || strcmp(s, "_Atomic") == 0 ||
        strcmp(s, "constexpr") == 0)
        return 1;
    if (find_typedef(p, s))
        return 1;
    return 0;
}

/* C11 6.7.10 `_Static_assert(const-expr, "message");` and the C23
 * single-argument form `_Static_assert(const-expr);`.  Valid at file scope,
 * block scope and inside struct/union member lists; it produces no object. */
static void parse_static_assert(Parser *p)
{
    Token *t = cur(p);
    Node *e;
    StrLit *msg = NULL;
    int64_t v = 0;
    int uns = 0;

    advance(p); /* _Static_assert */
    if (!expect(p, TK_LPAREN, "'('"))
        return;
    e = parse_assignment(p);
    if (accept(p, TK_COMMA)) {
        if (!at(p, TK_STR))
            perrf(p, cur(p), "expected a string literal message");
        else
            msg = parse_string_literal(p);
    }
    expect(p, TK_RPAREN, "')'");
    expect(p, TK_SEMI, "';'");

    if (!e)
        return;
    if (!e->type || !cc_is_integer(cc_decay(p->cc, e->type))) {
        perrf(p, t, "_Static_assert expression is not an integer constant "
                    "expression");
        return;
    }
    if (!cc_eval_const(p->cc, e, &v, &uns)) {
        perrf(p, t, "_Static_assert expression is not an integer constant "
                    "expression");
        return;
    }
    if (v == 0) {
        if (msg && msg->data)
            perrf(p, t, "static assertion failed: %s", msg->data);
        else
            perrf(p, t, "static assertion failed");
    }
}

/* ------------------------------------------------------------------ */
/* Declarators                                                         */
/* ------------------------------------------------------------------ */

static Decl *new_decl(Parser *p, DeclKind kind, Token *t)
{
    Decl *d = (Decl *)cc_alloc(p->cc, (int)sizeof(Decl));
    d->kind = kind;
    d->array_len = -1;
    d->file = t ? t->file : NULL;
    d->line = t ? t->line : 0;
    d->col = t ? t->col : 0;
    return d;
}

static ParamDecl *parse_param_list(Parser *p, int *nparams, int *variadic,
                                   int *unspecified)
{
    ParamDecl *head = NULL;
    ParamDecl **tail = &head;
    int n = 0;

    *nparams = 0;
    *variadic = 0;
    *unspecified = 0;

    if (!expect(p, TK_LPAREN, "'('"))
        return NULL;

    /* C99 prototype scope: earlier parameters are visible to the VLA bounds
     * of later ones, e.g. int sum2d(int r, int c, int a[r][c]). */
    enter_scope(p);

    if (at(p, TK_RPAREN)) {
        /* C23 6.7.6.3: `()` is exactly `(void)` -- not an old-style
         * unspecified-parameter list. */
        advance(p);
        leave_scope(p);
        *unspecified = 1;
        return NULL;
    }
    if (at_kw(p, "void") && peek(p, 1)->kind == TK_RPAREN) {
        advance(p);
        advance(p);
        leave_scope(p);
        return NULL;
    }

    while (!at(p, TK_EOF)) {
        if (at(p, TK_ELLIPSIS)) {
            advance(p);
            *variadic = 1;
            break;
        } else {
            DeclSpec ds = parse_declspec(p, 0);
            Decl *d;
            if (ds.is_auto_infer) {
                perrf(p, cur(p), "inferred 'auto' is not permitted for a "
                                 "function parameter");
                ds.type = p->cc->ty_int;
                ds.is_auto_infer = 0;
            }
            if (ds.align_req)
                perrf(p, cur(p),
                      "_Alignas cannot be applied to a function parameter");
            d = parse_declarator(p, 1);
            Type *ty = apply_decl(p, ds.type, d);
            ParamDecl *pd;
            Token *pt = cur(p);
            Attrs pattrs = ds.attrs;

            if (ty->kind == TY_ARRAY)
                ty = cc_type_ptr(p->cc, ty->base);
            else if (ty->kind == TY_FUNC)
                ty = cc_type_ptr(p->cc, ty);
            parse_attributes(p, &pattrs);

            pd = (ParamDecl *)cc_alloc(p->cc, (int)sizeof(ParamDecl));
            pd->type = ty;
            pd->name = d->name;
            pd->file = pt->file;
            pd->line = pt->line;
            pd->col = pt->col;
            if (d->name) {
                Sym *ps;
                if (find_this_scope(p, d->name))
                    perrf(p, pt, "redefinition of parameter '%s'", d->name);
                ps = new_sym(p, d->name, SYM_VAR, ty);
                ps->is_local = 1;
                ps->is_param = 1;
                ps->is_defined = 1;
                attrs_apply_sym(ps, &pattrs);
                add_sym(p, ps);
                pd->sym = ps;
            }
            *tail = pd;
            tail = &pd->next;
            n++;
        }

        if (accept(p, TK_COMMA))
            continue;
        break;
    }

    if (!expect(p, TK_RPAREN, "')'")) {
        leave_scope(p);
        return head;
    }
    leave_scope(p);
    *nparams = n;
    return head;
}

static Decl *parse_declarator(Parser *p, int allow_abstract)
{
    Decl *d;
    Token *start;

    /* M17a: GNU attributes can sit at any declarator boundary, including
     * inside a nested abstract declarator: `int (ATTR *) (void)`. */
    skip_attributes(p);
    start = cur(p);

    if (at(p, TK_STAR)) {
        Decl *ptr = new_decl(p, D_PTR, start);
        advance(p);
        while (at(p, TK_IDENT)) {
            skip_attributes(p);
            if (at_kw(p, "const") || at_kw(p, "__const")) {
                ptr->ptr_const = 1;
                advance(p);
            } else if (at_kw(p, "_Atomic")) {
                ptr->ptr_atomic = 1;
                advance(p);
            } else if (at_kw(p, "volatile") || at_kw(p, "__volatile__") ||
                       at_kw(p, "restrict") || at_kw(p, "__restrict") ||
                       at_kw(p, "__restrict__")) {
                advance(p);
            } else {
                break;
            }
        }
        {
            /* C23 permits attributes between '*' and the declarator name:
             * `int * [[maybe_unused]] p;`. */
            Attrs pattrs;
            memset(&pattrs, 0, sizeof(pattrs));
            parse_attributes(p, &pattrs);
        }
        ptr->inner = parse_declarator(p, allow_abstract);
        ptr->name = ptr->inner ? ptr->inner->name : NULL;
        return ptr;
    }

    if (at(p, TK_IDENT)) {
        d = new_decl(p, D_NAME, cur(p));
        d->name = advance(p)->text;
    } else if (at(p, TK_LPAREN)) {
        Token *next = peek(p, 1);
        int nested = 1;
        if (allow_abstract &&
            (next->kind == TK_RPAREN || next->kind == TK_ELLIPSIS ||
             is_declspec_start(p, next)))
            nested = 0;
        if (nested) {
            Decl *inner;
            advance(p);
            inner = parse_declarator(p, allow_abstract);
            if (!expect(p, TK_RPAREN, "')'"))
                return inner;
            d = new_decl(p, D_PAREN, start);
            d->inner = inner;
            d->name = inner ? inner->name : NULL;
        } else {
            d = new_decl(p, D_NAME, start);
        }
    } else {
        d = new_decl(p, D_NAME, start);
    }

    for (;;) {
        /* A `[[` here starts an attribute sequence for this declarator, not
         * an array subscript.  Leave it for the declaration parser. */
        if (at_attr_open(p))
            break;
        if (at(p, TK_LBRACKET)) {
            Decl *arr = new_decl(p, D_ARRAY, cur(p));
            int len = -1;
            int unspecified = 0;
            advance(p);
            /* C99 6.7.6.2: array parameter declarators may carry type
             * qualifiers, `static` and the `[*]` VLA placeholder. */
            for (;;) {
                if (at_kw(p, "restrict") || at_kw(p, "__restrict") ||
                    at_kw(p, "__restrict__") || at_kw(p, "const") ||
                    at_kw(p, "__const") || at_kw(p, "volatile") ||
                    at_kw(p, "__volatile__") || at_kw(p, "static")) {
                    advance(p);
                } else {
                    break;
                }
            }
            if (at(p, TK_STAR)) {
                /* `int a[*]` in a prototype: unspecified VLA bound. */
                advance(p);
                unspecified = 1;
            } else if (!at(p, TK_RBRACKET)) {
                Node *e = parse_assignment(p);
                int64_t v = 0;
                int uns = 0;
                if (e && cc_eval_const(p->cc, e, &v, &uns)) {
                    len = (int)v;
                } else {
                    /* C99 VLA: keep the run-time length expression.  It is
                     * validated where the declaration appears (block scope
                     * only); file-scope VLAs are diagnosed there. */
                    len = -1;
                    arr->len_expr = e;
                }
                if (arr->len_expr == NULL && len < 0) {
                    if (e)
                        perrf(p, cur(p), "array size must not be negative");
                    len = 0;
                }
            }
            (void)unspecified;
            if (!expect(p, TK_RBRACKET, "']'"))
                return d;
            arr->array_len = len;
            arr->inner = d;
            arr->name = d->name;
            d = arr;
        } else if (at(p, TK_LPAREN)) {
            Decl *fn = new_decl(p, D_FUNC, cur(p));
            int unspecified = 0;
            fn->params = parse_param_list(p, &fn->nparams, &fn->variadic,
                                          &unspecified);
            (void)unspecified;
            fn->inner = d;
            fn->name = d->name;
            d = fn;
        } else {
            break;
        }
    }
    return d;
}

static Type *apply_decl_ex(Parser *p, Type *base, Decl *d, Decl **func_out)
{
    if (!d)
        return base;

    switch (d->kind) {
    case D_NAME:
        return base;
    case D_PTR: {
        Type *t = cc_type_ptr(p->cc, base);
        if (d->ptr_const)
            t = cc_type_qual(p->cc, t, 1);
        if (d->ptr_atomic)
            t = cc_type_atomic(p->cc, t);
        return apply_decl_ex(p, t, d->inner, func_out);
    }
    case D_ARRAY: {
        Type *t;
        if (d->len_expr) {
            /* C99 VLA: the length (and therefore the size) is a run-time
             * value.  `is_complete` stays 1 so ordinary object declarations
             * accept it; codegen uses the hidden size slot instead. */
            t = cc_type_array(p->cc, base, -1);
            t->is_vla = 1;
            t->vla_len = d->len_expr;
            t->is_unsized = 0;
            t->is_complete = 1;
            t->size = 0;
        } else {
            t = cc_type_array(p->cc, base, d->array_len);
            if (d->array_len >= 0 && base && base->is_vla) {
                /* Fixed-length outer array of a VLA element type: the total
                 * size is still a run-time value. */
                t->is_vla = 1;
                t->is_unsized = 0;
                t->is_complete = 1;
                t->size = 0;
            }
        }
        return apply_decl_ex(p, t, d->inner, func_out);
    }
    case D_FUNC: {
        Type **parr = NULL;
        ParamDecl *pd;
        int i = 0;
        if (d->nparams > 0)
            parr = (Type **)cc_alloc(p->cc, d->nparams * (int)sizeof(Type *));
        for (pd = d->params; pd; pd = pd->next) {
            if (i < d->nparams)
                parr[i++] = pd->type;
        }
        {
            Type *t = cc_type_func(p->cc, base, parr, d->nparams,
                                   d->variadic);
            if (func_out)
                *func_out = d;
            return apply_decl_ex(p, t, d->inner, func_out);
        }
    }
    case D_PAREN:
        return apply_decl_ex(p, base, d->inner, func_out);
    }
    return base;
}

static Type *apply_decl(Parser *p, Type *base, Decl *d)
{
    return apply_decl_ex(p, base, d, NULL);
}

static int type_is_valid(Parser *p, Type *ty, Token *t, int allow_incomplete)
{
    if (!ty)
        return 0;
    if (ty->kind == TY_VOID) {
        perrf(p, t, "variable cannot have type void");
        return 0;
    }
    if (ty->kind == TY_FUNC) {
        perrf(p, t, "variable cannot have function type");
        return 0;
    }
    if (ty->kind == TY_ARRAY) {
        if (ty->base && (ty->base->kind == TY_FUNC ||
                         ty->base->kind == TY_VOID)) {
            perrf(p, t, "array element type is invalid");
            return 0;
        }
    }
    if (!allow_incomplete && !ty->is_complete) {
        perrf(p, t, "variable has incomplete type");
        return 0;
    }
    if (!ty->is_complete && ty->kind != TY_ARRAY) {
        if (!allow_incomplete) {
            perrf(p, t, "variable has incomplete type");
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* C99 variable-length arrays (M7d)                                    */
/* ------------------------------------------------------------------ */

/* Does `ty` (or anything it points to / is an array of) have a run-time
 * byte size?  Fixed arrays of VLA elements count as VLA too. */
static int type_has_vla(Type *ty)
{
    while (ty) {
        if (ty->is_vla)
            return 1;
        if (ty->kind == TY_ARRAY || ty->kind == TY_PTR) {
            ty = ty->base;
            continue;
        }
        return 0;
    }
    return 0;
}

/* Reserve the hidden 4-byte frame slots a VLA type needs.  Called once per
 * declaration while the parser is inside a function; a type object keeps its
 * slots so repeated calls are no-ops. */
static void vla_assign_slots(Parser *p, Type *ty)
{
    if (!p->func || !ty)
        return;
    if (ty->kind == TY_ARRAY) {
        vla_assign_slots(p, ty->base);
        if (!ty->is_vla)
            return;
        if (ty->vla_dim_off == 0)
            ty->vla_dim_off = alloc_temp(p, 4, 4);
        if (ty->vla_size_off == 0)
            ty->vla_size_off = alloc_temp(p, 4, 4);
        return;
    }
    if (ty->kind == TY_PTR)
        vla_assign_slots(p, ty->base);
}

/* ------------------------------------------------------------------ */
/* C11 anonymous struct/union members (M8a)                            */
/* ------------------------------------------------------------------ */

#define CC_MAX_MEMBER_CHAIN 32

/* Resolve `name` in `ty`, descending through anonymous struct/union
 * members (C11 6.7.2.1p13).  `chain` receives the traversal members
 * outermost-first and `*nchain` their count; the returned pointer is
 * `chain[*nchain - 1]` (the member that actually spells `name`) and its
 * `offset` is relative to its immediate parent. */
static Member *member_chain_walk(Type *ty, const char *name, Member **chain,
                                 int *nchain, int depth)
{
    Member *m;

    if (!ty || depth >= CC_MAX_MEMBER_CHAIN)
        return NULL;
    if (ty->kind != TY_STRUCT && ty->kind != TY_UNION)
        return NULL;
    for (m = ty->members; m; m = m->next) {
        if (m->name) {
            if (strcmp(m->name, name) == 0) {
                chain[depth] = m;
                *nchain = depth + 1;
                return m;
            }
            continue;
        }
        if (m->is_bitfield || !m->type)
            continue;
        if (m->type->kind != TY_STRUCT && m->type->kind != TY_UNION)
            continue;
        {
            Member *found = member_chain_walk(m->type, name, chain, nchain,
                                              depth + 1);
            if (found) {
                chain[depth] = m;
                return found;
            }
        }
    }
    return NULL;
}

/* Look `name` up and return a codegen-ready Member whose offset is the
 * cumulative byte offset from `ty`.  Direct members are returned as-is;
 * promoted members get an arena copy carrying the summed offset and the
 * original type/bit-field data.  Emits a diagnostic and returns NULL when
 * the member does not exist. */
static Member *member_resolve(Parser *p, Type *ty, const char *name, Token *t,
                              Member **chain_out, int *nchain_out)
{
    Member *chain[CC_MAX_MEMBER_CHAIN];
    int nchain = 0;
    int i;
    int off = 0;
    Member *m;

    m = member_chain_walk(ty, name, chain, &nchain, 0);
    if (chain_out)
        *chain_out = NULL;
    if (nchain_out)
        *nchain_out = 0;
    if (!m) {
        perrf(p, t, "no member named '%s'", name);
        return NULL;
    }
    for (i = 0; i < nchain; i++)
        off += chain[i]->offset;
    if (nchain > 1) {
        Member *copy = (Member *)cc_alloc(p->cc, (int)sizeof(Member));
        *copy = *m;
        copy->offset = off;
        m = copy;
    }
    if (chain_out)
        *chain_out = chain[0];
    if (nchain_out)
        *nchain_out = nchain;
    return m;
}

/* Collect every name visible in `ty` (direct plus promoted from anonymous
 * members) and diagnose duplicates.  C11 6.7.2.1p13 requires the promoted
 * names not to collide with any other member of the enclosing aggregate. */
typedef struct MemberNameEnt {
    const char *name;
    struct MemberNameEnt *next;
} MemberNameEnt;

static void collect_member_names(Parser *p, Token *t, Type *ty,
                                 MemberNameEnt **head)
{
    Member *m;

    if (!ty || (ty->kind != TY_STRUCT && ty->kind != TY_UNION))
        return;
    for (m = ty->members; m; m = m->next) {
        if (m->name) {
            MemberNameEnt *e;
            for (e = *head; e; e = e->next) {
                if (strcmp(e->name, m->name) == 0) {
                    perrf(p, t, "duplicate member name '%s'", m->name);
                    break;
                }
            }
            e = (MemberNameEnt *)cc_alloc(p->cc,
                                          (int)sizeof(MemberNameEnt));
            e->name = m->name;
            e->next = *head;
            *head = e;
            continue;
        }
        if (m->is_bitfield || !m->type)
            continue;
        if (m->type->kind == TY_STRUCT || m->type->kind == TY_UNION)
            collect_member_names(p, t, m->type, head);
    }
}

/* ------------------------------------------------------------------ */
/* Declaration specifiers                                              */
/* ------------------------------------------------------------------ */

static Type *parse_struct_union(Parser *p, int is_union)
{
    Token *kw = advance(p);
    char *tag = NULL;
    Type *ty = NULL;
    Attrs attrs;

    memset(&attrs, 0, sizeof(attrs));
    parse_attributes(p, &attrs);

    if (at(p, TK_IDENT)) {
        tag = advance(p)->text;
        ty = at(p, TK_LBRACE) ? find_tag_here(p, tag)
                              : find_tag_scoped(p, tag);
    }

    if (ty)
        attrs_apply_type(ty, &attrs);

    if (at(p, TK_LBRACE)) {
        Member *head = NULL;
        Member **tail = &head;
        int n = 0;

        if (ty) {
            if (ty->kind != (is_union ? TY_UNION : TY_STRUCT)) {
                perrf(p, kw, "tag '%s' is not a %s", tag,
                      is_union ? "union" : "struct");
                return ty;
            }
            if (ty->is_complete)
                perrf(p, kw, "redefinition of %s '%s'",
                      is_union ? "union" : "struct", tag ? tag : "");
        } else {
            ty = (Type *)cc_alloc(p->cc, (int)sizeof(Type));
            ty->kind = is_union ? TY_UNION : TY_STRUCT;
            ty->size = 0;
            ty->align = 1;
            ty->is_complete = 0;
            ty->array_len = -1;
            ty->tag_name = tag;
            attrs_apply_type(ty, &attrs);
            if (tag)
                add_tag(p, ty);
        }

        advance(p); /* '{' */
        while (!at(p, TK_RBRACE) && !at(p, TK_EOF)) {
            DeclSpec ds;
            if (accept(p, TK_SEMI))
                continue;

            if (at_kw(p, "_Static_assert") || at_kw(p, "static_assert")) {
                parse_static_assert(p);
                continue;
            }

            ds = parse_declspec(p, 0);
            if (accept(p, TK_SEMI)) {
                /* `struct Tag { ... };` only declares the tag.  An untagged
                 * definition, however, is a C11 anonymous member. */
                if (ds.anon_aggregate && ds.type) {
                    Member *am = (Member *)cc_alloc(p->cc,
                                                    (int)sizeof(Member));
                    am->name = NULL;
                    am->type = ds.type;
                    am->index = n++;
                    if (ds_align_of(&ds) &&
                        check_alignas_type(p, cur(p), ds.type,
                                           ds_align_of(&ds)))
                        am->explicit_align = ds_align_of(&ds);
                    *tail = am;
                    tail = &am->next;
                }
                continue;
            }

            for (;;) {
                Decl *d = parse_declarator(p, 0);
                Type *mty = apply_decl(p, ds.type, d);
                Member *m;
                Token *mt = cur(p);
                Attrs mattrs = ds.attrs;
                int m_align = ds.align_req > ds.gnu_align ? ds.align_req
                                                           : ds.gnu_align;

                parse_attributes(p, &mattrs);
                if (mattrs.aligned > m_align)
                    m_align = mattrs.aligned;
                if (accept(p, TK_COLON)) {
                    /* C99 6.7.2.1 bit-field: `type [name] : const_expr`.
                     * Unnamed padding (`unsigned : 4`) and zero-width
                     * alignment boundaries (`int : 0`) have no name. */
                    Token *wt = cur(p);
                    Node *we;
                    int64_t wv = 0;
                    int wuns = 0;
                    int width;
                    int maxw;

                    if (m_align)
                        perrf(p, mt,
                              "_Alignas cannot be applied to a bit-field");
                    if (!mty || !cc_is_integer(mty))
                        perrf(p, mt, "bit-field has non-integer type");
                    else if (cc_bitint_wide(mty))
                        /* XF-ASSIGN-001: the bit-field contract is built on
                         * 32/64-bit storage units, so a _BitInt wider than 64
                         * bits would be copied as a whole object and silently
                         * ignore bit_offset/bit_width.  Reject it instead of
                         * generating wrong code. */
                        perrf(p, mt, "bit-field of _BitInt wider than 64 bits "
                                     "is not supported");
                    we = parse_assignment(p);
                    if (!we || !cc_eval_const(p->cc, we, &wv, &wuns)) {
                        perrf(p, wt, "bit-field width is not a constant "
                                     "expression");
                        wv = 0;
                    }
                    if (wv < 0) {
                        perrf(p, wt, "bit-field width is negative");
                        wv = 0;
                    }
                    maxw = (mty && mty->size > 0) ? mty->size * 8 : 32;
                    if (wv > maxw) {
                        perrf(p, wt, "bit-field width exceeds the width of its "
                                     "type");
                        wv = maxw;
                    }
                    if (wv == 0 && d->name)
                        perrf(p, mt, "named bit-field must have a nonzero "
                                     "width");
                    width = (int)wv;

                    m = (Member *)cc_alloc(p->cc, (int)sizeof(Member));
                    m->name = d->name;
                    m->type = mty ? mty : p->cc->ty_int;
                    m->index = n++;
                    m->is_bitfield = 1;
                    m->bit_width = width;
                    m->bit_offset = 0;
                    m->bf_unit_size = m->type->size > 0 ? m->type->size : 4;
                    m->is_packed = mattrs.packed ? 1u : 0u;
                    *tail = m;
                    tail = &m->next;
                } else {
                    int anon = 0;
                    if (!d->name) {
                        if (ds.anon_aggregate && mty &&
                            (mty->kind == TY_STRUCT ||
                             mty->kind == TY_UNION) &&
                            !mty->tag_name) {
                            /* C11 6.7.2.1p13: an untagged struct/union
                             * definition without a declarator declares an
                             * anonymous member. */
                            anon = 1;
                        } else if (mty && (mty->kind == TY_STRUCT ||
                                           mty->kind == TY_UNION) &&
                                   mty->tag_name) {
                            /* `struct Tag { ... };` inside a member list is
                             * only a tag declaration, never a member. */
                            anon = 2;
                        } else {
                            perrf(p, mt, "struct/union member needs a name");
                        }
                    }
                    if (mty->is_vla)
                        perrf(p, mt, "variable-length array is not allowed "
                                     "in a struct or union member");
                    if (mty->kind == TY_VOID || mty->kind == TY_FUNC ||
                        !mty->is_complete) {
                        if (!(mty->kind == TY_ARRAY && mty->base &&
                              mty->base->is_complete))
                            perrf(p, mt, "struct/union member has incomplete "
                                         "type");
                    }
                    if (d->name || anon == 1) {
                        m = (Member *)cc_alloc(p->cc, (int)sizeof(Member));
                        m->name = d->name;
                        m->type = mty;
                        m->index = n++;
                        m->is_packed = mattrs.packed ? 1u : 0u;
                        if (m_align &&
                            check_alignas_type(p, mt, mty, m_align))
                            m->explicit_align = m_align;
                        *tail = m;
                        tail = &m->next;
                    }
                }
                if (accept(p, TK_COMMA))
                    continue;
                break;
            }
            if (!expect(p, TK_SEMI, "';'"))
                break;
        }
        if (!expect(p, TK_RBRACE, "'}'"))
            return ty;

        /* M17a: attributes may follow the closing brace:
         *   struct S { ... } __attribute__((packed));
         *   typedef struct { ... } __attribute__((packed)) T;
         * Apply them before the member layout below so `packed` and
         * `aligned(N)` change the offsets and sizeof. */
        {
            Attrs post;
            memset(&post, 0, sizeof(post));
            parse_attributes(p, &post);
            attrs_apply_type(ty, &post);
        }

        /* C99 6.7.2.1p16-18: a flexible array member is an incomplete array
         * type as the LAST member of a struct with at least one preceding
         * named member.  It contributes no bytes to sizeof. */
        {
            Member *fm;
            Member *prev_named = NULL;
            for (fm = head; fm; fm = fm->next) {
                if (fm->type && fm->type->kind == TY_ARRAY &&
                    fm->type->array_len < 0 && !fm->type->is_complete) {
                    if (is_union)
                        perrf(p, kw, "flexible array member is not allowed "
                                     "in a union");
                    if (fm->next)
                        perrf(p, kw, "flexible array member must be the last "
                                     "member");
                    if (!prev_named)
                        perrf(p, kw, "flexible array member requires a "
                                     "preceding member");
                }
                if (fm->name)
                    prev_named = fm;
            }
        }

        {
            Member *m;
            int off = 0;
            int maxalign = (ty->align > 1) ? ty->align : 1;
            int maxsize = 0;
            int unit_start = -1;   /* current bit-field storage unit */
            int unit_bytes = 0;
            int unit_used = 0;
            int packed = ty->is_packed;
            int bitpos = 0;        /* packed bit-fields: bit cursor */

            for (m = head; m; m = m->next) {
                int a = cc_type_align(m->type);
                int sz = cc_type_size(m->type);
                int ma;
                int mpacked = packed || m->is_packed;

                if (mpacked) {
                    /* `packed` (on the aggregate or on this field): alignment
                     * 1 unless the field asks for an explicit aligned(N). */
                    ma = (m->explicit_align > 0) ? m->explicit_align : 1;
                } else {
                    ma = (m->explicit_align > a) ? m->explicit_align : a;
                }

                if (m->is_bitfield) {
                    int ub = m->bf_unit_size;
                    if (ub < 1)
                        ub = 1;
                    if (ub > 8)
                        ub = 8;
                    m->bf_unit_size = ub;
                    if (is_union) {
                        /* Every union bit-field overlays the start. */
                        m->offset = 0;
                        m->bit_offset = 0;
                        if (sz > maxsize)
                            maxsize = sz;
                        if (m->name && ma > maxalign)
                            maxalign = ma;
                        continue;
                    }
                    if (mpacked) {
                        int bo;
                        int nb;

                        if (!packed)
                            bitpos = off * 8;
                        if (m->bit_width == 0) {
                            /* `:0` still ends the current bit stream and
                             * aligns the next member to its type boundary. */
                            off = (bitpos + 7) / 8;
                            off = cc_align_up(off, a);
                            bitpos = off * 8;
                            m->offset = off;
                            m->bit_offset = 0;
                            continue;
                        }
                        bo = bitpos & 7;
                        if (bo + m->bit_width > 64) {
                            bitpos = cc_align_up(bitpos, 8);
                            bo = bitpos & 7;
                            if (bo + m->bit_width > 64) {
                                bitpos = cc_align_up(bitpos, 64);
                                bo = 0;
                            }
                        }
                        m->offset = bitpos / 8;
                        m->bit_offset = bo;
                        nb = (bo + m->bit_width + 7) / 8;
                        if (nb < 1)
                            nb = 1;
                        if (nb > 8)
                            nb = 8;
                        m->bf_unit_size = nb;
                        bitpos += m->bit_width;
                        off = (bitpos + 7) / 8;
                        if (m->name && ma > maxalign)
                            maxalign = ma;
                        continue;
                    }
                    if (m->bit_width == 0) {
                        /* `int : 0` closes the current unit and aligns the
                         * next member to the declared type's boundary. */
                        if (unit_start >= 0) {
                            off = unit_start + unit_bytes;
                            unit_start = -1;
                        }
                        off = cc_align_up(off, a);
                        m->offset = off;
                        m->bit_offset = 0;
                        continue;
                    }
                    /* i386 SysV: pack tightly while the field fits inside
                     * one storage unit of the declared type. */
                    if (unit_start < 0 || unit_bytes != ub ||
                        unit_used + m->bit_width > ub * 8) {
                        if (unit_start >= 0)
                            off = unit_start + unit_bytes;
                        off = cc_align_up(off, a);
                        unit_start = off;
                        unit_bytes = ub;
                        unit_used = 0;
                    }
                    m->offset = unit_start;
                    m->bit_offset = unit_used;
                    unit_used += m->bit_width;
                    if (m->name && a > maxalign)
                        maxalign = a;
                    continue;
                }

                /* A non-bit-field member ends any open storage unit. */
                if (unit_start >= 0) {
                    off = unit_start + unit_bytes;
                    unit_start = -1;
                }
                if (is_union) {
                    m->offset = 0;
                    if (sz > maxsize)
                        maxsize = sz;
                    if (ma > maxalign)
                        maxalign = ma;
                    continue;
                }
                if (packed)
                    off = (bitpos + 7) / 8;
                off = cc_align_up(off, ma);
                m->offset = off;
                off += sz;
                bitpos = off * 8;
                if (ma > maxalign)
                    maxalign = ma;
            }
            if (unit_start >= 0)
                off = unit_start + unit_bytes;

            ty->members = head;
            ty->n_members = n;
            ty->align = maxalign;
            ty->size = cc_align_up(is_union ? maxsize : off, maxalign);
            ty->is_complete = 1;
            publish_tag_completion(ty);
            {
                MemberNameEnt *names = NULL;
                collect_member_names(p, kw, ty, &names);
            }
        }
        return ty;
    }

    if (ty) {
        if (ty->kind != (is_union ? TY_UNION : TY_STRUCT))
            perrf(p, kw, "tag '%s' is not a %s", tag,
                  is_union ? "union" : "struct");
        return ty;
    }
    if (!tag) {
        perrf(p, kw, "%s requires a tag or a body",
              is_union ? "union" : "struct");
        return p->cc->ty_int;
    }
    ty = (Type *)cc_alloc(p->cc, (int)sizeof(Type));
    ty->kind = is_union ? TY_UNION : TY_STRUCT;
    ty->size = 0;
    ty->align = 1;
    ty->is_complete = 0;
    ty->array_len = -1;
    ty->tag_name = tag;
    attrs_apply_type(ty, &attrs);
    add_tag(p, ty);
    return ty;
}

/* C23 6.7.2.2: the underlying type of a fixed enumeration must be one of the
 * standard integer types (bool, char/signed/unsigned char, short, int, long,
 * long long and their unsigned forms).  Qualified and derived types, enums,
 * floats and pointers are rejected. */
static int enum_under_ok(Type *t)
{
    if (!t || t->is_const || t->is_atomic)
        return 0;
    switch (t->kind) {
    case TY_BOOL:
    case TY_CHAR:
    case TY_SHORT:
    case TY_INT:
    case TY_LONG:
    case TY_LLONG:
        return 1;
    default:
        return 0;
    }
}

/* Exact representable range of a fixed underlying type, expressed as a
 * 64-bit bit pattern.  `value` is the evaluator's int64_t payload, `uns` its
 * signedness. */
static void enum_check_value(Parser *p, Token *t, Type *under,
                             int64_t value, int uns)
{
    uint64_t uv = (uint64_t)value;
    int err = 0;

    if (!under)
        return;
    if (under->kind == TY_BOOL) {
        if (uns ? (uv > 1) : (value < 0 || value > 1))
            err = 1;
    } else if (under->is_unsigned) {
        uint64_t max = (under->size >= 8)
                           ? ~(uint64_t)0
                           : ((((uint64_t)1) << (under->size * 8)) - 1);
        if (uns ? (uv > max) : (value < 0 || (uint64_t)value > max))
            err = 1;
    } else {
        int64_t max = (under->size >= 8)
                          ? (int64_t)0x7FFFFFFFFFFFFFFFLL
                          : (((int64_t)1 << (under->size * 8 - 1)) - 1);
        int64_t min = -max - 1;
        if (uns ? (uv > (uint64_t)max) : (value < min || value > max))
            err = 1;
    }
    if (err)
        perrf(p, t, "enumerator value is out of range for the enum "
                    "underlying type");
}

/* Would `value + 1` overflow the fixed underlying type? */
static int enum_at_max(Type *under, int64_t value)
{
    if (!under)
        return 0;
    if (under->kind == TY_BOOL)
        return value == 1;
    if (under->is_unsigned) {
        uint64_t max = (under->size >= 8)
                           ? ~(uint64_t)0
                           : ((((uint64_t)1) << (under->size * 8)) - 1);
        return (uint64_t)value == max;
    }
    {
        int64_t max = (under->size >= 8)
                          ? (int64_t)0x7FFFFFFFFFFFFFFFLL
                          : (((int64_t)1 << (under->size * 8 - 1)) - 1);
        return value == max;
    }
}

static void enum_set_under(Type *ty, Type *under)
{
    if (!ty || !under)
        return;
    ty->enum_under = under;
    ty->has_fixed_under = 1;
    ty->size = under->size;
    ty->align = under->align;
    ty->is_unsigned = under->is_unsigned;
    ty->is_complete = 1;
    publish_tag_completion(ty);
}

/* One ordinary-enum enumerator while its final compatible type is unknown.
 * ISO C23 6.7.3.3 chooses the enum's representation from the complete value
 * range, so the enumerator symbol types are corrected after the closing '}'. */
typedef struct EnumRec {
    Sym *sym;
    int64_t value;
    int is_unsigned;
} EnumRec;

/* Provisional type for an enumerator used by a later enumerator expression
 * inside the same enum body.  Values that fit int keep the historical int
 * type; larger values pick the narrowest standard integer that can hold
 * them.  The final pass below replaces out-of-int constants with the enum
 * type once its representation is known. */
static Type *enum_const_type(Parser *p, int64_t v, int uns)
{
    if (uns) {
        uint64_t uv = (uint64_t)v;
        if (uv <= 0x7fffffffULL)
            return p->cc->ty_int;
        if (uv <= 0xffffffffULL)
            return p->cc->ty_uint;
        if (uv <= 0x7fffffffffffffffULL)
            return p->cc->ty_llong;
        return p->cc->ty_ullong;
    }
    if (v < -2147483648LL || v > 2147483647LL)
        return p->cc->ty_llong;
    return p->cc->ty_int;
}

static int enum_const_out_of_int(int64_t v, int uns)
{
    if (uns)
        return (uint64_t)v > 0x7fffffffULL;
    return v < -2147483648LL || v > 2147483647LL;
}

static Type *parse_enum(Parser *p)
{
    Token *kw = advance(p);
    char *tag = NULL;
    Type *ty = NULL;
    Type *under = NULL;
    int has_under = 0;
    Attrs attrs;

    memset(&attrs, 0, sizeof(attrs));
    parse_attributes(p, &attrs);

    if (at(p, TK_IDENT)) {
        tag = advance(p)->text;
        ty = at(p, TK_LBRACE) ? find_tag_here(p, tag)
                              : find_tag_scoped(p, tag);
    }

    if (ty)
        attrs_apply_type(ty, &attrs);

    /* Disambiguate C23 `enum Tag : underlying-type` from `_Generic(x, enum E: expr)`
     * and unnamed enum bit-fields `enum E : 3;` by checking that the token after
     * `:` actually starts a type name. */
    if (at(p, TK_COLON) && is_type_name_start(p, peek(p, 1))) {
        Token *ct;
        advance(p);
        ct = cur(p);
        under = parse_type_name(p);
        if (!enum_under_ok(under)) {
            perrf(p, ct, "enum underlying type must be a standard integer "
                         "type");
            under = NULL;
        } else {
            has_under = 1;
        }
    }

    if (at(p, TK_LBRACE)) {
        int64_t value = 0;
        int value_overflow = 0;
        int enum_has_negative = 0;
        /* ISO C23 6.7.3.3: an ordinary enum whose values do not fit int is
         * represented by the narrowest 32/64-bit integer type that holds the
         * complete range.  These flags describe that range. */
        int fits_int = 1;
        int fits_uint32 = 1;
        int fits_llong = 1;
        int fits_ullong = 1;
        Buf recs;

        buf_init(&recs);
        if (ty) {
            if (ty->kind != TY_ENUM) {
                perrf(p, kw, "tag '%s' is not an enum", tag);
                buf_free(&recs);
                return ty;
            }
            if (ty->enum_defined)
                perrf(p, kw, "redefinition of enum '%s'", tag ? tag : "");
            if (ty->has_fixed_under) {
                if (has_under && !type_compat(ty->enum_under, under))
                    perrf(p, kw, "enum '%s' underlying type does not match "
                                 "its previous declaration",
                          tag ? tag : "");
                else if (!has_under) {
                    under = ty->enum_under;
                    has_under = 1;
                }
                if (has_under && type_compat(ty->enum_under, under)) {
                    under = ty->enum_under;
                    has_under = 1;
                }
            } else if (has_under) {
                if (ty->is_complete && ty->enum_defined)
                    perrf(p, kw, "enum '%s' underlying type does not match "
                                 "its previous declaration",
                          tag ? tag : "");
            }
        } else {
            ty = (Type *)cc_alloc(p->cc, (int)sizeof(Type));
            ty->kind = TY_ENUM;
            ty->size = 4;
            ty->align = 4;
            ty->is_complete = 1;
            ty->array_len = -1;
            ty->tag_name = tag;
            attrs_apply_type(ty, &attrs);
            if (tag)
                add_tag(p, ty);
        }
        if (has_under)
            enum_set_under(ty, under);
        advance(p);
        while (!at(p, TK_RBRACE) && !at(p, TK_EOF)) {
            Token *nt = cur(p);
            char *name = expect_ident(p, "enumerator name");
            int64_t v = value;
            int uns = (under && (under->is_unsigned ||
                                 under->kind == TY_BOOL)) ? 1 : 0;
            Attrs eattrs;
            if (!name)
                break;
            memset(&eattrs, 0, sizeof(eattrs));
            parse_attributes(p, &eattrs);
            if (accept(p, TK_ASSIGN)) {
                Node *e = parse_conditional(p);
                if (!cc_eval_const(p->cc, e, &v, &uns)) {
                    perrf(p, nt, "enumerator value is not a constant");
                    v = value;
                }
            } else if (has_under && value_overflow) {
                perrf(p, nt, "enumerator value overflow for the enum "
                             "underlying type");
            }
            if (has_under)
                enum_check_value(p, nt, under, v, uns);
            if (!has_under) {
                uint64_t uv = (uint64_t)v;
                if (uns) {
                    if (uv > 0x7fffffffULL)
                        fits_int = 0;
                    if (uv > 0xffffffffULL)
                        fits_uint32 = 0;
                    if (uv > 0x7fffffffffffffffULL)
                        fits_llong = 0;
                } else {
                    if (v < -2147483648LL || v > 2147483647LL)
                        fits_int = 0;
                    if (v < 0 || v > 4294967295LL)
                        fits_uint32 = 0;
                    if (v < 0)
                        fits_ullong = 0;
                    if (v < 0)
                        enum_has_negative = 1;
                }
            } else if (v < 0) {
                enum_has_negative = 1;
            }
            {
                Sym *s = new_sym(p, name, SYM_ENUM_CONST,
                                 has_under ? ty
                                           : enum_const_type(p, v, uns));
                EnumRec rec;
                if (find_this_scope(p, name))
                    perrf(p, nt, "redefinition of '%s'", name);
                s->enum_val = v;
                attrs_apply_sym(s, &eattrs);
                add_sym(p, s);
                rec.sym = s;
                rec.value = v;
                rec.is_unsigned = uns ? 1 : 0;
                buf_put(&recs, &rec, (int)sizeof(rec));
            }
            value_overflow = has_under && enum_at_max(under, v);
            value = (int64_t)((uint64_t)v + 1);
            if (accept(p, TK_COMMA))
                continue;
            break;
        }
        if (!expect(p, TK_RBRACE, "'}'")) {
            buf_free(&recs);
            return ty;
        }
        if (has_under)
            enum_set_under(ty, under);
        else {
            ty->size = 4;
            ty->align = 4;
            ty->is_complete = 1;
            if (fits_int) {
                /* GCC/Clang ABI: an ordinary enum whose enumerators are all
                 * non-negative has unsigned int as its compatible type (this
                 * is implementation-defined in ISO C, and it decides whether
                 * an enum bit-field sign-extends on load). */
                ty->is_unsigned = (enum_has_negative == 0) ? 1u : 0u;
            } else if (fits_uint32) {
                ty->is_unsigned = 1;
            } else if (fits_llong) {
                /* Widen the whole enum to signed 64-bit. */
                enum_set_under(ty, p->cc->ty_llong);
            } else if (fits_ullong) {
                enum_set_under(ty, p->cc->ty_ullong);
            } else {
                /* Defensive: every 64-bit value is either signed or
                 * unsigned-representable. */
                enum_set_under(ty, p->cc->ty_ullong);
            }
            /* Correct every enumerator that is outside the ordinary int
             * range to the final compatible enum type (in-range constants
             * keep the traditional int type). */
            {
                int off = 0;
                while (off + (int)sizeof(EnumRec) <= recs.len) {
                    EnumRec rec;
                    memcpy(&rec, recs.data + off, sizeof(rec));
                    if (rec.sym &&
                        enum_const_out_of_int(rec.value, rec.is_unsigned))
                        rec.sym->type = ty;
                    off += (int)sizeof(EnumRec);
                }
            }
        }
        ty->enum_defined = 1;
        publish_tag_completion(ty);
        buf_free(&recs);
        return ty;
    }

    if (ty) {
        if (ty->kind != TY_ENUM) {
            perrf(p, kw, "tag '%s' is not an enum", tag);
            return ty;
        }
        if (has_under) {
            if (ty->has_fixed_under) {
                if (!type_compat(ty->enum_under, under))
                    perrf(p, kw, "enum '%s' underlying type does not match "
                                 "its previous declaration",
                          tag ? tag : "");
            } else if (ty->enum_defined) {
                perrf(p, kw, "enum '%s' underlying type does not match its "
                             "previous declaration", tag ? tag : "");
            } else {
                enum_set_under(ty, under);
            }
        }
        return ty;
    }
    if (!tag) {
        perrf(p, kw, "enum requires a tag or a body");
        return p->cc->ty_int;
    }
    ty = (Type *)cc_alloc(p->cc, (int)sizeof(Type));
    ty->kind = TY_ENUM;
    ty->size = 4;
    ty->align = 4;
    ty->is_complete = 1;
    ty->array_len = -1;
    ty->tag_name = tag;
    attrs_apply_type(ty, &attrs);
    if (has_under)
        enum_set_under(ty, under);
    add_tag(p, ty);
    return ty;
}

/* C11 6.7.5: validate one alignment-specifier value.  `_Alignas(0)` has no
 * effect; every other value must be a power of two no greater than 4096. */
static int check_alignas_value(Parser *p, Token *t, int64_t v, int *out)
{
    if (v == 0)
        return 1;
    if (v < 0 || (v & (v - 1)) != 0) {
        perrf(p, t, "_Alignas value must be a power of 2");
        return 0;
    }
    if (v > 4096) {
        perrf(p, t, "_Alignas value must not exceed 4096");
        return 0;
    }
    *out = (int)v;
    return 1;
}

/* C11 6.7.5p2: the requested alignment shall not be less than the natural
 * alignment of the declared object's type. */
static int check_alignas_type(Parser *p, Token *t, Type *ty, int a)
{
    int natural = cc_type_align(ty);

    if (a == 0 || a >= natural)
        return 1;
    perrf(p, t, "_Alignas(%d) is less than the natural alignment %d of the "
               "declared type", a, natural);
    return 0;
}

/* C23 6.7.2.5 `typeof_unqual`: remove the top-level const and _Atomic
 * qualifiers while leaving inner qualifiers intact.  Arrays are preserved
 * (typeof never decays). */
static Type *strip_top_qualifiers(CcState *cc, Type *ty)
{
    Type *t;

    if (!ty || (!ty->is_const && !ty->is_atomic))
        return ty;
    t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    *t = *ty;
    t->is_const = 0;
    t->is_atomic = 0;
    return t;
}

/* C23 6.7.1p9: a `constexpr` object has a const-qualified type.  For arrays
 * the qualifier applies to the element type (C11 6.7.3p9), so `constexpr
 * char s[]` cannot have s[0] assigned. */
static Type *apply_constexpr_qual(CcState *cc, Type *ty)
{
    if (!ty)
        return ty;
    if (ty->kind == TY_ARRAY) {
        Type *t = (Type *)cc_alloc(cc, (int)sizeof(Type));
        *t = *ty;
        t->base = apply_constexpr_qual(cc, ty->base);
        t->is_const = 1;
        return t;
    }
    return cc_type_qual(cc, ty, 1);
}

/* C23 6.7.1p9: `constexpr` names an object, never a function, an _Atomic
 * type or a variably-modified type. */
static void check_constexpr_decl(Parser *p, DeclSpec *ds, Type *ty, Token *t)
{
    if (!ds || !ds->is_constexpr || !ty)
        return;
    if (ty->kind == TY_FUNC)
        perrf(p, t, "constexpr cannot be applied to a function");
    else if (ty->is_atomic)
        perrf(p, t, "constexpr cannot be applied to an _Atomic type");
    else if (type_has_vla(ty))
        perrf(p, t, "constexpr cannot be applied to a variable-length array");
}

static DeclSpec parse_declspec(Parser *p, int allow_storage)
{
    DeclSpec ds;
    unsigned int bits = 0;
    int long_count = 0;

    memset(&ds, 0, sizeof(ds));
    for (;;) {
        Token *t = cur(p);
        const char *s;

        if (at_attr_open(p)) {
            parse_attribute_sequences(p, &ds.attrs);
            ds.saw_any = 1;
            continue;
        }
        if (t->kind != TK_IDENT)
            break;
        s = t->text;

        if (strcmp(s, "typedef") == 0 || strcmp(s, "static") == 0 ||
            strcmp(s, "extern") == 0 || strcmp(s, "auto") == 0 ||
            strcmp(s, "register") == 0 || strcmp(s, "inline") == 0 ||
            strcmp(s, "__inline") == 0 || strcmp(s, "__inline__") == 0 ||
            strcmp(s, "constexpr") == 0) {
            if (!allow_storage && (strcmp(s, "typedef") == 0 ||
                                   strcmp(s, "static") == 0 ||
                                   strcmp(s, "extern") == 0 ||
                                   strcmp(s, "constexpr") == 0))
                perrf(p, t, "storage class is not allowed here");
            if (strcmp(s, "typedef") == 0)
                ds.is_typedef = 1;
            else if (strcmp(s, "static") == 0)
                ds.is_static = 1;
            else if (strcmp(s, "extern") == 0)
                ds.is_extern = 1;
            else if (strcmp(s, "auto") == 0)
                ds.is_auto = 1;
            else if (strcmp(s, "register") == 0)
                ds.is_register = 1;
            else if (strcmp(s, "constexpr") == 0)
                ds.is_constexpr = 1;
            else if (strcmp(s, "inline") == 0 || strcmp(s, "__inline") == 0 ||
                     strcmp(s, "__inline__") == 0)
                ds.is_inline = 1;
            ds.saw_any = 1;
            advance(p);
            continue;
        }

        if (strcmp(s, "_Noreturn") == 0) {
            /* C11 6.7.4 function specifier.  Whether the declared object is
             * really a function is checked once the declarator is known. */
            ds.is_noreturn = 1;
            ds.saw_any = 1;
            advance(p);
            continue;
        }

        if (strcmp(s, "_Thread_local") == 0 ||
            strcmp(s, "thread_local") == 0 ||
            strcmp(s, "__thread") == 0) {
            if (!allow_storage)
                perrf(p, t, "storage class is not allowed here");
            ds.is_thread_local = 1;
            ds.saw_any = 1;
            advance(p);
            continue;
        }

        if (strcmp(s, "_Alignas") == 0 || strcmp(s, "alignas") == 0) {
            /* C11 6.7.5 alignment specifier: `_Alignas(type-name)` or
             * `_Alignas(constant-expression)`.  Multiple specifiers may be
             * combined; the strictest alignment wins. */
            Token *at = t;
            int a = 0;
            advance(p);
            if (!expect(p, TK_LPAREN, "'('"))
                break;
            if (is_declspec_start(p, cur(p))) {
                Type *ty = parse_type_name(p);
                a = cc_type_align(ty);
            } else {
                Node *e = parse_conditional(p);
                int64_t v = 0;
                int uns = 0;
                if (!e || !cc_eval_const(p->cc, e, &v, &uns)) {
                    perrf(p, at, "_Alignas requires a constant expression");
                    v = 1;
                }
                (void)check_alignas_value(p, at, v, &a);
            }
            expect(p, TK_RPAREN, "')'");
            if (a > ds.align_req)
                ds.align_req = a;
            ds.saw_any = 1;
            continue;
        }

        if (strcmp(s, "_Atomic") == 0) {
            /* C11 6.7.2.4: `_Atomic(type-name)` is a type specifier when the
             * keyword is immediately followed by `(`; otherwise `_Atomic` is
             * a type qualifier. */
            Token *atomic_tok = t;
            advance(p);
            if (at(p, TK_LPAREN)) {
                Type *ty;
                if (ds.type || bits || ds.is_atomic)
                    perrf(p, atomic_tok, "_Atomic type specifier cannot be "
                                "combined with other type specifiers");
                advance(p); /* '(' */
                ty = parse_type_name(p);
                expect(p, TK_RPAREN, "')'");
                if (!ty)
                    ty = p->cc->ty_int;
                if (ty->kind == TY_ARRAY)
                    perrf(p, atomic_tok, "_Atomic cannot be applied to an "
                                 "array type");
                else if (ty->kind == TY_FUNC)
                    perrf(p, atomic_tok, "_Atomic cannot be applied to a "
                                 "function type");
                else if (ty->is_atomic)
                    perrf(p, atomic_tok, "_Atomic type is already atomic");
                else if (ty->is_const)
                    perrf(p, atomic_tok, "_Atomic cannot be applied to a "
                                 "const-qualified type");
                ds.type = cc_type_atomic(p->cc, ty);
                ds.saw_any = 1;
                continue;
            }
            ds.is_atomic = 1;
            ds.saw_any = 1;
            continue;
        }

        if (strcmp(s, "typeof") == 0 || strcmp(s, "typeof_unqual") == 0 ||
            strcmp(s, "__typeof__") == 0 || strcmp(s, "__typeof") == 0) {
            /* C23 6.7.2.5: `typeof(type-name)` or `typeof(expression)`.
             * The expression form is parsed for its type only and is never
             * evaluated (it is dropped by the parser).  `typeof` preserves
             * top-level qualifiers and arrays; `typeof_unqual` strips the
             * top-level const/_Atomic qualifiers. */
            int unqual = (strcmp(s, "typeof_unqual") == 0);
            Token *tt = t;
            Type *tty;
            advance(p);
            if (!expect(p, TK_LPAREN, "'('"))
                break;
            if (is_declspec_start(p, cur(p))) {
                tty = parse_type_name(p);
            } else {
                Node *e = parse_expression(p);
                tty = e ? e->type : p->cc->ty_int;
            }
            expect(p, TK_RPAREN, "')'");
            if (!tty)
                tty = p->cc->ty_int;
            if (unqual)
                tty = strip_top_qualifiers(p->cc, tty);
            if (ds.type || bits)
                perrf(p, tt, "typeof specifier cannot be combined with other "
                             "type specifiers");
            ds.type = tty;
            ds.saw_any = 1;
            continue;
        }

        if (strcmp(s, "_BitInt") == 0) {
            /* ISO C23 6.2.5 bit-precise integer type: `_BitInt ( constant-
             * expression )`.  Only an optional `signed`/`unsigned` may
             * accompany it (M10c). */
            Token *bt = t;
            int uns;
            int64_t wv = 0;
            int wu = 0;
            Node *we;

            if (ds.type || long_count || (bits & ~(64u | 128u))) {
                perrf(p, bt, "invalid type specifier combined with _BitInt");
                advance(p);
                if (at(p, TK_LPAREN)) {
                    int depth = 0;
                    do {
                        if (at(p, TK_LPAREN))
                            depth++;
                        else if (at(p, TK_RPAREN))
                            depth--;
                        advance(p);
                    } while (depth > 0 && !at(p, TK_EOF));
                }
                continue;
            }
            if ((bits & 64u) && (bits & 128u))
                perrf(p, bt, "both signed and unsigned specified with _BitInt");
            uns = (bits & 128u) ? 1 : 0;
            bits = 0;
            advance(p); /* _BitInt */
            if (!expect(p, TK_LPAREN, "'('"))
                break;
            we = parse_assignment(p);
            if (!we || !cc_eval_const(p->cc, we, &wv, &wu)) {
                perrf(p, bt, "width of _BitInt must be an integer constant "
                             "expression");
                wv = 32;
            } else if (uns) {
                if (wv < 1 || wv > CC_BITINT_MAXWIDTH) {
                    perrf(p, bt, "unsigned _BitInt width must be between 1 "
                                 "and %d", CC_BITINT_MAXWIDTH);
                    wv = 32;
                }
            } else if (wv < 2 || wv > CC_BITINT_MAXWIDTH) {
                perrf(p, bt, "signed _BitInt width must be between 2 and %d",
                      CC_BITINT_MAXWIDTH);
                wv = 32;
            }
            expect(p, TK_RPAREN, "')'");
            ds.type = cc_type_bitint(p->cc, (int)wv, uns);
            ds.saw_any = 1;
            continue;
        }

        if (strcmp(s, "const") == 0 || strcmp(s, "__const") == 0) {
            ds.is_const = 1;
            ds.saw_any = 1;
            advance(p);
            continue;
        }
        if (strcmp(s, "volatile") == 0 || strcmp(s, "__volatile__") == 0 ||
            strcmp(s, "restrict") == 0 || strcmp(s, "__restrict") == 0 ||
            strcmp(s, "__restrict__") == 0) {
            ds.saw_any = 1;
            advance(p);
            continue;
        }

        if (strcmp(s, "struct") == 0) {
            if (ds.type || bits)
                perrf(p, t, "struct specifier cannot be combined");
            ds.type = parse_struct_union(p, 0);
            if (ds.type && ds.type->kind == TY_STRUCT &&
                !ds.type->tag_name && ds.type->is_complete)
                ds.anon_aggregate = 1;
            ds.saw_any = 1;
            continue;
        }
        if (strcmp(s, "union") == 0) {
            if (ds.type || bits)
                perrf(p, t, "union specifier cannot be combined");
            ds.type = parse_struct_union(p, 1);
            if (ds.type && ds.type->kind == TY_UNION &&
                !ds.type->tag_name && ds.type->is_complete)
                ds.anon_aggregate = 1;
            ds.saw_any = 1;
            continue;
        }
        if (strcmp(s, "enum") == 0) {
            if (ds.type || bits)
                perrf(p, t, "enum specifier cannot be combined");
            ds.type = parse_enum(p);
            ds.saw_any = 1;
            continue;
        }

        if (strcmp(s, "void") == 0) { bits |= 1u; advance(p); ds.saw_any = 1; continue; }
        if (strcmp(s, "_Bool") == 0 || strcmp(s, "bool") == 0) {
            bits |= 2u; advance(p); ds.saw_any = 1; continue;
        }
        if (strcmp(s, "__minicc_nullptr_t") == 0) {
            /* Internal type keyword used by <stddef.h> to spell nullptr_t
             * without depending on C23 host headers (M9a). */
            if (ds.type || bits)
                perrf(p, t, "type specifier cannot be combined");
            ds.type = p->cc->ty_nullptr;
            ds.saw_any = 1;
            advance(p);
            continue;
        }
        if (strcmp(s, "char") == 0) { bits |= 4u; advance(p); ds.saw_any = 1; continue; }
        if (strcmp(s, "short") == 0) { bits |= 8u; advance(p); ds.saw_any = 1; continue; }
        if (strcmp(s, "int") == 0) { bits |= 16u; advance(p); ds.saw_any = 1; continue; }
        if (strcmp(s, "long") == 0) {
            bits |= 32u;
            long_count++;
            advance(p);
            ds.saw_any = 1;
            continue;
        }
        if (strcmp(s, "signed") == 0 || strcmp(s, "__signed__") == 0 ||
            strcmp(s, "__signed") == 0) {
            bits |= 64u; advance(p); ds.saw_any = 1; continue;
        }
        if (strcmp(s, "unsigned") == 0) {
            bits |= 128u; advance(p); ds.saw_any = 1; continue;
        }
        if (strcmp(s, "float") == 0) {
            bits |= 256u; advance(p); ds.saw_any = 1; continue;
        }
        if (strcmp(s, "double") == 0) {
            bits |= 512u; advance(p); ds.saw_any = 1; continue;
        }
        if (strcmp(s, "_Complex") == 0) {
            /* ISO C23 6.7.2: `_Complex` may appear in any order with
             * float / double / long double (M15d). */
            bits |= 1024u;
            advance(p);
            ds.saw_any = 1;
            continue;
        }

        if (!ds.type && !bits) {
            Sym *td = find_typedef(p, s);
            if (td) {
                ds.type = td->type;
                ds.saw_any = 1;
                advance(p);
                continue;
            }
        }

        if (strcmp(s, "__attribute__") == 0 ||
            strcmp(s, "__attribute") == 0) {
            parse_gnu_attribute_clause(p, &ds.attrs);
            ds.saw_any = 1;
            continue;
        }
        break;
    }

    if (!ds.type) {
        Type *base = NULL;
        if (ds.is_auto && !bits) {
            /* C23 6.7.1/6.7.9: `auto` with no explicit type specifier asks
             * for type inference from the initializer.  Leave ds.type NULL
             * and let the declaration parser infer it; qualifiers collected
             * here (const/_Atomic) are applied after inference. */
            ds.is_auto_infer = 1;
            goto declspec_done;
        }
        if (bits & 1024u) {
            /* ISO C23 6.7.2 / 6.2.5: `_Complex` alone means
             * `double _Complex`; `float _Complex` and `double _Complex` (also
             * spelled `long double _Complex`, since long double == double on
             * this x87 target) are the supported combinations. */
            unsigned int other = bits & ~1024u;
            if (other == 0) {
                base = p->cc->ty_cdouble;
            } else if (other == 256u) {
                base = p->cc->ty_cfloat;
            } else if (other == 512u ||
                       other == (512u | 32u)) {
                if (long_count > 1)
                    perrf(p, cur(p), "too many 'long' specifiers");
                base = p->cc->ty_cdouble;
            } else {
                perrf(p, cur(p), "invalid type specifiers combined with '_Complex'");
                base = p->cc->ty_cdouble;
            }
        } else if (bits & 256u) {
            /* float: accepts only the bare `float` keyword (C99 6.7.2). */
            if (bits & ~256u)
                perrf(p, cur(p), "invalid type specifiers combined with 'float'");
            base = p->cc->ty_float;
        } else if (bits & 512u) {
            /* double / long double (long double uses the 53-bit x87 mode). */
            if (long_count > 1)
                perrf(p, cur(p), "too many 'long' specifiers");
            if (bits & ~(512u | 32u))
                perrf(p, cur(p), "invalid type specifiers combined with 'double'");
            base = p->cc->ty_double;
        } else if (bits & 1u) {
            base = p->cc->ty_void;
            if (bits & ~1u)
                perrf(p, cur(p), "void cannot be combined with other type specifiers");
        } else if (bits & 2u) {
            base = p->cc->ty_bool;
        } else if (bits & 4u) {
            if (bits & 128u) {
                base = p->cc->ty_uchar;
            } else if (bits & 64u) {
                /* C11 6.2.5p15: `signed char` is distinct from plain char. */
                Type *sc = (Type *)cc_alloc(p->cc, (int)sizeof(Type));
                *sc = *p->cc->ty_char;
                sc->is_plain_char = 0;
                base = sc;
            } else {
                base = p->cc->ty_char;
            }
        } else if (bits & 8u) {
            base = (bits & 128u) ? p->cc->ty_ushort : p->cc->ty_short;
        } else if (bits & 32u) {
            if (long_count > 2)
                perrf(p, cur(p), "too many 'long' specifiers");
            if (long_count >= 2)
                base = (bits & 128u) ? p->cc->ty_ullong : p->cc->ty_llong;
            else
                base = (bits & 128u) ? p->cc->ty_ulong : p->cc->ty_long;
        } else if (bits & 16u) {
            base = (bits & 128u) ? p->cc->ty_uint : p->cc->ty_int;
        } else if (bits & 128u) {
            base = p->cc->ty_uint;
        } else if (bits & 64u) {
            base = p->cc->ty_int;
        } else {
            if (ds.saw_any)
                perrf(p, cur(p), "expected a type specifier");
            base = p->cc->ty_int;
        }
        if ((bits & 4u) && (bits & (8u | 16u | 32u)))
            perrf(p, cur(p), "invalid combination of type specifiers");
        if ((bits & 8u) && (bits & (4u | 32u)))
            perrf(p, cur(p), "invalid combination of type specifiers");
        if ((bits & 32u) && (bits & (4u | 8u)))
            perrf(p, cur(p), "invalid combination of type specifiers");
        if ((bits & 2u) && (bits & ~2u))
            perrf(p, cur(p), "invalid combination of type specifiers");
        if ((bits & 64u) && (bits & 128u))
            perrf(p, cur(p), "both signed and unsigned specified");
        ds.type = base;
    } else if (bits) {
        if (ds.type && ds.type->kind == TY_BITINT)
            perrf(p, cur(p), "invalid type specifier combined with _BitInt");
        else
            perrf(p, cur(p), "type specifier cannot be combined with a tag type");
    }

declspec_done:
    /* C23 6.7.1p9: `constexpr` is a storage-class specifier that may only be
     * combined with static, auto or register. */
    if (ds.is_constexpr) {
        if (ds.is_extern)
            perrf(p, cur(p), "constexpr cannot be combined with extern");
        if (ds.is_typedef)
            perrf(p, cur(p), "constexpr cannot be combined with typedef");
        if (ds.is_thread_local)
            perrf(p, cur(p),
                  "constexpr cannot be combined with _Thread_local");
    }
    if (ds.is_const)
        ds.type = cc_type_qual(p->cc, ds.type, 1);
    if (ds.is_atomic) {
        if (ds.type && ds.type->kind == TY_ARRAY)
            perrf(p, cur(p), "_Atomic qualifier cannot be applied to an "
                              "array type");
        else if (ds.type && ds.type->kind == TY_FUNC)
            perrf(p, cur(p), "_Atomic qualifier cannot be applied to a "
                              "function type");
        else
            ds.type = cc_type_atomic(p->cc, ds.type);
    }
    /* `constexpr` adds a top-level const *after* the declarator is applied
     * (C23 6.7.1p9), so `constexpr int *p` is `int * const`, not
     * `const int *`.  That happens in the declaration parsers. */
    if (ds.is_typedef && (ds.is_static || ds.is_extern))
        perrf(p, cur(p), "typedef cannot be combined with static/extern");
    if (ds.is_thread_local && ds.is_typedef)
        perrf(p, cur(p), "_Thread_local cannot be combined with typedef");
    if (ds.is_thread_local && ds.is_auto)
        perrf(p, cur(p), "_Thread_local cannot be combined with auto");
    if (ds.is_thread_local && ds.is_register)
        perrf(p, cur(p), "_Thread_local cannot be combined with register");
    /* M17a: `__attribute__((aligned(N)))` is recorded separately from
     * `_Alignas` so a GNU attribute on a parameter/typedef is harmless. */
    if (ds.attrs.aligned > ds.gnu_align)
        ds.gnu_align = ds.attrs.aligned;
    return ds;
}

static Type *parse_type_name(Parser *p)
{
    DeclSpec ds = parse_declspec(p, 0);
    Decl *d = parse_declarator(p, 1);
    Type *ty = apply_decl(p, ds.type, d);
    skip_attributes(p);
    /* `sizeof(int[n])` and casts to a VLA type need hidden size slots. */
    vla_assign_slots(p, ty);
    return ty;
}

/* ------------------------------------------------------------------ */
/* Constant expressions                                                */
/* ------------------------------------------------------------------ */

static int64_t cast_int_value(int64_t v, Type *ty, int *uns)
{
    if (!ty) {
        *uns = 0;
        return v;
    }
    if (ty->kind == TY_PTR) {
        *uns = 1;
        return v;
    }
    if (ty->kind == TY_BOOL) {
        *uns = 0;
        return v != 0;
    }
    if (ty->kind == TY_ENUM && ty->enum_under &&
        ty->enum_under->kind == TY_BOOL) {
        *uns = 0;
        return v != 0;
    }
    if (!cc_is_integer(ty)) {
        *uns = 0;
        return v;
    }
    *uns = ty->is_unsigned ? 1 : 0;
    if (ty->kind == TY_BITINT) {
        int w = ty->bitint_width;
        uint64_t mask;
        if (w <= 0)
            return v;
        if (w >= 64)
            return v;
        mask = ((uint64_t)1 << w) - 1;
        v = (int64_t)((uint64_t)v & mask);
        if (!ty->is_unsigned && w > 1 && (v & ((int64_t)1 << (w - 1))))
            v |= (int64_t)~mask;
        return v;
    }
    switch (ty->size) {
    case 1:
        return ty->is_unsigned ? (int64_t)(uint8_t)v : (int64_t)(int8_t)v;
    case 2:
        return ty->is_unsigned ? (int64_t)(uint16_t)v : (int64_t)(int16_t)v;
    case 8:
        /* 64-bit values keep their full bit pattern. */
        return v;
    default:
        return ty->is_unsigned ? (int64_t)(uint32_t)v : (int64_t)(int32_t)v;
    }
}

/* Truncate a double toward zero into int64_t without relying on compiler-rt
 * helpers such as __fixdfdi (not exported by c/minicc/rt). */
static int64_t fp_trunc_i64(double v)
{
    double t;
    uint32_t hi;
    uint64_t lo;
    uint64_t r;
    int neg = 0;

    if (v != v)                 /* NaN folds to zero */
        return 0;
    if (v < 0.0) {
        neg = 1;
        t = -v;
    } else {
        t = v;
    }
    if (t >= 9223372036854775808.0)
        return neg ? (-9223372036854775807LL - 1) : 9223372036854775807LL;
    hi = (uint32_t)(int32_t)(t / 4294967296.0);
    t = t - (double)hi * 4294967296.0;
    if (t >= 2147483648.0)
        lo = (uint64_t)0x80000000u + (uint64_t)(uint32_t)(int32_t)(t - 2147483648.0);
    else
        lo = (uint64_t)(uint32_t)(int32_t)t;
    r = ((uint64_t)hi << 32) | lo;
    if (neg)
        r = (uint64_t)0 - r;
    return (int64_t)r;
}

/* Floating-point -> integer constant conversion.  _Bool is special: the
 * result is 1 for any non-zero value (C99 6.3.1.2). */
static int64_t fp_cast_int(double v, Type *ty, int *uns)
{
    if (ty && ty->kind == TY_BOOL) {
        *uns = 0;
        return (v != 0.0) ? 1 : 0;
    }
    return cast_int_value(fp_trunc_i64(v), ty, uns);
}

/* Compile-time floating-point folding for global/static initializers. */
int cc_eval_const_fp(CcState *cc, Node *n, double *out)
{
    double a;
    double b;
    int64_t iv;
    int uns;

    if (!n || !out)
        return 0;

    /* ISO C23 `_Complex` constant folding (M15d). */
    if (n->kind == ND_UN && (n->op == OP_REAL || n->op == OP_IMAG)) {
        double cre;
        double cim;
        if (!cc_eval_const_complex(cc, n->lhs, &cre, &cim))
            return 0;
        *out = (n->op == OP_REAL) ? cre : cim;
        return 1;
    }
    if (n->kind == ND_COMPLEX) {
        double cre;
        double cim;
        if (!cc_eval_const_complex(cc, n, &cre, &cim))
            return 0;
        *out = cre;
        return 1;
    }
    if (n->kind == ND_CAST && n->cast_ty && !cc_is_complex(n->cast_ty) &&
        n->lhs && n->lhs->type && cc_is_complex(n->lhs->type)) {
        double cre;
        double cim;
        if (!cc_eval_const_complex(cc, n->lhs, &cre, &cim))
            return 0;
        if (n->cast_ty->kind == TY_FLOAT)
            cre = (double)(float)cre;
        *out = cre;
        return 1;
    }

    switch (n->kind) {
    case ND_FNUM:
        *out = n->fval;
        return 1;
    case ND_NUM:
        *out = n->is_unsigned ? (double)n->uval : (double)n->ival;
        return 1;
    case ND_VAR:
    case ND_MEMBER:
    case ND_INDEX:
        /* C23 constexpr scalar / aggregate subobject (M10b). */
        return cc_ce_eval_fp(cc, n, out);
    case ND_CAST:
        if (n->cast_ty && cc_is_float(n->cast_ty)) {
            if (!cc_eval_const_fp(cc, n->lhs, &a))
                return 0;
            *out = (n->cast_ty->kind == TY_FLOAT) ? (double)(float)a : a;
            return 1;
        }
        if (!cc_eval_const_fp(cc, n->lhs, &a)) {
            if (!cc_eval_const(cc, n->lhs, &iv, &uns))
                return 0;
            a = uns ? (double)(uint64_t)iv : (double)iv;
        }
        iv = fp_cast_int(a, n->cast_ty, &uns);
        *out = uns ? (double)(uint64_t)iv : (double)iv;
        return 1;
    case ND_UN:
        if (n->type && !cc_is_float(n->type) &&
            cc_eval_const(cc, n, &iv, &uns)) {
            *out = uns ? (double)(uint64_t)iv : (double)iv;
            return 1;
        }
        if (!cc_eval_const_fp(cc, n->lhs, &a))
            return 0;
        switch (n->op) {
        case OP_NEG: *out = -a; return 1;
        case OP_POS: *out = a; return 1;
        default: return 0;
        }
    case ND_BIN:
        /* C23 constexpr floating-point comparisons and logical operators
         * (M10b); the integer evaluator handles the same nodes. */
        if (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
            n->op == OP_LE || n->op == OP_GT || n->op == OP_GE ||
            n->op == OP_LAND || n->op == OP_LOR)
            return cc_ce_eval_fp(cc, n, out);
        if (n->type && !cc_is_float(n->type) &&
            cc_eval_const(cc, n, &iv, &uns)) {
            *out = uns ? (double)(uint64_t)iv : (double)iv;
            return 1;
        }
        if (n->op != OP_ADD && n->op != OP_SUB && n->op != OP_MUL &&
            n->op != OP_DIV)
            return 0;
        if (!cc_eval_const_fp(cc, n->lhs, &a))
            return 0;
        if (!cc_eval_const_fp(cc, n->rhs, &b))
            return 0;
        switch (n->op) {
        case OP_ADD: *out = a + b; break;
        case OP_SUB: *out = a - b; break;
        case OP_MUL: *out = a * b; break;
        default: *out = a / b; break;
        }
        if (n->type && n->type->kind == TY_FLOAT)
            *out = (double)(float)*out;
        return 1;
    default:
        return 0;
    }
}

/* On i386, `unsigned int` / `unsigned long` arithmetic wraps modulo 2^32,
 * never 2^64.  The evaluator does all arithmetic in uint64_t, so a result
 * whose (promoted) type is a 32-bit unsigned integer must be truncated
 * back to 32 bits; otherwise `0u - 1u` would yield 0xFFFFFFFFFFFFFFFFULL
 * instead of 0xFFFFFFFFu, corrupting _Static_assert, enum values and
 * static initialisers.  Wide _BitInt types keep their full width and are
 * handled separately by cast_int_value(). */
static int64_t cval_trunc_type(int64_t v, Type *ty)
{
    if (ty && ty->kind != TY_BITINT && ty->size == 4 && ty->is_unsigned)
        return (int64_t)((uint64_t)v & 0xFFFFFFFFULL);
    return v;
}

int cc_eval_const(CcState *cc, Node *n, int64_t *out, int *is_unsigned)
{
    int64_t a;
    int64_t b;
    int ua;
    int ub;
    int uns;

    if (!n)
        return 0;

    switch (n->kind) {
    case ND_NUM:
        *out = n->ival;
        *is_unsigned = n->is_unsigned ? 1 : 0;
        return 1;
    case ND_VAR:
        if (n->sym && n->sym->kind == SYM_ENUM_CONST) {
            *out = (int64_t)n->sym->enum_val;
            *is_unsigned = (n->sym->type && n->sym->type->kind == TY_ENUM)
                               ? (n->sym->type->is_unsigned ? 1 : 0) : 0;
            return 1;
        }
        /* C23 constexpr scalar (M10b). */
        if (n->sym && n->sym->is_constexpr)
            return cc_ce_eval_int(cc, n, out, is_unsigned);
        return 0;
    case ND_MEMBER:
    case ND_INDEX:
        /* C23 constexpr aggregate subobject chain (M10b). */
        return cc_ce_eval_int(cc, n, out, is_unsigned);
    case ND_COMPOUND:
        /* ISO C23 6.5.3.6 `(constexpr T){...}` read as a constant (M15a). */
        if (n->sym && n->sym->is_constexpr)
            return cc_ce_eval_int(cc, n, out, is_unsigned);
        return 0;
    case ND_CAST: {
        double dv;
        if (n->cast_ty && cc_is_complex(n->cast_ty))
            return 0;           /* complex result: use cc_eval_const_complex */
        if (n->lhs && n->lhs->type && cc_is_complex(n->lhs->type)) {
            double cre;
            double cim;
            if (!cc_eval_const_complex(cc, n->lhs, &cre, &cim))
                return 0;
            *out = fp_cast_int(cre, n->cast_ty, &uns);
            *is_unsigned = uns;
            return 1;
        }
        if (n->cast_ty && cc_is_float(n->cast_ty))
            return 0;           /* floating result: use cc_eval_const_fp */
        if (n->lhs && (n->lhs->kind == ND_FNUM ||
                       (n->lhs->type && cc_is_float(n->lhs->type)))) {
            /* Constant cast from a floating-point expression, e.g. (int)3.7. */
            if (!cc_eval_const_fp(cc, n->lhs, &dv))
                return 0;
            *out = fp_cast_int(dv, n->cast_ty, &uns);
            *is_unsigned = uns;
            return 1;
        }
        if (!cc_eval_const(cc, n->lhs, &a, &ua))
            return 0;
        *out = cast_int_value(a, n->cast_ty, &uns);
        *out = cval_trunc_type(*out, n->cast_ty);
        *is_unsigned = uns;
        return 1;
    }
    case ND_UN:
        if (n->op == OP_REAL || n->op == OP_IMAG) {
            double cre;
            double cim;
            double cv;
            if (n->type && cc_is_float(n->type))
                return 0;       /* floating result: use cc_eval_const_fp */
            if (!cc_eval_const_complex(cc, n->lhs, &cre, &cim))
                return 0;
            cv = (n->op == OP_REAL) ? cre : cim;
            *out = fp_cast_int(cv, n->type, &uns);
            *is_unsigned = uns;
            return 1;
        }
        if (!cc_eval_const(cc, n->lhs, &a, &ua))
            return 0;
        *is_unsigned = ua;
        switch (n->op) {
        case OP_NEG:
            *out = (int64_t)(0u - (uint64_t)a);
            break;
        case OP_POS: *out = a; break;
        case OP_BITNOT: *out = ~a; break;
        case OP_NOT: *out = !a; *is_unsigned = 0; break;
        default: return 0;
        }
        if (n->type && n->type->kind == TY_BITINT)
            *out = cast_int_value(*out, n->type, is_unsigned);
        else
            *out = cval_trunc_type(*out, n->type);
        return 1;
    case ND_BIN: {
        int width = (n->type && n->type->size == 8) ? 64 : 32;
        int mask = width - 1;

        /* ISO C23 `_Complex` equality, != and logical operators (M15d). */
        if ((n->op == OP_EQ || n->op == OP_NE ||
             n->op == OP_LAND || n->op == OP_LOR) &&
            n->lhs && n->rhs &&
            ((n->lhs->type && cc_is_complex(n->lhs->type)) ||
             (n->rhs->type && cc_is_complex(n->rhs->type)))) {
            double ar;
            double ai;
            double br;
            double bi;
            if (!cc_eval_const_complex(cc, n->lhs, &ar, &ai) ||
                !cc_eval_const_complex(cc, n->rhs, &br, &bi))
                return 0;
            if (n->op == OP_EQ || n->op == OP_NE) {
                int eq = (ar == br && ai == bi);
                *out = (n->op == OP_EQ) ? eq : !eq;
            } else if (n->op == OP_LAND) {
                *out = ((ar != 0.0 || ai != 0.0) &&
                        (br != 0.0 || bi != 0.0));
            } else {
                *out = ((ar != 0.0 || ai != 0.0) ||
                        (br != 0.0 || bi != 0.0));
            }
            *is_unsigned = 0;
            return 1;
        }

        if (n->type && n->type->kind == TY_BITINT &&
            n->type->bitint_width <= 64) {
            width = n->type->bitint_width;
            mask = width - 1;
        }

        /* C23 constexpr floating-point comparisons (M10b).  A comparison of
         * two constant floating expressions has an integer result, so it is
         * handled here rather than in cc_eval_const_fp. */
        if ((n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
             n->op == OP_LE || n->op == OP_GT || n->op == OP_GE) &&
            n->lhs && n->rhs &&
            ((n->lhs->type && cc_is_float(n->lhs->type)) ||
             (n->rhs->type && cc_is_float(n->rhs->type)))) {
            double fa;
            double fb;
            if (cc_eval_const_fp(cc, n->lhs, &fa) &&
                cc_eval_const_fp(cc, n->rhs, &fb)) {
                switch (n->op) {
                case OP_EQ: *out = (fa == fb); break;
                case OP_NE: *out = (fa != fb); break;
                case OP_LT: *out = (fa < fb); break;
                case OP_LE: *out = (fa <= fb); break;
                case OP_GT: *out = (fa > fb); break;
                default:    *out = (fa >= fb); break;
                }
                *is_unsigned = 0;
                return 1;
            }
        }
        if ((n->op == OP_LAND || n->op == OP_LOR) &&
            n->lhs && n->rhs &&
            ((n->lhs->type && cc_is_float(n->lhs->type)) ||
             (n->rhs->type && cc_is_float(n->rhs->type)))) {
            double fa;
            double fb;
            if (cc_eval_const_fp(cc, n->lhs, &fa) &&
                cc_eval_const_fp(cc, n->rhs, &fb)) {
                *out = (n->op == OP_LAND) ? (fa != 0.0 && fb != 0.0)
                                          : (fa != 0.0 || fb != 0.0);
                *is_unsigned = 0;
                return 1;
            }
        }

        if (!cc_eval_const(cc, n->lhs, &a, &ua))
            return 0;
        if (n->op == OP_LAND) {
            if (!a) {
                *out = 0;
                *is_unsigned = 0;
                return 1;
            }
            if (!cc_eval_const(cc, n->rhs, &b, &ub))
                return 0;
            *out = (b != 0);
            *is_unsigned = 0;
            return 1;
        }
        if (n->op == OP_LOR) {
            if (a) {
                *out = 1;
                *is_unsigned = 0;
                return 1;
            }
            if (!cc_eval_const(cc, n->rhs, &b, &ub))
                return 0;
            *out = (b != 0);
            *is_unsigned = 0;
            return 1;
        }
        if (!cc_eval_const(cc, n->rhs, &b, &ub))
            return 0;
        if (n->lhs && n->rhs && cc_is_integer(n->lhs->type) &&
            cc_is_integer(n->rhs->type))
            uns = usual_arith(cc, n->lhs->type, n->rhs->type)->is_unsigned;
        else
            uns = (ua || ub);
        switch (n->op) {
        case OP_ADD: *out = (int64_t)((uint64_t)a + (uint64_t)b); break;
        case OP_SUB: *out = (int64_t)((uint64_t)a - (uint64_t)b); break;
        case OP_MUL: *out = (int64_t)((uint64_t)a * (uint64_t)b); break;
        case OP_DIV:
            if (b == 0) {
                if ((n->lhs && n->lhs->type && cc_is_float(n->lhs->type)) ||
                    (n->rhs && n->rhs->type && cc_is_float(n->rhs->type)))
                    return 0;   /* IEEE-754: x/0 is +/-Inf, not an error */
                cc_error(cc, n->file, n->line, n->col, "division by zero");
                return 0;
            }
            if (!uns && a == (int64_t)((uint64_t)1 << 63) && b == -1) {
                /* INT64_MIN / -1 overflows int64_t.  Wrap to INT64_MIN
                 * instead of trapping with a hardware SIGFPE. */
                *out = a;
                break;
            }
            *out = uns ? (int64_t)((uint64_t)a / (uint64_t)b) : a / b;
            break;
        case OP_MOD:
            if (b == 0) {
                if ((n->lhs && n->lhs->type && cc_is_float(n->lhs->type)) ||
                    (n->rhs && n->rhs->type && cc_is_float(n->rhs->type)))
                    return 0;   /* IEEE-754 remainder with 0 is not fatal */
                cc_error(cc, n->file, n->line, n->col, "division by zero");
                return 0;
            }
            if (!uns && a == (int64_t)((uint64_t)1 << 63) && b == -1) {
                /* INT64_MIN % -1 is 0 mathematically but traps in hardware
                 * (SIGFPE); compute it without performing the division. */
                *out = 0;
                break;
            }
            *out = uns ? (int64_t)((uint64_t)a % (uint64_t)b) : a % b;
            break;
        case OP_AND: *out = a & b; break;
        case OP_OR: *out = a | b; break;
        case OP_XOR: *out = a ^ b; break;
        case OP_SHL:
            *out = (int64_t)((uint64_t)a << ((uint64_t)b & (uint64_t)mask));
            uns = n->type ? (n->type->is_unsigned ? 1 : 0) : ua;
            break;
        case OP_SHR:
            uns = n->type ? (n->type->is_unsigned ? 1 : 0) : ua;
            *out = uns
                       ? (int64_t)((uint64_t)a >> ((uint64_t)b & (uint64_t)mask))
                       : (int64_t)(a >> ((uint64_t)b & (uint64_t)mask));
            break;
        case OP_EQ: *out = (a == b); uns = 0; break;
        case OP_NE: *out = (a != b); uns = 0; break;
        case OP_LT:
            *out = uns ? ((uint64_t)a < (uint64_t)b) : (a < b);
            uns = 0;
            break;
        case OP_LE:
            *out = uns ? ((uint64_t)a <= (uint64_t)b) : (a <= b);
            uns = 0;
            break;
        case OP_GT:
            *out = uns ? ((uint64_t)a > (uint64_t)b) : (a > b);
            uns = 0;
            break;
        case OP_GE:
            *out = uns ? ((uint64_t)a >= (uint64_t)b) : (a >= b);
            uns = 0;
            break;
        default: return 0;
        }
        if (n->type && n->type->kind == TY_BITINT)
            *out = cast_int_value(*out, n->type, &uns);
        else
            *out = cval_trunc_type(*out, n->type);
        *is_unsigned = uns;
        return 1;
    }
    case ND_COND: {
        int64_t c;
        int uc;
        if (n->cond && n->cond->type && cc_is_complex(n->cond->type)) {
            double cre;
            double cim;
            if (!cc_eval_const_complex(cc, n->cond, &cre, &cim))
                return 0;
            c = (cre != 0.0 || cim != 0.0);
            uc = 0;
        } else if (!cc_eval_const(cc, n->cond, &c, &uc)) {
            return 0;
        }
        if (c)
            return cc_eval_const(cc, n->then, out, is_unsigned);
        return cc_eval_const(cc, n->els, out, is_unsigned);
    }
    case ND_COMMA:
        return cc_eval_const(cc, n->rhs, out, is_unsigned);
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Expression construction                                             */
/* ------------------------------------------------------------------ */

static Node *new_node(Parser *p, NodeKind kind, Token *t)
{
    Node *n = (Node *)cc_alloc(p->cc, (int)sizeof(Node));
    n->kind = kind;
    n->file = t ? t->file : NULL;
    n->line = t ? t->line : 0;
    n->col = t ? t->col : 0;
    n->scale = 1;
    return n;
}

static Node *new_num(Parser *p, int64_t v, int is_unsigned, Token *t)
{
    Node *n = new_node(p, ND_NUM, t);
    n->ival = v;
    n->uval = (uint64_t)v;
    n->is_unsigned = is_unsigned;
    n->type = is_unsigned ? p->cc->ty_uint : p->cc->ty_int;
    return n;
}

static Node *new_num_ll(Parser *p, int64_t v, int is_unsigned, Token *t)
{
    Node *n = new_node(p, ND_NUM, t);
    n->ival = v;
    n->uval = (uint64_t)v;
    n->is_unsigned = is_unsigned;
    n->type = is_unsigned ? p->cc->ty_ullong : p->cc->ty_llong;
    return n;
}

static Node *new_var(Parser *p, Sym *s, Token *t)
{
    Node *n = new_node(p, ND_VAR, t);
    n->sym = s;
    n->type = s->type;
    return n;
}

/* ------------------------------------------------------------------ */
/* ISO C23 `_BitInt(N)` frame temporaries (M10c)                       */
/* ------------------------------------------------------------------ */

/* Allocate (once) a wide-result temporary for `n`. */
static void bi_alloc_wide(Parser *p, Node *n)
{
    if (!p->func || !n || !n->type)
        return;
    if (cc_bitint_wide(n->type) && n->bi_off == 0)
        n->bi_off = alloc_temp(p, n->type->size, n->type->align);
}

/* Allocate (once) the result temporary for a complex-valued `n` (M15d). */
static void cx_alloc_result(Parser *p, Node *n)
{
    if (!p->func || !n || !n->type)
        return;
    if (cc_is_complex(n->type) && n->cx_off == 0)
        n->cx_off = alloc_temp(p, n->type->size, n->type->align);
}

/* Build an explicit conversion node; wide targets get a frame temporary. */
static Node *make_cast_node(Parser *p, Node *e, Type *ty, Token *tok)
{
    Node *n = new_node(p, ND_CAST, tok);

    n->lhs = e;
    n->cast_ty = ty;
    n->type = ty;
    if (cc_bitint_wide(ty) && p->func)
        n->bi_off = alloc_temp(p, ty->size, ty->align);
    if (cc_is_complex(ty))
        cx_alloc_result(p, n);
    return n;
}

/* Reserve the temporaries a bit-precise binary expression needs.  Wide
 * operands are converted into frame slots so the runtime helpers can read
 * them; comparisons of any bit-precise operand convert both sides to the
 * C23 usual arithmetic type first. */
static void bi_prepare_bin(Parser *p, Node *n, Token *tok)
{
    Type *lt;
    Type *rt;
    int is_cmp;

    if (!p->func || !n)
        return;
    lt = strip_atomic(p->cc, n->lhs ? n->lhs->type : NULL);
    rt = strip_atomic(p->cc, n->rhs ? n->rhs->type : NULL);
    is_cmp = (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
              n->op == OP_LE || n->op == OP_GT || n->op == OP_GE);
    if (is_cmp && lt && rt && cc_is_integer(lt) && cc_is_integer(rt) &&
        (lt->kind == TY_BITINT || rt->kind == TY_BITINT)) {
        /* `make_bin_raw` already stored the ISO C23 common type. */
        Type *common = n->cast_ty ? n->cast_ty : usual_arith(p->cc, lt, rt);
        if (common) {
            n->cast_ty = common;
            n->lhs = make_cast_node(p, n->lhs, common, tok);
            n->rhs = make_cast_node(p, n->rhs, common, tok);
        }
    }
    if (cc_bitint_wide(n->type)) {
        bi_alloc_wide(p, n);
        n->bi_tmp1 = alloc_temp(p, n->type->size, n->type->align);
        if (n->op != OP_SHL && n->op != OP_SHR)
            n->bi_tmp2 = alloc_temp(p, n->type->size, n->type->align);
    }
}

/* Reserve the frame temporaries a complex binary expression needs (M15d).
 * Both operands are converted into `cx_tmp1` / `cx_tmp2` in the result's
 * complex type; the result goes to `cx_off` (except for comparisons, whose
 * result is a plain int). */
static void cx_prepare_bin(Parser *p, Node *n, Token *tok)
{
    Type *lt;
    Type *rt;
    int is_cmp;

    (void)tok;
    if (!p->func || !n)
        return;
    lt = strip_atomic(p->cc, n->lhs ? n->lhs->type : NULL);
    rt = strip_atomic(p->cc, n->rhs ? n->rhs->type : NULL);
    is_cmp = (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
              n->op == OP_LE || n->op == OP_GT || n->op == OP_GE);
    if (!cc_is_complex(lt) && !cc_is_complex(rt))
        return;
    if (is_cmp) {
        /* `make_bin_raw` already stored the ISO C23 common type. */
        Type *common = n->cast_ty ? n->cast_ty : usual_arith(p->cc, lt, rt);
        if (common && cc_is_complex(common)) {
            n->cast_ty = common;
            n->cx_tmp1 = alloc_temp(p, common->size, common->align);
            n->cx_tmp2 = alloc_temp(p, common->size, common->align);
        }
        return;
    }
    if (cc_is_complex(n->type)) {
        cx_alloc_result(p, n);
        n->cx_tmp1 = alloc_temp(p, n->type->size, n->type->align);
        n->cx_tmp2 = alloc_temp(p, n->type->size, n->type->align);
    }
}

static Node *make_bin_raw(Parser *p, Op op, Node *l, Node *r, Token *tok)
{
    Type *lt = strip_atomic(p->cc, cc_decay(p->cc, l->type));
    Type *rt = strip_atomic(p->cc, cc_decay(p->cc, r->type));
    Node *n = new_node(p, ND_BIN, tok);

    n->op = op;
    n->lhs = l;
    n->rhs = r;

    switch (op) {
    case OP_ADD:
        if (lt->kind == TY_PTR && cc_is_integer(rt)) {
            if (!lt->base || lt->base->kind == TY_VOID) {
                perrf(p, tok, "pointer arithmetic on void pointer");
                n->type = lt;
                return n;
            }
            n->type = lt;
            n->scale = lt->base->size;
            if (lt->base->is_vla)
                n->scale_off = lt->base->vla_size_off;
            return n;
        }
        if (lt->kind != TY_PTR && rt->kind == TY_PTR && cc_is_integer(lt)) {
            if (!rt->base || rt->base->kind == TY_VOID) {
                perrf(p, tok, "pointer arithmetic on void pointer");
                n->type = rt;
                return n;
            }
            n->lhs = r;
            n->rhs = l;
            n->type = rt;
            n->scale = rt->base->size;
            if (rt->base->is_vla)
                n->scale_off = rt->base->vla_size_off;
            return n;
        }
        if (!cc_is_arith(lt) || !cc_is_arith(rt)) {
            perrf(p, tok, "invalid operands to binary + (non-arithmetic types)");
            n->type = p->cc->ty_int;
            return n;
        }
        n->type = usual_arith(p->cc, lt, rt);
        return n;
    case OP_SUB:
        if (lt->kind == TY_PTR && cc_is_integer(rt)) {
            if (!lt->base || lt->base->kind == TY_VOID) {
                perrf(p, tok, "pointer arithmetic on void pointer");
                n->type = lt;
                return n;
            }
            n->type = lt;
            n->scale = lt->base->size;
            if (lt->base->is_vla)
                n->scale_off = lt->base->vla_size_off;
            return n;
        }
        if (lt->kind == TY_PTR && rt->kind == TY_PTR) {
            if (!ptr_compat(lt, rt) && !ptr_sign_warn(p, tok, lt, rt))
                perrf(p, tok, "incompatible pointer types in subtraction");
            n->type = p->cc->ty_long;
            n->scale = (lt->base && lt->base->size) ? lt->base->size : 1;
            if (lt->base && lt->base->is_vla)
                n->scale_off = lt->base->vla_size_off;
            return n;
        }
        if (!cc_is_arith(lt) || !cc_is_arith(rt)) {
            perrf(p, tok, "invalid operands to binary - (non-arithmetic types)");
            n->type = p->cc->ty_int;
            return n;
        }
        n->type = usual_arith(p->cc, lt, rt);
        return n;
    case OP_MUL:
    case OP_DIV:
    case OP_MOD:
        if (op == OP_MOD && (cc_is_float(lt) || cc_is_float(rt) ||
                             cc_is_complex(lt) || cc_is_complex(rt))) {
            perrf(p, tok, "operator %% requires integer operands, not floating-point");
            n->type = p->cc->ty_int;
            return n;
        }
        if (!cc_is_arith(lt) || !cc_is_arith(rt)) {
            perrf(p, tok, "invalid operands to arithmetic operator");
            n->type = p->cc->ty_int;
            return n;
        }
        /* Never diagnose division by zero while building the expression:
         * the divisor may be floating point (`1.0 / 0` is +Inf), a wide
         * _BitInt whose low 64 bits are zero while higher limbs are not
         * (`(unsigned _BitInt(128))1 << 64`), or inside an unevaluated
         * branch (`0 ? 1/0 : 42`, `sizeof(1/0)`).  Constant evaluation
         * diagnoses an active integer division by zero instead. */
        n->type = usual_arith(p->cc, lt, rt);
        return n;
    case OP_SHL:
    case OP_SHR:
        if (!cc_is_integer(lt) || !cc_is_integer(rt)) {
            perrf(p, tok, "shift operator requires integer operands, not floating-point");
            n->type = p->cc->ty_int;
            return n;
        }
        n->type = promote_int(p->cc, lt);
        return n;
    case OP_AND:
    case OP_OR:
    case OP_XOR:
        if (!cc_is_integer(lt) || !cc_is_integer(rt)) {
            perrf(p, tok, "bitwise operator requires integer operands, not floating-point");
            n->type = p->cc->ty_int;
            return n;
        }
        n->type = usual_arith(p->cc, lt, rt);
        return n;
    case OP_EQ:
    case OP_NE:
    case OP_LT:
    case OP_LE:
    case OP_GT:
    case OP_GE: {
        int lp = lt->kind == TY_PTR;
        int rp = rt->kind == TY_PTR;
        int ln = lt->kind == TY_NULLPTR;
        int rn = rt->kind == TY_NULLPTR;

        if (lp || rp || ln || rn) {
            if (cc_is_float(lt) || cc_is_float(rt)) {
                perrf(p, tok, "comparison between pointer and floating-point value");
            } else if (ln && rn) {
                /* `nullptr == nullptr` / `!=` are fine; ordering nullptrs is
                 * not a meaningful pointer comparison. */
                if (op != OP_EQ && op != OP_NE)
                    perrf(p, tok, "invalid operands to comparison");
            } else if (ln) {
                if (!(rp || (cc_is_integer(rt) && is_null_const(r))))
                    perrf(p, tok, "comparison between 'nullptr' and a "
                                  "non-pointer value");
            } else if (rn) {
                if (!(lp || (cc_is_integer(lt) && is_null_const(l))))
                    perrf(p, tok, "comparison between 'nullptr' and a "
                                  "non-pointer value");
            } else if (lp && rp) {
                if (!ptr_compat(lt, rt) && !ptr_sign_warn(p, tok, lt, rt))
                    perrf(p, tok, "comparison of incompatible pointer types");
            } else if (lp) {
                if (!is_null_const(r))
                    perrf(p, tok, "comparison between pointer and integer");
            } else {
                if (!is_null_const(l))
                    perrf(p, tok, "comparison between pointer and integer");
            }
            /* Single source of truth: pointer-ish comparisons carry the
             * pointer type (both operands of a pointer comparison have the
             * same representation); a pure `nullptr`/`nullptr` comparison
             * falls back to `unsigned long` so the backend still sees a
             * pointer-sized operation type. */
            n->cast_ty = lp ? lt : (rp ? rt : p->cc->ty_ulong);
        } else if (!cc_is_arith(lt) || !cc_is_arith(rt)) {
            perrf(p, tok, "invalid operands to comparison");
            n->cast_ty = p->cc->ty_int;
        } else {
            /* ISO C23 6.3.1.8: every arithmetic comparison uses the usual
             * arithmetic type of its (decayed, atomic-stripped) operands,
             * including enums, bit-fields, `_BitInt`, float and `_Complex`. */
            n->cast_ty = usual_arith(p->cc, lt, rt);
        }
        if ((cc_is_complex(lt) || cc_is_complex(rt)) &&
            op != OP_EQ && op != OP_NE) {
            perrf(p, tok, "complex values may only be compared with == and !=");
        }
        n->type = p->cc->ty_int;
        return n;
    }
    case OP_LAND:
    case OP_LOR:
        if (!cc_is_scalar(lt) || !cc_is_scalar(rt))
            perrf(p, tok, "logical operator requires scalar operands");
        n->type = p->cc->ty_int;
        return n;
    default:
        n->type = p->cc->ty_int;
        return n;
    }
}

static Node *make_bin(Parser *p, Op op, Node *l, Node *r, Token *tok)
{
    Node *n = make_bin_raw(p, op, l, r, tok);
    bi_prepare_bin(p, n, tok);
    cx_prepare_bin(p, n, tok);
    return n;
}

static Node *make_unary_raw(Parser *p, Op op, Node *operand, Token *tok)
{
    Type *t = operand->type;
    Node *n = new_node(p, ND_UN, tok);

    n->op = op;
    n->lhs = operand;

    switch (op) {
    case OP_DEREF:
        t = cc_decay(p->cc, t);
        if (t->kind != TY_PTR) {
            perrf(p, tok, "cannot dereference a non-pointer value");
            n->type = p->cc->ty_int;
            return n;
        }
        if (!t->base || t->base->kind == TY_VOID)
            perrf(p, tok, "cannot dereference a void pointer");
        n->type = t->base ? t->base : p->cc->ty_int;
        return n;
    case OP_ADDR:
        if (!is_lvalue(operand) && !(operand->type &&
                                     operand->type->kind == TY_FUNC)) {
            perrf(p, tok, "cannot take the address of an rvalue");
            n->type = p->cc->ty_uint;
            return n;
        }
        n->type = cc_type_ptr(p->cc, operand->type);
        return n;
    case OP_NEG:
    case OP_POS:
        if (cc_is_float(t) || cc_is_complex(t)) {
            n->type = t;
            return n;
        }
        if (!cc_is_integer(t)) {
            perrf(p, tok, "unary +/- requires an arithmetic operand");
            n->type = p->cc->ty_int;
            return n;
        }
        n->type = promote_int(p->cc, t);
        return n;
    case OP_BITNOT:
        if (!cc_is_integer(t)) {
            perrf(p, tok, "operator ~ requires an integer operand");
            n->type = p->cc->ty_int;
            return n;
        }
        n->type = promote_int(p->cc, t);
        return n;
    case OP_NOT:
        if (!cc_is_scalar(cc_decay(p->cc, t)))
            perrf(p, tok, "operator ! requires a scalar operand");
        n->type = p->cc->ty_int;
        return n;
    case OP_PRE_INC:
    case OP_PRE_DEC:
    case OP_POST_INC:
    case OP_POST_DEC:
        if (!is_modifiable(operand))
            perrf(p, tok, "increment/decrement requires a modifiable lvalue");
        if (!cc_is_scalar(cc_decay(p->cc, t)))
            perrf(p, tok, "increment/decrement requires a scalar operand");
        n->type = t;
        return n;
    default:
        n->type = t;
        return n;
    }
}

static Node *make_unary(Parser *p, Op op, Node *operand, Token *tok)
{
    Node *n = make_unary_raw(p, op, operand, tok);

    if (p->func && n && cc_bitint_wide(n->type)) {
        if (op == OP_NEG || op == OP_BITNOT) {
            bi_alloc_wide(p, n);
            n->bi_tmp1 = alloc_temp(p, n->type->size, n->type->align);
        } else if (op == OP_PRE_INC || op == OP_PRE_DEC ||
                   op == OP_POST_INC || op == OP_POST_DEC) {
            bi_alloc_wide(p, n);
            n->bi_tmp1 = alloc_temp(p, n->type->size, n->type->align);
        }
    }
    if (p->func && n && cc_is_complex(n->type)) {
        if (op == OP_NEG || op == OP_POS) {
            cx_alloc_result(p, n);
            n->cx_tmp1 = alloc_temp(p, n->type->size, n->type->align);
        } else if (op == OP_PRE_INC || op == OP_PRE_DEC ||
                   op == OP_POST_INC || op == OP_POST_DEC) {
            cx_alloc_result(p, n);
            n->cx_tmp1 = alloc_temp(p, n->type->size, n->type->align);
        }
    }
    return n;
}

static Node *make_assign_raw(Parser *p, Op op, Node *lhs, Node *rhs, Token *tok)
{
    Node *n = new_node(p, ND_ASSIGN, tok);

    n->op = op;
    n->lhs = lhs;
    n->rhs = rhs;
    n->type = lhs->type;

    if (!is_modifiable(lhs)) {
        perrf(p, tok, "left operand of assignment is not a modifiable lvalue");
        return n;
    }

    if (op == OP_ASSIGN) {
        Type *rt = cc_decay(p->cc, rhs->type);
        if (!assign_ok(lhs->type, rt, rhs)) {
            if (ptr_sign_warn(p, tok, lhs->type, rt))
                return n;
            if (is_nullptr_expr(rhs) && !nullptr_target_ok(lhs->type))
                perrf(p, tok, "cannot implicitly convert 'nullptr' to a "
                              "non-pointer type");
            else
                perrf(p, tok, "incompatible types in assignment");
        }
        return n;
    }

    {
        Type *lt = strip_atomic(p->cc, cc_decay(p->cc, lhs->type));
        Type *rt = strip_atomic(p->cc, cc_decay(p->cc, rhs->type));
        if (lt->kind == TY_PTR) {
            if (op != OP_ADD_ASSIGN && op != OP_SUB_ASSIGN)
                perrf(p, tok, "invalid pointer compound assignment");
            else if (!cc_is_integer(rt))
                perrf(p, tok, "pointer compound assignment needs an integer");
            /* Pointer `+=` / `-=`: the operation type is the pointer. */
            n->cast_ty = lt;
        } else if (!cc_is_arith(lt) || !cc_is_arith(rt)) {
            perrf(p, tok, "invalid operands to compound assignment");
            n->cast_ty = p->cc->ty_int;
        } else {
            if ((op == OP_MOD_ASSIGN || op == OP_AND_ASSIGN ||
                 op == OP_OR_ASSIGN || op == OP_XOR_ASSIGN ||
                 op == OP_SHL_ASSIGN || op == OP_SHR_ASSIGN) &&
                (cc_is_float(lt) || cc_is_float(rt)))
                perrf(p, tok, "compound assignment requires integer operands, not floating-point");
            if (op == OP_SHL_ASSIGN || op == OP_SHR_ASSIGN) {
                /* ISO C23: the shift result type is the promoted LHS;
                 * `_BitInt` does not undergo the integer promotions. */
                n->cast_ty = (lt->kind == TY_BITINT) ? lt
                                                     : promote_int(p->cc, lt);
            } else {
                n->cast_ty = usual_arith(p->cc, lt, rt);
            }
        }
    }
    return n;
}

static Node *make_assign(Parser *p, Op op, Node *lhs, Node *rhs, Token *tok)
{
    Node *n = make_assign_raw(p, op, lhs, rhs, tok);

    if (p->func && n && n->type && op != OP_ASSIGN) {
        /* The operation is performed in the usual-arithmetic common type, so
         * a narrow LHS combined with a wide _BitInt(>64) RHS also needs wide
         * temporaries (ISO C23 6.5.16.2; `/=`, `%=`). */
        Type *op_ty = (n->cast_ty && cc_bitint_wide(n->cast_ty)) ? n->cast_ty
                                                                  : n->type;
        if (cc_bitint_wide(op_ty)) {
            n->bi_tmp1 = alloc_temp(p, op_ty->size, op_ty->align);
            n->bi_tmp2 = alloc_temp(p, op_ty->size, op_ty->align);
        }
    }
    /* ISO C23 `_Complex` assignment / compound assignment (M15d). */
    if (p->func && n && n->lhs && n->lhs->type &&
        (cc_is_complex(n->lhs->type) ||
         (n->rhs && n->rhs->type && cc_is_complex(n->rhs->type)))) {
        n->assign_off = alloc_temp(p, 4, 4);
        if (cc_is_complex(n->lhs->type)) {
            cx_alloc_result(p, n);
            n->cx_tmp1 = alloc_temp(p, n->lhs->type->size,
                                    n->lhs->type->align);
            n->cx_tmp2 = alloc_temp(p, n->lhs->type->size,
                                    n->lhs->type->align);
        }
    }
    /* Phase 2: every assignment gets an EBP-relative destination-address slot.
     * This covers all compound assignments and wide `_BitInt` simple `=`, which
     * previously used a raw push/pop (unsafe across setjmp/longjmp and easy to
     * double-evaluate in the new lvalue abstraction). */
    if (p->func && n && n->lhs && n->type && n->assign_off == 0)
        n->assign_off = alloc_temp(p, 4, 4);
    return n;
}

/* ------------------------------------------------------------------ */
/* String literals (C11 6.4.5, M8c)                                    */
/* ------------------------------------------------------------------ */

/* Marker shared with the lexer: a unit with the high bit set is a numeric
 * escape value rather than a Unicode code point.  (The lexer keeps its own
 * private copy of this constant in lexer.c.) */
#define STR_UNIT_NUMERIC 0x80000000u

static int str_enc_elem_size(StrEnc enc)
{
    if (enc == STR_UTF16)
        return 2;
    if (enc == STR_UTF32 || enc == STR_WIDE)
        return 4;
    return 1;
}

static Type *str_enc_elem_type(CcState *cc, StrEnc enc)
{
    switch (enc) {
    case STR_UTF8:
        /* C23 6.4.5p6: u8"..." has type char8_t[N], i.e. unsigned char[N]. */
        return cc->ty_uchar;
    case STR_UTF16:
        return cc->ty_ushort;
    case STR_UTF32:
        return cc->ty_uint;
    case STR_WIDE:
        return cc->ty_int;
    default:
        return cc->ty_char;
    }
}

static void str_utf8_put(Buf *b, unsigned int cp)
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

static void str_put_elem(Buf *b, unsigned int v, int size)
{
    int i;

    for (i = 0; i < size; i++)
        buf_putc(b, (int)((v >> (8 * i)) & 0xFFu));
}

/* Collect the intermediate unit list of every adjacent TK_STR token. */
static void lit_units_append(Buf *units, Token *t)
{
    int i;

    if (t->units && t->nunits > 0) {
        buf_put(units, t->units, t->nunits * 4);
        return;
    }
    /* Tokens synthesized by # stringification carry only their spelling;
     * each byte is an ordinary byte value for the resulting plain string. */
    if (t->text) {
        for (i = 0; i < t->len - 1 && t->text[i]; i++) {
            unsigned int u = STR_UNIT_NUMERIC |
                             (unsigned int)(unsigned char)t->text[i];
            buf_put(units, &u, 4);
        }
    }
}

/* Encode intermediate units into the final byte representation. */
static void lit_units_encode(Buf *units, StrEnc enc, int *elem_out, Buf *out)
{
    int elem = str_enc_elem_size(enc);
    int n = units->len / 4;
    int i;

    for (i = 0; i < n; i++) {
        unsigned int u = 0;
        memcpy(&u, units->data + i * 4, 4);
        if (u & STR_UNIT_NUMERIC) {
            unsigned int v = u & 0x7FFFFFFFu;
            if (elem == 1)
                str_put_elem(out, v & 0xFFu, 1);
            else if (elem == 2)
                str_put_elem(out, v & 0xFFFFu, 2);
            else
                str_put_elem(out, v, 4);
        } else if (elem == 1) {
            str_utf8_put(out, u);
        } else if (elem == 2) {
            if (u >= 0x10000u && u <= 0x10FFFFu) {
                unsigned int v = u - 0x10000u;
                str_put_elem(out, 0xD800u + (v >> 10), 2);
                str_put_elem(out, 0xDC00u + (v & 0x3FFu), 2);
            } else {
                str_put_elem(out, u, 2);
            }
        } else {
            str_put_elem(out, u, 4);
        }
    }
    str_put_elem(out, 0, elem);
    *elem_out = elem;
}

static StrLit *parse_string_literal(Parser *p)
{
    Buf units;
    Buf out;
    StrEnc enc = STR_NONE;
    StrLit *s;
    int found = 0;
    int elem = 1;

    buf_init(&units);
    while (at(p, TK_STR)) {
        Token *t = advance(p);
        StrEnc te = (StrEnc)t->str_enc;

        if (!found) {
            enc = te;
        } else if (te != STR_NONE) {
            if (enc == STR_NONE)
                enc = te;       /* plain text joins any prefixed literal */
            else if (enc != te)
                perrf(p, t, "cannot concatenate string literals with "
                            "different prefixes");
        }
        lit_units_append(&units, t);
        found = 1;
    }
    if (!found) {
        perrf(p, cur(p), "expected a string literal");
        buf_free(&units);
        return NULL;
    }

    buf_init(&out);
    lit_units_encode(&units, enc, &elem, &out);

    s = (StrLit *)cc_alloc(p->cc, (int)sizeof(StrLit));
    s->data = cc_strndup(p->cc, out.data ? out.data : "", out.len);
    s->len = out.len;
    s->elem_size = elem;
    s->enc = enc;
    s->label_id = p->cc->next_str_label++;
    s->next = p->cc->strlits;
    p->cc->strlits = s;
    buf_free(&units);
    buf_free(&out);
    return s;
}

/* ------------------------------------------------------------------ */
/* Initializers                                                        */
/* ------------------------------------------------------------------ */

static InitItem *new_init(Parser *p, InitItemKind kind, int off)
{
    InitItem *it = (InitItem *)cc_alloc(p->cc, (int)sizeof(InitItem));
    it->kind = kind;
    it->offset = off;
    it->index = -1;
    it->children_tail = NULL;
    return it;
}

static void init_append(InitItem **head, InitItem **tail, InitItem *it)
{
    if (!*head)
        *head = it;
    else
        (*tail)->next = it;
    *tail = it;
}

/* M8c: a string literal can initialize an array of integer elements whose
 * size matches the literal's encoding width (1 = char/u8"", 2 = u"",
 * 4 = U""/L""). */
static int string_init_target(Type *ty)
{
    return ty && ty->kind == TY_ARRAY && ty->base &&
           cc_is_integer(ty->base);
}

static int string_init_matches(Type *ty, StrLit *s)
{
    int elem;

    if (!ty || ty->kind != TY_ARRAY || !ty->base)
        return 0;
    elem = s && s->elem_size > 0 ? s->elem_size : 1;
    return ty->base->size == elem;
}

static void apply_string_type(Parser *p, Type *ty, StrLit *s, Token *tok)
{
    int elem;
    int needed;

    if (!s || !ty)
        return;
    elem = s->elem_size > 0 ? s->elem_size : 1;
    needed = s->len / elem;     /* elements, including the terminator */
    if (ty->array_len < 0) {
        ty->array_len = needed;
        ty->size = (ty->base ? ty->base->size : elem) * needed;
        ty->is_complete = 1;
    } else {
        /* The terminating NUL may be dropped. */
        if (ty->size < s->len - elem)
            perrf(p, tok, "initializer-string for array is too long");
    }
}

static InitItem *parse_braced(Parser *p, Type *ty, int off);
static InitItem *parse_flat(Parser *p, Type *ty, int off);

static StrLit *parse_string_for_type(Parser *p, Type *ty, Token *tok)
{
    StrLit *s = parse_string_literal(p);

    if (!string_init_matches(ty, s))
        perrf(p, tok, "string literal encoding does not match array "
                      "element type");
    return s;
}

static InitItem *parse_string_init_item(Parser *p, Type *ty, int off,
                                        Token *tok)
{
    StrLit *s = parse_string_for_type(p, ty, tok);
    InitItem *it;

    apply_string_type(p, ty, s, tok);
    it = new_init(p, INIT_STR, off);
    it->str = s;
    it->str_len = s ? s->len : 0;
    if (ty->size > 0 && it->str_len > ty->size)
        it->str_len = ty->size;
    return it;
}

static InitItem *parse_init_value(Parser *p, Type *ty, int off, int flat_ok)
{
    Token *start = cur(p);

    if (!ty)
        return NULL;

    if (string_init_target(ty) && at(p, TK_STR))
        return parse_string_init_item(p, ty, off, start);

    if (at(p, TK_LBRACE))
        return parse_braced(p, ty, off);

    if (flat_ok && (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT ||
                    ty->kind == TY_UNION))
        return parse_flat(p, ty, off);

    {
        Node *e = parse_assignment(p);
        InitItem *it;
        /* C23 6.3.2.3: implicit conversion of nullptr to an integer or
         * floating-point object is a constraint violation. */
        if (is_nullptr_expr(e) && !nullptr_target_ok(ty))
            perrf(p, start, "cannot implicitly convert 'nullptr' to a "
                            "non-pointer type");
        it = new_init(p, INIT_EXPR, off);
        it->expr = e;
        return it;
    }
}

static Member *member_at(Type *ty, int index)
{
    Member *m;
    for (m = ty->members; m; m = m->next) {
        if (m->index == index)
            return m;
    }
    return NULL;
}

/* C99 6.7.8p9: unnamed bit-fields do not participate in initialization, so
 * positional initializers skip them.  Named bit-fields do participate. */
static int init_is_member(Member *m)
{
    return m && !(m->is_bitfield && !m->name);
}

static Member *init_first_member(Type *ty)
{
    Member *m;

    if (!ty)
        return NULL;
    for (m = ty->members; m; m = m->next) {
        if (init_is_member(m))
            return m;
    }
    return NULL;
}

static InitItem *parse_flat(Parser *p, Type *ty, int off)
{
    InitItem *root = new_init(p, INIT_LIST, off);
    InitItem *head = NULL;
    InitItem *tail = NULL;

    if (ty->kind == TY_ARRAY) {
        int n = ty->array_len;
        int i;
        int elem = ty->base ? ty->base->size : 1;
        if (n < 0)
            n = 0;
        for (i = 0; i < n; i++) {
            InitItem *child;
            if (at(p, TK_RBRACE) || at(p, TK_SEMI) || at(p, TK_EOF))
                break;
            if (i > 0) {
                if (!accept(p, TK_COMMA))
                    break;
                if (at(p, TK_RBRACE))
                    break;
            }
            child = parse_init_value(p, ty->base, off + i * elem, 1);
            if (!child)
                break;
            child->index = i;
            init_append(&head, &tail, child);
        }
    } else if (ty->kind == TY_STRUCT) {
        int i;
        int first = 1;
        for (i = 0; i < ty->n_members; i++) {
            Member *m = member_at(ty, i);
            InitItem *child;
            if (!init_is_member(m))
                continue;
            if (at(p, TK_RBRACE) || at(p, TK_SEMI) || at(p, TK_EOF))
                break;
            if (!first) {
                if (!accept(p, TK_COMMA))
                    break;
                if (at(p, TK_RBRACE))
                    break;
            }
            first = 0;
            child = parse_init_value(p, m->type, off + m->offset, 1);
            if (!child)
                break;
            child->index = m->index;
            if (m->is_bitfield)
                child->bf_member = m;
            init_append(&head, &tail, child);
        }
    } else if (ty->kind == TY_UNION) {
        Member *m = init_first_member(ty);
        if (m && !at(p, TK_RBRACE) && !at(p, TK_SEMI) && !at(p, TK_EOF)) {
            InitItem *child = parse_init_value(p, m->type, off + m->offset, 1);
            if (child) {
                child->index = m->index;
                if (m->is_bitfield)
                    child->bf_member = m;
                init_append(&head, &tail, child);
            }
        }
    }

    root->children = head;
    root->children_tail = tail;
    return root;
}

/* C99 designated initializers (M7b).  A designator path such as
 * `.in[2].y` walks down through nested aggregates; `stack` records the
 * aggregate being filled at every level so positional continuation after a
 * designator (`.y = 20, 30` or `[2] = 10, 20`) resumes at the next sibling
 * subobject and propagates outward once a level is exhausted. */
#define CC_MAX_INIT_LEVELS 24

typedef struct InitLevel {
    Type *ty;
    int off;
    InitItem *list;
    int cursor;
    int limit;          /* array_len / n_members, -1 while incomplete */
    int parent_index;   /* index of this level's object in its parent */
} InitLevel;

static int init_level_limit(Type *ty)
{
    if (!ty)
        return 0;
    if (ty->kind == TY_ARRAY)
        return ty->array_len;    /* -1 = still incomplete */
    if (ty->kind == TY_UNION)
        return 1;
    if (ty->kind == TY_STRUCT)
        return ty->n_members;
    return 0;
}

static void init_add_child(InitItem *parent, InitItem *child)
{
    if (!parent || !child)
        return;
    child->next = NULL;
    if (parent->children_tail) {
        /* M13c: O(1) append.  A large `#embed` array initializer is ~38,000
         * siblings, so a tail walk here was O(N^2) (738 M pointer hops). */
        parent->children_tail->next = child;
    } else {
        parent->children = child;
    }
    parent->children_tail = child;
}

/* Merge a designator path into an existing container so that
 * `.a.x = 1, .a.y = 2` fills one object instead of creating two copies. */
static InitItem *init_child_list(Parser *p, InitItem *parent, int index,
                                 int off)
{
    InitItem *c;

    for (c = parent ? parent->children : NULL; c; c = c->next) {
        if (c->index == index && c->kind == INIT_LIST)
            return c;
    }
    c = new_init(p, INIT_LIST, off);
    c->index = index;
    init_add_child(parent, c);
    return c;
}

/* Unsized array completion: `int a[] = { [5] = 42 }` grows to six elements.
 * Called as soon as an element is denoted so the final size covers the
 * largest index used (designators may arrive out of order). */
static void init_grow_array(Type *ty, int index)
{
    int elem;

    if (!ty || ty->kind != TY_ARRAY || !ty->is_unsized || index < 0)
        return;
    elem = ty->base ? ty->base->size : 1;
    if (elem < 1)
        elem = 1;
    if (index + 1 <= ty->array_len)
        return;
    ty->array_len = index + 1;
    ty->size = elem * ty->array_len;
    ty->is_complete = 1;
}

/* Positional continuation after a designator: the next subobject after the
 * designated one at the innermost level, bubbling out to the enclosing
 * aggregate when that level has no siblings left. */
static int init_resume(InitLevel *stack, int depth, int index)
{
    int d = depth;

    stack[d - 1].cursor = index + 1;
    while (d > 1 && stack[d - 1].limit >= 0 &&
           stack[d - 1].cursor >= stack[d - 1].limit) {
        int parent_index = stack[d - 1].parent_index;
        d--;
        stack[d - 1].cursor = parent_index + 1;
    }
    return d;
}

static void init_resync(Parser *p)
{
    int depth = 0;

    while (!at(p, TK_EOF)) {
        if (at(p, TK_LPAREN) || at(p, TK_LBRACKET) || at(p, TK_LBRACE)) {
            depth++;
        } else if (at(p, TK_RPAREN) || at(p, TK_RBRACKET)) {
            if (depth > 0)
                depth--;
        } else if (at(p, TK_RBRACE)) {
            if (depth == 0)
                break;
            depth--;
        } else if (at(p, TK_COMMA) && depth == 0) {
            break;
        }
        advance(p);
    }
}

static InitItem *parse_braced(Parser *p, Type *ty, int off)
{
    Token *open = cur(p);
    InitItem *root;
    InitLevel stack[CC_MAX_INIT_LEVELS];
    int depth = 1;

    if (!expect(p, TK_LBRACE, "'{'"))
        return NULL;

    /* C23 6.7.10: an empty initializer `{}` initializes the object to zero.
     * Returning an empty INIT_LIST makes both the automatic and static
     * codegen paths zero-fill / place the object in .bss. */
    if (accept(p, TK_RBRACE))
        return new_init(p, INIT_LIST, off);

    if (string_init_target(ty) && at(p, TK_STR)) {
        InitItem *it = parse_string_init_item(p, ty, off, open);
        (void)accept(p, TK_COMMA);
        expect(p, TK_RBRACE, "'}'");
        return it;
    }

    if (ty->kind != TY_ARRAY && ty->kind != TY_STRUCT &&
        ty->kind != TY_UNION) {
        InitItem *it;
        Node *e;

        /* ISO C 6.7.9 allows a scalar initializer to be enclosed in braces
         * (`int x = {1};`).  Nested braces (`int x = {{1}};`, `int x = {{}};`)
         * are accepted by GCC and Clang with -Wbraces/-Wmissing-braces; they
         * are not constraint violations.  Recurse so `{{}}` still means a
         * zero initializer. */
        if (at(p, TK_LBRACE)) {
            InitItem *inner;

            cc_warn(p->cc, open->file, open->line, open->col,
                    "braces around scalar initializer");
            inner = parse_braced(p, ty, off);
            if (!inner)
                return NULL;
            (void)accept(p, TK_COMMA);
            expect(p, TK_RBRACE, "'}'");
            return inner;
        }

        e = parse_assignment(p);
        if (is_nullptr_expr(e) && !nullptr_target_ok(ty))
            perrf(p, open, "cannot implicitly convert 'nullptr' to a "
                           "non-pointer type");
        (void)accept(p, TK_COMMA);
        expect(p, TK_RBRACE, "'}'");
        it = new_init(p, INIT_EXPR, off);
        it->expr = e;
        return it;
    }

    root = new_init(p, INIT_LIST, off);
    stack[0].ty = ty;
    stack[0].off = off;
    stack[0].list = root;
    stack[0].cursor = 0;
    stack[0].limit = init_level_limit(ty);
    stack[0].parent_index = -1;

    while (!at(p, TK_RBRACE) && !at(p, TK_EOF)) {
        if (at(p, TK_DOT) || at(p, TK_LBRACKET)) {
            InitLevel *lv;
            int idx = 0;
            Type *cty = p->cc->ty_int;
            int coff = off;
            int bad = 0;
            Member *dmem = NULL;

            depth = 1;
            for (;;) {
                lv = &stack[depth - 1];
                if (at(p, TK_LBRACKET)) {
                    Token *bt = cur(p);
                    Node *e;
                    int64_t v = 0;
                    int uns = 0;
                    int elem;
                    dmem = NULL;
                    advance(p);
                    e = parse_assignment(p);
                    if (!e || !cc_eval_const(p->cc, e, &v, &uns)) {
                        perrf(p, bt, "array designator is not constant");
                        v = 0;
                        bad = 1;
                    }
                    if (!expect(p, TK_RBRACKET, "']'")) {
                        bad = 1;
                        break;
                    }
                    if (lv->ty->kind != TY_ARRAY) {
                        perrf(p, bt, "array designator applied to a "
                                     "non-array type");
                        idx = 0;
                        cty = p->cc->ty_int;
                        coff = lv->off;
                        bad = 1;
                    } else {
                        idx = (int)v;
                        if (idx < 0) {
                            perrf(p, bt, "array index designator is negative");
                            idx = 0;
                            bad = 1;
                        } else if (lv->limit >= 0 && idx >= lv->limit) {
                            perrf(p, bt, "array index designator is out "
                                         "of range");
                            bad = 1;
                        }
                        init_grow_array(lv->ty, idx);
                        elem = lv->ty->base ? lv->ty->base->size : 1;
                        cty = lv->ty->base ? lv->ty->base : p->cc->ty_int;
                        coff = lv->off + idx * elem;
                    }
                } else {
                    Token *dt = cur(p);
                    char *name;
                    Member *chain[CC_MAX_MEMBER_CHAIN];
                    Member *m = NULL;
                    int nchain = 0;
                    int k;
                    dmem = NULL;
                    advance(p);
                    name = expect_ident(p, "member name");
                    if (!name) {
                        bad = 1;
                        break;
                    }
                    if (lv->ty->kind != TY_STRUCT &&
                        lv->ty->kind != TY_UNION) {
                        perrf(p, dt, "member designator applied to a "
                                     "non-struct/union type");
                        idx = 0;
                        cty = p->cc->ty_int;
                        coff = lv->off;
                        bad = 1;
                    } else if (!member_chain_walk(lv->ty, name, chain,
                                                  &nchain, 0)) {
                        perrf(p, dt, "no member named '%s'", name);
                        idx = 0;
                        cty = p->cc->ty_int;
                        coff = lv->off;
                        bad = 1;
                    } else {
                        /* Descend through anonymous struct/union members so
                         * the positional cursor continues inside the
                         * anonymous aggregate and then moves on to the next
                         * sibling of the enclosing aggregate. */
                        for (k = 0; k + 1 < nchain; k++) {
                            Member *am = chain[k];
                            int noff;
                            InitItem *sub;
                            if (depth >= CC_MAX_INIT_LEVELS) {
                                perrf(p, cur(p),
                                      "initializer nesting is too deep");
                                bad = 1;
                                break;
                            }
                            noff = lv->off + am->offset;
                            sub = init_child_list(p, lv->list, am->index,
                                                  noff);
                            stack[depth].ty = am->type;
                            stack[depth].off = noff;
                            stack[depth].list = sub;
                            stack[depth].cursor = 0;
                            stack[depth].limit = init_level_limit(am->type);
                            stack[depth].parent_index = am->index;
                            depth++;
                            lv = &stack[depth - 1];
                        }
                        if (bad)
                            break;
                        m = chain[nchain - 1];
                        idx = m->index;
                        cty = m->type;
                        coff = lv->off + m->offset;
                        dmem = m;
                    }
                }

                if (at(p, TK_ASSIGN)) {
                    InitItem *child;
                    advance(p);
                    child = parse_init_value(p, cty, coff, 1);
                    if (child && !bad) {
                        child->index = idx;
                        if (dmem && dmem->is_bitfield)
                            child->bf_member = dmem;
                        init_add_child(lv->list, child);
                    }
                    depth = init_resume(stack, depth, idx);
                    break;
                }
                if (bad)
                    break;
                if (depth >= CC_MAX_INIT_LEVELS) {
                    perrf(p, cur(p), "initializer nesting is too deep");
                    bad = 1;
                    break;
                }
                {
                    InitItem *sub = init_child_list(p, lv->list, idx, coff);
                    stack[depth].ty = cty;
                    stack[depth].off = coff;
                    stack[depth].list = sub;
                    stack[depth].cursor = 0;
                    stack[depth].limit = init_level_limit(cty);
                    stack[depth].parent_index = idx;
                    depth++;
                }
            }
            if (bad && !at(p, TK_COMMA) && !at(p, TK_RBRACE) &&
                !at(p, TK_EOF))
                init_resync(p);
        } else {
            InitLevel *lv = &stack[depth - 1];
            InitItem *child = NULL;
            int idx = lv->cursor;

            if (lv->ty->kind == TY_UNION) {
                Member *m = init_first_member(lv->ty);
                if (idx > 0) {
                    perrf(p, cur(p), "too many initializers for union");
                    (void)parse_init_value(p, p->cc->ty_int, lv->off, 1);
                } else if (m) {
                    child = parse_init_value(p, m->type,
                                             lv->off + m->offset, 1);
                    if (child) {
                        child->index = m->index;
                        if (m->is_bitfield)
                            child->bf_member = m;
                    }
                }
            } else if (lv->ty->kind == TY_ARRAY) {
                int elem = lv->ty->base ? lv->ty->base->size : 1;
                if (lv->limit >= 0 && idx >= lv->limit) {
                    perrf(p, cur(p), "too many initializers for array");
                    (void)parse_init_value(p, lv->ty->base, lv->off, 1);
                } else {
                    init_grow_array(lv->ty, idx);
                    child = parse_init_value(p, lv->ty->base,
                                             lv->off + idx * elem, 1);
                    if (child)
                        child->index = idx;
                }
            } else {
                Member *m = member_at(lv->ty, idx);
                while (m && !init_is_member(m)) {
                    idx++;
                    m = member_at(lv->ty, idx);
                }
                if (!m) {
                    perrf(p, cur(p), "too many initializers for struct");
                    (void)parse_init_value(p, p->cc->ty_int, lv->off, 1);
                } else {
                    child = parse_init_value(p, m->type,
                                             lv->off + m->offset, 1);
                    if (child) {
                        child->index = m->index;
                        if (m->is_bitfield)
                            child->bf_member = m;
                    }
                }
            }
            if (child)
                init_add_child(lv->list, child);
            lv->cursor = idx + 1;
        }

        if (!accept(p, TK_COMMA))
            break;
    }
    expect(p, TK_RBRACE, "'}'");
    return root;
}

/* ------------------------------------------------------------------ */
/* Primary and postfix expressions                                     */
/* ------------------------------------------------------------------ */

static int is_type_name_start(Parser *p, Token *t)
{
    int save = p->pos;
    int idx;
    int r;

    if (!p || !t)
        return 0;
    idx = (int)(t - p->toks);
    if (idx < 0 || idx >= p->ntok)
        return is_declspec_start(p, t);
    /* M17a: a GNU attribute may prefix a type name inside a cast, e.g.
     * `(ATTR int (*)(void))` where ATTR expands to __attribute__((...)).
     * Skip any attribute prefix in a lookahead and test the token after it. */
    p->pos = idx;
    if (at_attr_prefix(p)) {
        Attrs tmp;
        memset(&tmp, 0, sizeof(tmp));
        parse_attributes(p, &tmp);
    }
    r = is_declspec_start(p, cur(p));
    p->pos = save;
    return r;
}

static Node *parse_offsetof(Parser *p, Token *tok)
{
    Type *ty;
    long off = 0;

    advance(p); /* __builtin_offsetof */
    if (!expect(p, TK_LPAREN, "'('"))
        return new_num(p, 0, 1, tok);
    ty = parse_type_name(p);
    if (!expect(p, TK_COMMA, "','"))
        return new_num(p, 0, 1, tok);

    while (at(p, TK_IDENT)) {
        char *name = advance(p)->text;
        Member *m = NULL;
        if (ty && (ty->kind == TY_STRUCT || ty->kind == TY_UNION)) {
            m = member_resolve(p, ty, name, tok, NULL, NULL);
        }
        if (!m) {
            if (!ty || (ty->kind != TY_STRUCT && ty->kind != TY_UNION))
                perrf(p, tok, "no member named '%s' in offsetof", name);
            break;
        }
        off += m->offset;
        ty = m->type;
        if (at(p, TK_DOT))
            advance(p);
        else
            break;
    }
    expect(p, TK_RPAREN, "')'");
    return new_num(p, off, 1, tok);
}

/* ------------------------------------------------------------------ */
/* C11 _Generic selection (M8b)                                        */
/* ------------------------------------------------------------------ */

/* C11 6.5.1.1p2: the controlling expression undergoes lvalue conversion
 * (drop top-level qualifiers, decay arrays/functions) but NOT the integer
 * promotions, so `char`, `short`, `_Bool`, ... stay distinct. */
static Type *generic_control_type(CcState *cc, Type *ty)
{
    Type *t;

    if (!ty)
        return cc->ty_int;
    if (ty->kind == TY_ARRAY)
        ty = cc_type_ptr(cc, ty->base);
    else if (ty->kind == TY_FUNC)
        ty = cc_type_ptr(cc, ty);
    if (!ty->is_const && !ty->is_atomic)
        return ty;
    t = (Type *)cc_alloc(cc, (int)sizeof(Type));
    *t = *ty;
    t->is_const = 0;
    t->is_atomic = 0;
    return t;
}

/* Strict C11 6.2.7 compatibility used by _Generic associations.  Unlike the
 * permissive whole-language type_compat(), this keeps cv-qualifiers,
 * plain/signed char and distinct struct/union/enum tags apart. */
static int generic_type_compat(Type *a, Type *b)
{
    int i;

    if (!a || !b)
        return a == b;
    if (a == b)
        return 1;
    if (a->is_const != b->is_const || a->is_atomic != b->is_atomic)
        return 0;
    if (a->kind == TY_ENUM && b->kind != TY_ENUM)
        return enum_compat_int(a, b);
    if (b->kind == TY_ENUM && a->kind != TY_ENUM)
        return enum_compat_int(b, a);
    if (a->kind != b->kind || a->is_unsigned != b->is_unsigned)
        return 0;
    switch (a->kind) {
    case TY_CHAR:
        return a->is_plain_char == b->is_plain_char;
    case TY_PTR:
        return generic_type_compat(a->base, b->base);
    case TY_ARRAY:
        if (a->array_len != b->array_len)
            return 0;
        return generic_type_compat(a->base, b->base);
    case TY_FUNC:
        if ((a->nparams == 0 && a->is_variadic) ||
            (b->nparams == 0 && b->is_variadic))
            return generic_type_compat(a->base, b->base);
        if (a->nparams != b->nparams || a->is_variadic != b->is_variadic)
            return 0;
        if (!generic_type_compat(a->base, b->base))
            return 0;
        for (i = 0; i < a->nparams; i++) {
            if (!generic_type_compat(a->params[i], b->params[i]))
                return 0;
        }
        return 1;
    case TY_STRUCT:
    case TY_UNION:
    case TY_ENUM:
        return tag_canonical(a) == tag_canonical(b);
    case TY_BITINT:
        return a->bitint_width == b->bitint_width;
    default:
        return 1;
    }
}

/* `_Generic ( assignment-expression , generic-association-list )`.
 * The controlling expression is parsed for its type only and never reaches
 * code generation, so it has no run-time side effects.  The selected
 * association's expression node is returned directly, preserving both its
 * lvalue-ness and its constant-foldability. */
static Node *parse_generic(Parser *p)
{
    Token *t = cur(p);
    Node *ctrl;
    Node *selected = NULL;
    Node *def_expr = NULL;
    Type *ctrl_ty;
    Type *assoc_types[64];
    int nassoc = 0;
    int have_default = 0;

    advance(p); /* _Generic */
    if (!expect(p, TK_LPAREN, "'('"))
        return new_num(p, 0, 0, t);

    ctrl = parse_assignment(p);
    ctrl_ty = generic_control_type(p->cc, ctrl ? ctrl->type : NULL);
    /* `ctrl` is intentionally dropped: the controlling expression is only
     * parsed for its type and must never be evaluated. */

    if (!expect(p, TK_COMMA, "','"))
        return new_num(p, 0, 0, t);

    for (;;) {
        Token *at = cur(p);
        Type *aty = NULL;
        Node *expr;
        int is_default = 0;

        if (at_kw(p, "default")) {
            advance(p);
            is_default = 1;
            if (have_default)
                perrf(p, at, "multiple 'default' associations in _Generic");
            have_default = 1;
        } else {
            aty = parse_type_name(p);
            if (!aty || aty->kind == TY_FUNC || aty->kind == TY_VOID) {
                perrf(p, at, "invalid type in _Generic association");
                aty = NULL;
            } else if (!aty->is_complete) {
                perrf(p, at, "invalid type in _Generic association");
                aty = NULL;
            } else if (type_has_vla(aty)) {
                perrf(p, at,
                      "variably modified type in _Generic association");
                aty = NULL;
            }
            if (aty) {
                int k;
                for (k = 0; k < nassoc; k++) {
                    if (generic_type_compat(assoc_types[k], aty)) {
                        perrf(p, at, "duplicate compatible type in _Generic "
                                     "association");
                        break;
                    }
                }
                if (nassoc < (int)(sizeof(assoc_types) /
                                   sizeof(assoc_types[0]))) {
                    assoc_types[nassoc++] = aty;
                } else {
                    perrf(p, at, "too many _Generic associations");
                }
            }
        }
        expect(p, TK_COLON, "':'");
        expr = parse_assignment(p);

        if (is_default)
            def_expr = expr;
        else if (aty && generic_type_compat(ctrl_ty, aty))
            selected = expr;

        if (accept(p, TK_COMMA))
            continue;
        break;
    }
    expect(p, TK_RPAREN, "')'");

    if (!selected)
        selected = def_expr;
    if (!selected) {
        perrf(p, t, "no matching association and no default in _Generic");
        return new_num(p, 0, 0, t);
    }
    return selected;
}

/* ------------------------------------------------------------------ */
/* C11 atomic compiler builtins (M8d)                                  */
/* ------------------------------------------------------------------ */

/* Non-atomic value type of an atomic type: lvalue conversion drops both the
 * top-level `_Atomic` and `const` qualifiers. */
static Type *atomic_value_type(Parser *p, Type *t)
{
    Type *v;

    if (!t)
        return p->cc->ty_int;
    if (!t->is_atomic && !t->is_const)
        return t;
    v = (Type *)cc_alloc(p->cc, (int)sizeof(Type));
    *v = *t;
    if (!v->qual_owner && (t->kind == TY_STRUCT || t->kind == TY_UNION ||
                           t->kind == TY_ENUM))
        v->qual_owner = t;
    v->is_atomic = 0;
    v->is_const = 0;
    return v;
}

static int atomic_size_supported(Type *t)
{
    int s = t ? t->size : 0;
    return s == 1 || s == 2 || s == 4 || s == 8;
}

/* Parse an `__c11_atomic_*` intrinsic call. */
static Node *parse_atomic_builtin(Parser *p, Token *tok)
{
    const char *name = tok->text;
    AtomicOp op = AT_INIT;
    Node *n;
    Node *obj;
    Type *pt;
    Type *base;
    Type *vt;

    if (strcmp(name, "__c11_atomic_init") == 0)
        op = AT_INIT;
    else if (strcmp(name, "__c11_atomic_load") == 0)
        op = AT_LOAD;
    else if (strcmp(name, "__c11_atomic_store") == 0)
        op = AT_STORE;
    else if (strcmp(name, "__c11_atomic_exchange") == 0)
        op = AT_XCHG;
    else if (strcmp(name, "__c11_atomic_compare_exchange_strong") == 0 ||
             strcmp(name, "__c11_atomic_compare_exchange_weak") == 0)
        op = AT_CMPXCHG;
    else if (strcmp(name, "__c11_atomic_fetch_add") == 0)
        op = AT_FETCH_ADD;
    else if (strcmp(name, "__c11_atomic_fetch_sub") == 0)
        op = AT_FETCH_SUB;
    else if (strcmp(name, "__c11_atomic_fetch_or") == 0)
        op = AT_FETCH_OR;
    else if (strcmp(name, "__c11_atomic_fetch_xor") == 0)
        op = AT_FETCH_XOR;
    else if (strcmp(name, "__c11_atomic_fetch_and") == 0)
        op = AT_FETCH_AND;
    else if (strcmp(name, "__c11_atomic_thread_fence") == 0)
        op = AT_THREAD_FENCE;
    else if (strcmp(name, "__c11_atomic_signal_fence") == 0)
        op = AT_SIGNAL_FENCE;
    else if (strcmp(name, "__c11_atomic_is_lock_free") == 0)
        op = AT_IS_LOCK_FREE;
    else {
        perrf(p, tok, "unknown atomic builtin '%s'", name);
        advance(p);
        return new_num(p, 0, 0, tok);
    }

    advance(p); /* builtin name */
    if (!expect(p, TK_LPAREN, "'('"))
        return new_num(p, 0, 0, tok);

    n = new_node(p, ND_ATOMIC, tok);
    n->atomic_op = (int)op;

    if (op == AT_THREAD_FENCE || op == AT_SIGNAL_FENCE) {
        (void)parse_assignment(p);
        expect(p, TK_RPAREN, "')'");
        n->type = p->cc->ty_void;
        return n;
    }

    if (op == AT_IS_LOCK_FREE) {
        Node *se = parse_assignment(p);
        int64_t v = 0;
        int uns = 0;
        expect(p, TK_RPAREN, "')'");
        n->type = p->cc->ty_bool;
        if (!se || !cc_eval_const(p->cc, se, &v, &uns)) {
            perrf(p, tok, "__c11_atomic_is_lock_free requires a constant "
                        "size expression");
            v = 0;
        }
        n->ival = (v == 1 || v == 2 || v == 4 || v == 8) ? 1 : 0;
        n->uval = (uint64_t)n->ival;
        return n;
    }

    obj = parse_assignment(p);
    pt = obj ? cc_decay(p->cc, obj->type) : NULL;
    if (!pt || pt->kind != TY_PTR || !pt->base) {
        perrf(p, tok, "argument to '%s' must be a pointer to an atomic type",
              name);
        base = p->cc->ty_int;
    } else {
        base = pt->base;
        if (op != AT_INIT && !base->is_atomic)
            perrf(p, tok, "argument to '%s' must be a pointer to an _Atomic "
                          "type", name);
    }
    vt = atomic_value_type(p, base);
    if (!atomic_size_supported(vt))
        perrf(p, tok, "atomic type of size %d is not supported",
              vt ? vt->size : 0);
    if (vt->kind != TY_PTR && !cc_is_integer(vt) &&
        !(cc_is_float(vt) &&
          (op == AT_INIT || op == AT_LOAD || op == AT_STORE ||
           op == AT_XCHG || op == AT_CMPXCHG)))
        perrf(p, tok, "atomic type must be an integer or pointer type");

    n->lhs = obj;
    n->cast_ty = vt;

    switch (op) {
    case AT_INIT:
        expect(p, TK_COMMA, "','");
        n->rhs = parse_assignment(p);
        expect(p, TK_RPAREN, "')'");
        n->type = p->cc->ty_void;
        return n;

    case AT_LOAD:
        expect(p, TK_COMMA, "','");
        (void)parse_assignment(p);      /* memory order */
        expect(p, TK_RPAREN, "')'");
        n->type = vt;
        return n;

    case AT_STORE:
        expect(p, TK_COMMA, "','");
        n->rhs = parse_assignment(p);
        expect(p, TK_COMMA, "','");
        (void)parse_assignment(p);      /* memory order */
        expect(p, TK_RPAREN, "')'");
        n->type = p->cc->ty_void;
        return n;

    case AT_XCHG:
        expect(p, TK_COMMA, "','");
        n->rhs = parse_assignment(p);
        expect(p, TK_COMMA, "','");
        (void)parse_assignment(p);      /* memory order */
        expect(p, TK_RPAREN, "')'");
        n->type = vt;
        return n;

    case AT_CMPXCHG: {
        Node *ep;
        Type *et;
        expect(p, TK_COMMA, "','");
        ep = parse_assignment(p);
        n->cond = ep;
        et = ep ? cc_decay(p->cc, ep->type) : NULL;
        if (!et || et->kind != TY_PTR || !et->base ||
            !type_compat(atomic_value_type(p, et->base), vt))
            perrf(p, tok, "expected pointer argument has an incompatible "
                          "type");
        expect(p, TK_COMMA, "','");
        n->rhs = parse_assignment(p);
        expect(p, TK_COMMA, "','");
        (void)parse_assignment(p);      /* success order */
        expect(p, TK_COMMA, "','");
        (void)parse_assignment(p);      /* failure order */
        expect(p, TK_RPAREN, "')'");
        n->type = p->cc->ty_bool;
        return n;
    }

    case AT_FETCH_ADD:
    case AT_FETCH_SUB:
        expect(p, TK_COMMA, "','");
        n->rhs = parse_assignment(p);
        expect(p, TK_COMMA, "','");
        (void)parse_assignment(p);      /* memory order */
        expect(p, TK_RPAREN, "')'");
        n->type = vt;
        if (vt->kind == TY_PTR) {
            if (!vt->base || vt->base->size <= 0)
                perrf(p, tok, "atomic pointer arithmetic on an incomplete "
                              "type");
            else
                n->scale = vt->base->size;
        }
        return n;

    case AT_FETCH_OR:
    case AT_FETCH_XOR:
    case AT_FETCH_AND:
        if (!cc_is_integer(vt))
            perrf(p, tok, "atomic bitwise operation requires an integer type");
        expect(p, TK_COMMA, "','");
        n->rhs = parse_assignment(p);
        expect(p, TK_COMMA, "','");
        (void)parse_assignment(p);      /* memory order */
        expect(p, TK_RPAREN, "')'");
        n->type = vt;
        return n;

    default:
        break;
    }

    expect(p, TK_RPAREN, "')'");
    n->type = p->cc->ty_int;
    return n;
}

/* ------------------------------------------------------------------ */
/* ISO C23 <stddef.h> unreachable() and <stdckdint.h> (M10d)           */
/* ------------------------------------------------------------------ */

/* `__minicc_unreachable()` is the builtin behind `unreachable()` from
 * <stddef.h> (ISO C23 7.21.1).  It has type void and compiles to `ud2`. */
static Node *parse_unreachable_builtin(Parser *p, Token *tok)
{
    Node *n;

    advance(p); /* builtin name */
    if (expect(p, TK_LPAREN, "'('")) {
        if (!at(p, TK_RPAREN))
            perrf(p, tok, "'%s' takes no arguments", tok->text);
        expect(p, TK_RPAREN, "')'");
    }
    n = new_node(p, ND_UNREACHABLE, tok);
    n->type = p->cc->ty_void;
    return n;
}

/* ISO C23 7.16.1.4 `va_start(ap)` and the one-argument compiler builtin
 * behind it (M15a).  The first variadic argument lives at
 * [ebp + 8 + fixed_params_stack_bytes]; `p->param_off` already includes the
 * hidden sret pointer slot for aggregate-returning functions and the exact
 * cdecl stack footprint (with the 4-byte minimum slot) of every fixed
 * parameter.  Older two-argument spellings are accepted and the redundant
 * `last` operand is ignored. */
static Node *parse_va_start_builtin(Parser *p, Token *tok)
{
    Node *n;
    Node *ap;

    advance(p); /* builtin name */
    if (!expect(p, TK_LPAREN, "'('"))
        return new_num(p, 0, 0, tok);
    if (!p->func) {
        perrf(p, tok, "'__builtin_va_start' is only valid inside a function");
    } else if (!p->func->type || !p->func->type->is_variadic) {
        perrf(p, tok, "'__builtin_va_start' used in a non-variadic function");
    }

    ap = parse_assignment(p);
    if (accept(p, TK_COMMA)) {
        /* Compatibility with the historical va_start(ap, last) spelling. */
        (void)parse_assignment(p);
    }
    expect(p, TK_RPAREN, "')'");

    n = new_node(p, ND_VA_START, tok);
    n->type = p->cc->ty_void;
    n->lhs = ap;
    n->ival = p->param_off > 0 ? p->param_off : 8;
    return n;
}

/* ISO C23 `__builtin_complex(re, im)` (M15d).  The result is
 * `float _Complex` when both operands have type float, otherwise
 * `double _Complex`. */
static Node *parse_complex_builtin(Parser *p, Token *tok)
{
    Node *n;
    Node *re;
    Node *im;

    advance(p); /* builtin name */
    if (!expect(p, TK_LPAREN, "'('"))
        return new_num(p, 0, 0, tok);
    re = parse_assignment(p);
    expect(p, TK_COMMA, "','");
    im = parse_assignment(p);
    expect(p, TK_RPAREN, "')'");

    n = new_node(p, ND_COMPLEX, tok);
    n->lhs = re;
    n->rhs = im;
    if (re && im && re->type && im->type &&
        re->type->kind == TY_FLOAT && im->type->kind == TY_FLOAT)
        n->type = p->cc->ty_cfloat;
    else
        n->type = p->cc->ty_cdouble;
    if (p->func && n->cx_off == 0)
        n->cx_off = alloc_temp(p, n->type->size, n->type->align);
    return n;
}

/* Standard signed/unsigned integer types accepted by <stdckdint.h>.  Unlike
 * cc_is_integer() this deliberately rejects bool, enum and _BitInt: the ISO
 * C23 macros are specified for the five standard integer ranks only and the
 * runtime helper needs the exact byte width and signedness. */
static int ckd_std_int_type(Type *t)
{
    if (!t)
        return 0;
    switch (t->kind) {
    case TY_CHAR:
    case TY_SHORT:
    case TY_INT:
    case TY_LONG:
    case TY_LLONG:
        return 1;
    default:
        return 0;
    }
}

/* Parse `__c23_ckd_add/sub/mul(R, A, B)` (M10d).  The AST keeps the target
 * type in `cast_ty` and the three operands in lhs (R) / cond (A) / rhs (B);
 * no usual arithmetic conversion is applied to A or B. */
static Node *parse_ckd_builtin(Parser *p, Token *tok)
{
    const char *name = tok->text;
    Node *n;
    Node *r;
    Node *a;
    Node *b;
    Type *pt;
    Type *target;

    advance(p); /* builtin name */
    if (!expect(p, TK_LPAREN, "'('"))
        return new_num(p, 0, 0, tok);

    n = new_node(p, ND_CKD_OP, tok);
    if (strcmp(name, "__c23_ckd_add") == 0)
        n->ckd_op = CKD_ADD;
    else if (strcmp(name, "__c23_ckd_sub") == 0)
        n->ckd_op = CKD_SUB;
    else if (strcmp(name, "__c23_ckd_mul") == 0)
        n->ckd_op = CKD_MUL;
    else {
        perrf(p, tok, "unknown checked-arithmetic builtin '%s'", name);
        n->ckd_op = CKD_ADD;
    }

    r = parse_assignment(p);
    pt = r && r->type ? cc_decay(p->cc, r->type) : NULL;
    if (!pt || pt->kind != TY_PTR || !pt->base) {
        perrf(p, tok, "first argument to '%s' must be a pointer to a "
                      "standard integer type", name);
        target = p->cc->ty_int;
    } else {
        target = pt->base;
        if (target->is_const)
            perrf(p, tok, "first argument to '%s' must not point to a "
                          "const-qualified type", name);
        if (!ckd_std_int_type(target))
            perrf(p, tok, "first argument to '%s' must point to a standard "
                          "integer type (signed/unsigned char, short, int, "
                          "long or long long)", name);
    }

    expect(p, TK_COMMA, "','");
    a = parse_assignment(p);
    if (!ckd_std_int_type(a ? a->type : NULL))
        perrf(p, tok, "second argument to '%s' must have a standard integer "
                      "type", name);

    expect(p, TK_COMMA, "','");
    b = parse_assignment(p);
    if (!ckd_std_int_type(b ? b->type : NULL))
        perrf(p, tok, "third argument to '%s' must have a standard integer "
                      "type", name);

    expect(p, TK_RPAREN, "')'");

    n->lhs = r;
    n->cond = a;
    n->rhs = b;
    n->cast_ty = target;
    n->type = p->cc->ty_bool;
    return n;
}

static Node *parse_primary(Parser *p)
{
    Token *t = cur(p);
    if (at(p, TK_FNUM)) {
        Node *n;
        advance(p);
        n = new_node(p, ND_FNUM, t);
        n->fval = t->fval;
        n->type = t->is_float_lit ? p->cc->ty_float : p->cc->ty_double;
        return n;
    }

    if (at(p, TK_NUM)) {
        advance(p);
        /* ISO C23 wb/uwb bit-precise integer literals (M10c). */
        if (t->bitint_width > 0) {
            Node *n = new_node(p, ND_NUM, t);
            int wi;
            n->ival = t->ival;
            n->uval = (uint64_t)t->ival;
            n->is_unsigned = t->is_unsigned;
            n->type = cc_type_bitint(p->cc, t->bitint_width,
                                     t->is_unsigned);
            n->is_big_lit = 1;
            for (wi = 0; wi < CC_BITINT_MAXWORDS; wi++)
                n->big_words[wi] = t->big_words[wi];
            if (cc_bitint_wide(n->type) && p->func)
                n->bi_off = alloc_temp(p, n->type->size, n->type->align);
            return n;
        }
        /* M8c/M9a: u8'x' / u'x' / U'x' / L'x' character constants carry
         * their encoding's character type. */
        if (t->str_enc == STR_UTF8 || t->str_enc == STR_UTF16 ||
            t->str_enc == STR_UTF32 || t->str_enc == STR_WIDE) {
            Node *n = new_num(p, t->ival, t->is_unsigned, t);
            if (t->str_enc == STR_UTF8)
                n->type = p->cc->ty_uchar;      /* char8_t */
            else if (t->str_enc == STR_UTF16)
                n->type = p->cc->ty_ushort;
            else if (t->str_enc == STR_UTF32)
                n->type = p->cc->ty_uint;
            else
                n->type = p->cc->ty_int;
            return n;
        }
        if (t->is_llong)
            return new_num_ll(p, t->ival, t->is_unsigned, t);
        if (t->is_long) {
            Node *n = new_num(p, t->ival, t->is_unsigned, t);
            n->type = t->is_unsigned ? p->cc->ty_ulong : p->cc->ty_long;
            return n;
        }
        return new_num(p, t->ival, t->is_unsigned, t);
    }

    if (at(p, TK_STR)) {
        StrLit *s = parse_string_literal(p);
        Node *n = new_node(p, ND_STR, t);
        n->strlit = s;
        if (s) {
            int elem = s->elem_size > 0 ? s->elem_size : 1;
            n->type = cc_type_array(p->cc,
                                    str_enc_elem_type(p->cc, s->enc),
                                    s->len / elem);
        } else {
            n->type = p->cc->ty_char;
        }
        return n;
    }

    if (at(p, TK_LPAREN)) {
        Node *e;
        advance(p);
        e = parse_expression(p);
        expect(p, TK_RPAREN, "')'");
        return e;
    }

    if (at(p, TK_IDENT)) {
        char *name = t->text;

        if (strncmp(name, "__c11_atomic_", 13) == 0)
            return parse_atomic_builtin(p, t);

        /* ISO C23 builtins (M10d). */
        if (strcmp(name, "__minicc_unreachable") == 0)
            return parse_unreachable_builtin(p, t);
        if (strncmp(name, "__c23_ckd_", 10) == 0)
            return parse_ckd_builtin(p, t);

        /* ISO C23 one-argument va_start (M15a). */
        if (strcmp(name, "__builtin_va_start") == 0)
            return parse_va_start_builtin(p, t);

        /* ISO C23 complex builtin (M15d). */
        if (strcmp(name, "__builtin_complex") == 0)
            return parse_complex_builtin(p, t);

        /* C23 native boolean constants and nullptr. */
        if (strcmp(name, "true") == 0 || strcmp(name, "false") == 0) {
            Node *n;
            int value = (strcmp(name, "true") == 0);
            advance(p);
            n = new_num(p, value, 0, t);
            n->type = p->cc->ty_bool;
            return n;
        }
        if (strcmp(name, "nullptr") == 0) {
            Node *n;
            advance(p);
            n = new_num(p, 0, 0, t);
            n->type = p->cc->ty_nullptr;
            return n;
        }

        if (strcmp(name, "_Generic") == 0)
            return parse_generic(p);

        if (strcmp(name, "__builtin_offsetof") == 0)
            return parse_offsetof(p, t);

        /* C99 6.4.2.2: __func__ names the enclosing function as a
         * `static const char[]`.  Synthesize an ND_STR whose array length is
         * strlen(name) + 1 so sizeof(__func__) is exact. */
        if (strcmp(name, "__func__") == 0) {
            StrLit *s;
            Node *n;
            const char *fname;
            advance(p);
            if (!p->func) {
                perrf(p, t, "__func__ is only valid inside a function body");
                fname = "";
            } else {
                fname = p->func->name ? p->func->name : "";
            }
            s = (StrLit *)cc_alloc(p->cc, (int)sizeof(StrLit));
            s->data = cc_strdup(p->cc, fname);
            s->len = (int)strlen(fname) + 1;
            s->elem_size = 1;
            s->enc = STR_NONE;
            s->label_id = p->cc->next_str_label++;
            s->next = p->cc->strlits;
            p->cc->strlits = s;
            n = new_node(p, ND_STR, t);
            n->strlit = s;
            n->type = cc_type_array(p->cc, p->cc->ty_char, s->len);
            return n;
        }

        if (is_basic_type_kw(name) || strcmp(name, "const") == 0 ||
            strcmp(name, "_Atomic") == 0) {
            perrf(p, t, "unexpected type keyword in expression");
            advance(p);
            return new_num(p, 0, 0, t);
        }

        {
            Sym *s = find_scoped(p, name);
            if (!s) {
                perrf(p, t, "undefined identifier '%s'", name);
                advance(p);
                return new_num(p, 0, 0, t);
            }
            advance(p);
            if (s->is_deprecated) {
                if (s->deprecated_msg)
                    cc_warn(p->cc, t->file, t->line, t->col,
                            "'%s' is deprecated: %s", name,
                            s->deprecated_msg);
                else
                    cc_warn(p->cc, t->file, t->line, t->col,
                            "'%s' is deprecated", name);
            }
            if (s->kind == SYM_ENUM_CONST) {
                Node *n = new_num(p, s->enum_val,
                                  (s->type && s->type->kind == TY_ENUM &&
                                   s->type->is_unsigned) ? 1 : 0, t);
                if (s->type)
                    n->type = s->type;
                return n;
            }
            if (s->kind == SYM_TYPEDEF) {
                perrf(p, t, "typedef name '%s' used as an expression", name);
                return new_num(p, 0, 0, t);
            }
            return new_var(p, s, t);
        }
    }

    perrf(p, t, "expected an expression");
    if (!at(p, TK_EOF))
        advance(p);
    return new_num(p, 0, 0, t);
}

static int assign_to_type(Parser *p, Node *arg, Type *param, Token *tok)
{
    Type *at;

    if (param->kind == TY_PTR && is_null_const(arg))
        return 1;
    at = cc_decay(p->cc, arg->type);
    if (assign_ok(param, at, arg))
        return 1;
    if (ptr_sign_warn(p, tok, param, at))
        return 1;
    if (is_nullptr_expr(arg) && !nullptr_target_ok(param))
        perrf(p, tok, "cannot implicitly convert 'nullptr' to a "
                      "non-pointer parameter type");
    else
        perrf(p, tok, "incompatible argument type");
    return 0;
}

static Node *parse_postfix_ops(Parser *p, Node *e)
{
    for (;;) {
        Token *t = cur(p);

        if (at(p, TK_LBRACKET)) {
            Node *idx;
            Type *bt;
            Node *n;
            advance(p);
            idx = parse_expression(p);
            expect(p, TK_RBRACKET, "']'");
            bt = cc_decay(p->cc, e->type);
            if (bt->kind != TY_PTR) {
                /* ISO C 6.5.2.1: E1[E2] is (*((E1)+(E2))); either operand may
                 * be the pointer, so `3[arr]` and `(-1)[p]` are valid. */
                Type *it = cc_decay(p->cc, idx->type);
                if (it->kind == TY_PTR) {
                    Node *tmp = e;
                    e = idx;
                    idx = tmp;
                    bt = it;
                }
            }
            if (bt->kind != TY_PTR) {
                perrf(p, t, "subscripted value is not an array or pointer");
                e = new_num(p, 0, 0, t);
                continue;
            }
            if (!cc_is_integer(cc_decay(p->cc, idx->type))) {
                if (cc_is_float(cc_decay(p->cc, idx->type)))
                    perrf(p, t, "array subscript cannot have floating-point type");
                else
                    perrf(p, t, "array subscript is not an integer");
            }
            n = new_node(p, ND_INDEX, t);
            n->lhs = e;
            n->rhs = idx;
            n->type = bt->base ? bt->base : p->cc->ty_int;
            n->scale = bt->base ? bt->base->size : 1;
            if (bt->base && bt->base->is_vla)
                n->scale_off = bt->base->vla_size_off;
            e = n;
            continue;
        }

        if (at(p, TK_LPAREN)) {
            Type *ct = cc_decay(p->cc, e->type);
            Type *ft;
            Node *n;
            Node *head = NULL;
            Node **tail = &head;
            int nargs = 0;

            if (ct->kind != TY_FUNC && !(ct->kind == TY_PTR && ct->base &&
                                         ct->base->kind == TY_FUNC)) {
                perrf(p, t, "called object is not a function");
                ft = cc_type_func(p->cc, p->cc->ty_int, NULL, 0, 1);
            } else {
                ft = ct->kind == TY_FUNC ? ct : ct->base;
            }

            advance(p);
            if (!at(p, TK_RPAREN)) {
                for (;;) {
                    Node *arg = parse_assignment(p);
                    Node *emit = arg;
                    if (ft->nparams > 0 && nargs < ft->nparams) {
                        Type *pt = ft->params[nargs];
                        assign_to_type(p, arg, pt, t);
                        /* ISO C23 _Complex: convert a real argument (or a
                         * complex argument of the other precision) into the
                         * parameter type so the ABI bytes are exact (M15d). */
                        if (pt && cc_is_complex(pt) &&
                            (!arg->type || arg->type->kind != pt->kind)) {
                            arg = make_cast_node(p, arg, pt, t);
                            emit = arg;
                        }
                    } else if (!ft->is_variadic) {
                        perrf(p, t, "too many arguments to function");
                    } else {
                        /* Default argument promotions (C99 6.5.2.2): a float
                         * passed through "..." (or an unprototyped call)
                         * becomes a double, so printf("%f", f) pushes an
                         * 8-byte value. */
                        Type *at = cc_decay(p->cc, arg->type);
                        if (at && at->kind == TY_FLOAT) {
                            Node *cast = new_node(p, ND_CAST, t);
                            cast->lhs = arg;
                            cast->cast_ty = p->cc->ty_double;
                            cast->type = p->cc->ty_double;
                            emit = cast;
                        }
                    }
                    *tail = emit;
                    tail = &emit->next;
                    nargs++;
                    if (accept(p, TK_COMMA))
                        continue;
                    break;
                }
            }
            expect(p, TK_RPAREN, "')'");
            if (ft->nparams > nargs && !ft->is_variadic)
                perrf(p, t, "too few arguments to function");

            n = new_node(p, ND_CALL, t);
            n->lhs = e;
            n->args = head;
            n->type = ft->base ? ft->base : p->cc->ty_int;
            /* M7a: a struct/union result is built in a caller-owned
             * temporary.  Give every call site its own frame slot so
             * nested calls such as add_pt(make_pt(1,2), make_pt(3,4))
             * never clobber each other.  The hidden sret pointer is
             * passed as cdecl argument 0. */
            if (p->func && n->type &&
                (n->type->kind == TY_STRUCT || n->type->kind == TY_UNION ||
                 cc_bitint_wide(n->type) || cc_is_complex(n->type)))
                n->sret_off = alloc_temp(p, cc_align_up(n->type->size, 4), 4);
            e = n;
            continue;
        }

        if (at(p, TK_DOT) || at(p, TK_ARROW)) {
            int arrow = at(p, TK_ARROW);
            Type *st;
            char *name;
            Member *m;
            Node *n;

            advance(p);
            name = expect_ident(p, "member name");
            if (!name)
                return e;

            if (arrow) {
                st = cc_decay(p->cc, e->type);
                if (st->kind != TY_PTR || !st->base ||
                    (st->base->kind != TY_STRUCT &&
                     st->base->kind != TY_UNION)) {
                    perrf(p, t, "-> requires a pointer to struct or union");
                    return e;
                }
                st = st->base;
            } else {
                st = e->type;
                if (st->kind != TY_STRUCT && st->kind != TY_UNION) {
                    perrf(p, t, ". requires a struct or union operand");
                    return e;
                }
            }

            m = member_resolve(p, st, name, t, NULL, NULL);
            if (!m)
                return e;
            n = new_node(p, ND_MEMBER, t);
            n->lhs = e;
            n->member = m;
            n->name = name;
            n->type = st->is_const
                          ? cc_type_qual(p->cc, m->type, 1)
                          : m->type;
            /* A bit-field expression carries its declared width so that the
             * integer promotions (ISO C 6.3.1.1) can see it.  The load/store
             * paths keep using `n->member` for masking and extension. */
            if (m->is_bitfield && n->type) {
                Type *bt = (Type *)cc_alloc(p->cc, (int)sizeof(Type));
                *bt = *n->type;
                bt->bitfield_width = m->bit_width;
                n->type = bt;
            }
            e = n;
            continue;
        }

        if (at(p, TK_INC) || at(p, TK_DEC)) {
            Op op = at(p, TK_INC) ? OP_POST_INC : OP_POST_DEC;
            if (!is_modifiable(e))
                perrf(p, t, "postfix ++/-- requires a modifiable lvalue");
            advance(p);
            e = make_unary(p, op, e, t);
            continue;
        }

        break;
    }
    return e;
}

static Node *parse_postfix(Parser *p)
{
    return parse_postfix_ops(p, parse_primary(p));
}

static int is_bitfield_lvalue(Node *n)
{
    return n && n->kind == ND_MEMBER && n->member && n->member->is_bitfield;
}

static Node *parse_unary(Parser *p)
{
    Token *t = cur(p);
    if (at(p, TK_INC) || at(p, TK_DEC)) {
        Op op = at(p, TK_INC) ? OP_PRE_INC : OP_PRE_DEC;
        Node *operand;
        advance(p);
        operand = parse_unary(p);
        return make_unary(p, op, operand, t);
    }

    if (at(p, TK_AMP) || at(p, TK_STAR) || at(p, TK_PLUS) ||
        at(p, TK_MINUS) || at(p, TK_BANG) || at(p, TK_TILDE)) {
        Op op = OP_NONE;
        Node *operand;
        switch (t->kind) {
        case TK_AMP: op = OP_ADDR; break;
        case TK_STAR: op = OP_DEREF; break;
        case TK_PLUS: op = OP_POS; break;
        case TK_MINUS: op = OP_NEG; break;
        case TK_BANG: op = OP_NOT; break;
        case TK_TILDE: op = OP_BITNOT; break;
        default: break;
        }
        advance(p);
        /* C11 6.5.3: unary operators take a cast-expression, so patterns
         * such as va_arg's `*(type *)(...)` must parse the cast here. */
        operand = parse_cast(p);
        if (op == OP_ADDR && is_bitfield_lvalue(operand))
            perrf(p, t, "cannot take the address of a bit-field");
        return make_unary(p, op, operand, t);
    }

    if (at_kw(p, "__real__") || at_kw(p, "__imag__")) {
        int is_imag = at_kw(p, "__imag__");
        Node *operand;
        Node *n;
        Type *ot;

        advance(p);
        operand = parse_cast(p);
        n = new_node(p, ND_UN, t);
        n->op = is_imag ? OP_IMAG : OP_REAL;
        n->lhs = operand;
        ot = operand ? operand->type : NULL;
        if (cc_is_complex(ot))
            n->type = (ot->kind == TY_CFLOAT) ? p->cc->ty_float
                                              : p->cc->ty_double;
        else
            n->type = ot ? ot : p->cc->ty_int;
        return n;
    }

    if (at_kw(p, "sizeof") || at_kw(p, "_Alignof") ||
        at_kw(p, "alignof") || at_kw(p, "__alignof__")) {
        int is_align = !at_kw(p, "sizeof");
        long size = 0;
        advance(p);
        if (at(p, TK_LPAREN) && is_type_name_start(p, peek(p, 1))) {
            Type *ty;
            advance(p);
            ty = parse_type_name(p);
            expect(p, TK_RPAREN, "')'");
            if (!ty || ty->kind == TY_FUNC) {
                perrf(p, t, is_align
                                ? "invalid application of _Alignof to a "
                                  "function type"
                                : "invalid type in sizeof");
                size = 0;
            } else if (ty->kind == TY_VOID) {
                perrf(p, t, is_align
                                ? "invalid application of _Alignof to a "
                                  "void type"
                                : "invalid type in sizeof");
                size = 0;
            } else if (!ty->is_complete) {
                perrf(p, t, is_align
                                ? "invalid application of _Alignof to an "
                                  "incomplete type"
                                : "invalid type in sizeof");
                size = 0;
            } else if (!is_align && ty->is_vla) {
                /* C99: the size of a VLA type is a run-time value. */
                Node *sz = new_node(p, ND_SIZEOF, t); sz->cast_ty = ty; sz->type = p->cc->ty_uint;
                return sz;
            } else {
                size = is_align ? cc_type_align(ty) : cc_type_size(ty);
            }
        } else {
            Node *e = parse_unary(p);
            Type *ty = e->type;
            if (is_bitfield_lvalue(e)) {
                perrf(p, t, is_align
                                ? "invalid application of _Alignof to a "
                                  "bit-field"
                                : "invalid application of sizeof to a "
                                  "bit-field");
                size = 0;
            } else if (!ty || ty->kind == TY_FUNC) {
                perrf(p, t, is_align
                                ? "invalid application of _Alignof to a "
                                  "function type"
                                : "invalid operand to sizeof");
                size = 0;
            } else if (ty->kind == TY_VOID) {
                perrf(p, t, is_align
                                ? "invalid application of _Alignof to a "
                                  "void type"
                                : "invalid operand to sizeof");
                size = 0;
            } else if (!ty->is_complete) {
                perrf(p, t, is_align
                                ? "invalid application of _Alignof to an "
                                  "incomplete type"
                                : "invalid operand to sizeof");
                size = 0;
            } else if (!is_align && ty->is_vla) {
                /* sizeof(vla) / sizeof(m[0]) / sizeof(*row): read the size
                 * cached when the VLA dimension was evaluated. */
                Node *sz = new_node(p, ND_SIZEOF, t); sz->cast_ty = ty; sz->type = p->cc->ty_uint;
                return sz;
            } else {
                size = is_align ? cc_type_align(ty) : cc_type_size(ty);
            }
        }
        return new_num(p, size, 1, t);
    }

    return parse_postfix(p);
}

/* ISO C23 6.5.3.6 storage-class specifiers accepted in a compound literal. */
static int is_compound_storage_token(Token *t)
{
    if (!t || t->kind != TK_IDENT)
        return 0;
    return strcmp(t->text, "static") == 0 ||
           strcmp(t->text, "constexpr") == 0 ||
           strcmp(t->text, "register") == 0 ||
           strcmp(t->text, "_Thread_local") == 0 ||
           strcmp(t->text, "thread_local") == 0;
}

/* Build `(type-name)operand` after the type and ')' have been consumed. */
static Node *parse_cast_operand(Parser *p, Token *t, Type *ty)
{
    Node *operand = parse_cast(p);
    Node *n = new_node(p, ND_CAST, t);

    n->cast_ty = ty;
    n->type = ty;
    n->lhs = operand;
    if (ty->kind != TY_VOID) {
        Type *ot = cc_decay(p->cc, operand->type);
        if (ty->kind == TY_STRUCT || ty->kind == TY_UNION ||
            ot->kind == TY_STRUCT || ot->kind == TY_UNION) {
            if (!type_compat(ty, ot))
                perrf(p, t, "invalid struct/union cast");
        } else if (!cc_is_scalar(ty) || !cc_is_scalar(ot)) {
            perrf(p, t, "invalid cast");
        }
    }
    return n;
}

static Node *parse_cast_raw(Parser *p)
{
    if (at(p, TK_LPAREN)) {
        /* A leading storage-class specifier is only legal in a C23 compound
         * literal: `(static int){0}` is valid, while `(static int)x` is not a
         * cast at all.  Look ahead past the specifier list first so ordinary
         * casts keep their exact old behaviour. */
        if (is_compound_storage_token(peek(p, 1))) {
            Token *t = cur(p);
            Type *ty;
            int force_static = 0;
            int is_constexpr = 0;

            advance(p); /* '(' */
            while (is_compound_storage_token(cur(p))) {
                Token *st = cur(p);
                if (strcmp(st->text, "static") == 0 ||
                    strcmp(st->text, "_Thread_local") == 0 ||
                    strcmp(st->text, "thread_local") == 0)
                    force_static = 1;
                else if (strcmp(st->text, "constexpr") == 0) {
                    is_constexpr = 1;
                    force_static = 1;
                }
                /* `register` is accepted but does not change storage. */
                advance(p);
            }
            if (!is_type_name_start(p, cur(p))) {
                perrf(p, t, "expected a type name after a storage-class "
                            "specifier in a compound literal");
                ty = p->cc->ty_int;
            } else {
                ty = parse_type_name(p);
            }
            expect(p, TK_RPAREN, "')'");
            if (at(p, TK_LBRACE))
                return parse_postfix_ops(
                    p, parse_compound_literal(p, ty, t, force_static,
                                              is_constexpr));
            perrf(p, t, "a storage-class specifier is only allowed in a "
                        "compound literal, not in a cast");
            return parse_cast_operand(p, t, ty);
        }

        if (is_type_name_start(p, peek(p, 1))) {
            Token *t = cur(p);
            Type *ty;
            advance(p);
            ty = parse_type_name(p);
            expect(p, TK_RPAREN, "')'");
            /* C99 6.5.2.5: `(type-name){...}` is a compound literal, a postfix
             * expression, so any `.member`, `[i]` or call suffix belongs to it
             * rather than to an enclosing cast. */
            if (at(p, TK_LBRACE))
                return parse_postfix_ops(
                    p, parse_compound_literal(p, ty, t, 0, 0));
            return parse_cast_operand(p, t, ty);
        }
    }
    return parse_unary(p);
}

static Node *parse_cast(Parser *p)
{
    Node *n = parse_cast_raw(p);
    if (p->func && n && n->kind == ND_CAST && n->type &&
        cc_bitint_wide(n->type) && n->bi_off == 0)
        n->bi_off = alloc_temp(p, n->type->size, n->type->align);
    if (p->func && n && n->kind == ND_CAST)
        cx_alloc_result(p, n);
    return n;
}

static Node *parse_mul(Parser *p)
{
    Node *e = parse_cast(p);
    for (;;) {
        Token *t = cur(p);
        Op op;
        if (at(p, TK_STAR)) op = OP_MUL;
        else if (at(p, TK_SLASH)) op = OP_DIV;
        else if (at(p, TK_PERCENT)) op = OP_MOD;
        else return e;
        advance(p);
        e = make_bin(p, op, e, parse_cast(p), t);
    }
}

static Node *parse_add(Parser *p)
{
    Node *e = parse_mul(p);
    for (;;) {
        Token *t = cur(p);
        Op op;
        if (at(p, TK_PLUS)) op = OP_ADD;
        else if (at(p, TK_MINUS)) op = OP_SUB;
        else return e;
        advance(p);
        e = make_bin(p, op, e, parse_mul(p), t);
    }
}

static Node *parse_shift(Parser *p)
{
    Node *e = parse_add(p);
    for (;;) {
        Token *t = cur(p);
        Op op;
        if (at(p, TK_SHL)) op = OP_SHL;
        else if (at(p, TK_SHR)) op = OP_SHR;
        else return e;
        advance(p);
        e = make_bin(p, op, e, parse_add(p), t);
    }
}

static Node *parse_rel(Parser *p)
{
    Node *e = parse_shift(p);
    for (;;) {
        Token *t = cur(p);
        Op op;
        if (at(p, TK_LT)) op = OP_LT;
        else if (at(p, TK_LE)) op = OP_LE;
        else if (at(p, TK_GT)) op = OP_GT;
        else if (at(p, TK_GE)) op = OP_GE;
        else return e;
        advance(p);
        e = make_bin(p, op, e, parse_shift(p), t);
    }
}

static Node *parse_eq(Parser *p)
{
    Node *e = parse_rel(p);
    for (;;) {
        Token *t = cur(p);
        Op op;
        if (at(p, TK_EQ)) op = OP_EQ;
        else if (at(p, TK_NE)) op = OP_NE;
        else return e;
        advance(p);
        e = make_bin(p, op, e, parse_rel(p), t);
    }
}

static Node *parse_band(Parser *p)
{
    Node *e = parse_eq(p);
    while (at(p, TK_AMP)) {
        Token *t = advance(p);
        e = make_bin(p, OP_AND, e, parse_eq(p), t);
    }
    return e;
}

static Node *parse_bxor(Parser *p)
{
    Node *e = parse_band(p);
    while (at(p, TK_CARET)) {
        Token *t = advance(p);
        e = make_bin(p, OP_XOR, e, parse_band(p), t);
    }
    return e;
}

static Node *parse_bor(Parser *p)
{
    Node *e = parse_bxor(p);
    while (at(p, TK_PIPE)) {
        Token *t = advance(p);
        e = make_bin(p, OP_OR, e, parse_bxor(p), t);
    }
    return e;
}

static Node *parse_land(Parser *p)
{
    Node *e = parse_bor(p);
    while (at(p, TK_LAND)) {
        Token *t = advance(p);
        e = make_bin(p, OP_LAND, e, parse_bor(p), t);
    }
    return e;
}

static Node *parse_lor(Parser *p)
{
    Node *e = parse_land(p);
    while (at(p, TK_LOR)) {
        Token *t = advance(p);
        e = make_bin(p, OP_LOR, e, parse_land(p), t);
    }
    return e;
}

static Node *parse_conditional_raw(Parser *p)
{
    Node *cond = parse_lor(p);

    if (at(p, TK_QUESTION)) {
        Token *t = advance(p);
        Node *then = parse_expression(p);
        Node *els;
        Node *n;
        Type *a;
        Type *b;
        Type *rt = NULL;

        expect(p, TK_COLON, "':'");
        els = parse_conditional(p);
        a = cc_decay(p->cc, then->type);
        b = cc_decay(p->cc, els->type);

        if (a->kind == TY_VOID && b->kind == TY_VOID)
            rt = p->cc->ty_void;
        else if (cc_is_arith(a) && cc_is_arith(b))
            rt = usual_arith(p->cc, a, b);
        else if (a->kind == TY_PTR && b->kind == TY_PTR) {
            if (ptr_compat(a, b)) {
                Type *ab = a->base;
                Type *bb = b->base;
                int want_const = (ab && ab->is_const) ||
                                 (bb && bb->is_const);

                if ((ab && ab->kind == TY_VOID) ||
                    (bb && bb->kind == TY_VOID)) {
                    /* C11 6.5.15p6: a pointer to void combined with any
                     * object pointer yields a pointer to void carrying the
                     * union of both pointed-to qualifiers. */
                    Type *vt = (ab && ab->kind == TY_VOID) ? ab : bb;
                    if (want_const)
                        vt = cc_type_qual(p->cc, vt, 1);
                    rt = cc_type_ptr(p->cc, vt);
                } else if (want_const &&
                           (!(ab && ab->is_const) || !(bb && bb->is_const))) {
                    /* Composite type takes the const qualifier of either
                     * operand (C11 6.5.15p6, "appropriately qualified"). */
                    Type *src = (ab && ab->is_const) ? a : b;
                    rt = cc_type_ptr(
                        p->cc, cc_type_qual(p->cc, src->base, 1));
                } else {
                    rt = b;
                }
            } else if (ptr_sign_warn(p, t, a, b)) {
                rt = a;
            } else
                perrf(p, t, "incompatible pointer types in conditional");
        } else if (a->kind == TY_NULLPTR && b->kind == TY_NULLPTR) {
            rt = p->cc->ty_nullptr;
        } else if (a->kind == TY_PTR && is_null_const(els))
            rt = a;
        else if (b->kind == TY_PTR && is_null_const(then))
            rt = b;
        else if (a->kind == TY_NULLPTR && is_null_const(els))
            rt = p->cc->ty_nullptr;
        else if (b->kind == TY_NULLPTR && is_null_const(then))
            rt = p->cc->ty_nullptr;
        else if (a->kind == TY_STRUCT && type_compat(a, b))
            rt = a;
        else
            perrf(p, t, "incompatible operand types in conditional");

        n = new_node(p, ND_COND, t);
        n->cond = cond;
        n->then = then;
        n->els = els;
        n->type = rt ? rt : p->cc->ty_int;
        return n;
    }
    return cond;
}

static Node *parse_conditional(Parser *p)
{
    Node *n = parse_conditional_raw(p);
    if (p->func && n && n->kind == ND_COND && n->type &&
        cc_bitint_wide(n->type) && n->bi_off == 0)
        n->bi_off = alloc_temp(p, n->type->size, n->type->align);
    if (p->func && n && n->kind == ND_COND)
        cx_alloc_result(p, n);
    return n;
}

static Op token_assign_op(TokKind k)
{
    switch (k) {
    case TK_ASSIGN: return OP_ASSIGN;
    case TK_ADD_ASSIGN: return OP_ADD_ASSIGN;
    case TK_SUB_ASSIGN: return OP_SUB_ASSIGN;
    case TK_MUL_ASSIGN: return OP_MUL_ASSIGN;
    case TK_DIV_ASSIGN: return OP_DIV_ASSIGN;
    case TK_MOD_ASSIGN: return OP_MOD_ASSIGN;
    case TK_AND_ASSIGN: return OP_AND_ASSIGN;
    case TK_OR_ASSIGN: return OP_OR_ASSIGN;
    case TK_XOR_ASSIGN: return OP_XOR_ASSIGN;
    case TK_SHL_ASSIGN: return OP_SHL_ASSIGN;
    case TK_SHR_ASSIGN: return OP_SHR_ASSIGN;
    default: return OP_NONE;
    }
}

static Node *parse_assignment(Parser *p)
{
    Node *lhs = parse_conditional(p);
    Op op = token_assign_op(cur(p)->kind);

    if (op != OP_NONE) {
        Token *t = advance(p);
        Node *rhs = parse_assignment(p);
        return make_assign(p, op, lhs, rhs, t);
    }
    return lhs;
}

static Node *parse_expression(Parser *p)
{
    Node *e = parse_assignment(p);
    while (at(p, TK_COMMA)) {
        Token *t = advance(p);
        Node *r = parse_assignment(p);
        Node *n = new_node(p, ND_COMMA, t);
        n->lhs = e;
        n->rhs = r;
        n->type = r->type;
        e = n;
    }
    return e;
}

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

static void check_cond(Parser *p, Node *e, Token *t, const char *what)
{
    if (!e)
        return;
    if (!cc_is_scalar(cc_decay(p->cc, e->type)))
        perrf(p, t, "%s requires a scalar condition", what);
}

static void add_label(Parser *p, Node *n)
{
    Node *it;
    for (it = p->labels; it; it = it->link) {
        if (it->name && n->name && strcmp(it->name, n->name) == 0)
            cc_error(p->cc, n->file, n->line, n->col,
                     "duplicate label '%s'", n->name);
    }
    n->link = p->labels;
    p->labels = n;
}

static void add_goto(Parser *p, Node *n)
{
    n->link = p->gotos;
    p->gotos = n;
}

/* C23 6.8.1: the body of a label may be a declaration, and a label may sit
 * directly before the closing '}' of a compound statement.  A declaration
 * list is wrapped in a synthetic block so codegen visits every declarator. */
static Node *parse_labeled_item(Parser *p)
{
    Token *t = cur(p);

    if (at_attr_prefix(p) ? attrs_then_declspec(p)
                          : is_declspec_start(p, cur(p))) {
        Node *list = parse_local_decl(p);
        if (!list)
            return new_node(p, ND_NULL, t);
        if (list->next) {
            Node *b = new_node(p, ND_BLOCK, t);
            b->body = list;
            return b;
        }
        return list;
    }
    if (at(p, TK_RBRACE))
        return new_node(p, ND_NULL, t);
    return parse_statement(p);
}

/* C23 6.7.12 [[nodiscard]]: warn only when a call result is discarded by an
 * expression statement.  `(void)f()` produces a cast node and is silent. */
static void warn_nodiscard_call(Parser *p, Node *e, Token *t)
{
    Sym *s = NULL;

    if (!e || e->kind != ND_CALL)
        return;
    if (e->lhs && e->lhs->kind == ND_VAR && e->lhs->sym &&
        e->lhs->sym->kind == SYM_FUNC && e->lhs->sym->is_nodiscard)
        s = e->lhs->sym;
    if (s) {
        if (s->nodiscard_msg)
            cc_warn(p->cc, t->file, t->line, t->col,
                    "ignoring return value of '%s' declared with attribute "
                    "'nodiscard': %s",
                    s->name ? s->name : "?", s->nodiscard_msg);
        else
            cc_warn(p->cc, t->file, t->line, t->col,
                    "ignoring return value of '%s' declared with attribute "
                    "'nodiscard'",
                    s->name ? s->name : "?");
        return;
    }
    if (e->type && e->type->is_nodiscard)
        cc_warn(p->cc, t->file, t->line, t->col,
                "ignoring return value declared with attribute "
                "'nodiscard'");
}

/* M17b/M19a: decode the concatenated string-literal template of an inline
 * `__asm__` statement without registering a .rodata StrLit.  The raw bytes
 * (including `%%`, `%0`, `%[name]`, ...) are preserved: asm_x86.c expands
 * them according to the extended/basic and AT&T/Intel dialect rules. */
static char *parse_asm_template(Parser *p)
{
    Buf units;
    Buf out;
    int elem = 1;

    buf_init(&units);
    while (at(p, TK_STR))
        lit_units_append(&units, advance(p));
    if (units.len == 0) {
        perrf(p, cur(p), "expected an inline assembly string template");
        buf_free(&units);
        return NULL;
    }
    buf_init(&out);
    lit_units_encode(&units, STR_NONE, &elem, &out);
    buf_free(&units);
    {
        char *s = cc_strndup(p->cc, out.data ? out.data : "", out.len);
        buf_free(&out);
        return s;
    }
}

/* M19a: classify one GCC constraint string into the operand's memory /
 * immediate / read-write shape. */
static void asm_classify_constraint(AsmOperand *op)
{
    const char *c;
    int has_reg = 0;
    int has_mem = 0;
    int has_imm = 0;

    for (c = op->cons; *c; c++) {
        switch (*c) {
        case 'a': case 'b': case 'c': case 'd':
        case 'S': case 'D': case 'r': case 'q':
        case 'g': case 'A': case 'R': case 'Q':
        case 'x': case 'f': case 't': case 'u': case 'y':
            has_reg = 1;
            break;
        case 'm': case 'o': case 'V':
            has_mem = 1;
            break;
        case 'i': case 'n': case 'I': case 'J': case 'K':
        case 'M': case 'N': case 'e': case 'Z': case 's':
            has_imm = 1;
            break;
        default:
            break;
        }
    }
    op->is_imm = has_imm && !has_reg && !has_mem;
    op->is_mem = has_mem && !has_reg;
}

/* M19a: remember a compile-time immediate value or an address-of-global
 * symbol for `%cN` / `%iN` template expansion. */
static void asm_note_imm(Parser *p, AsmOperand *op)
{
    int64_t v = 0;
    int uns = 0;
    Node *e = op->expr;

    op->imm_val = 0;
    op->imm_sym = NULL;
    op->imm_has_val = 0;
    if (!e)
        return;
    if (e->kind == ND_UN && e->op == OP_ADDR && e->lhs &&
        e->lhs->kind == ND_VAR && e->lhs->sym && !e->lhs->sym->is_local) {
        op->imm_sym = e->lhs->sym;
        return;
    }
    if (cc_eval_const(p->cc, e, &v, &uns)) {
        op->imm_val = v;
        op->imm_has_val = 1;
        return;
    }
    if (e->kind == ND_UN && e->op == OP_ADDR)
        e = e->lhs;
    if (e && e->kind == ND_VAR && e->sym && !e->sym->is_local &&
        (e->sym->kind == SYM_FUNC ||
         (e->type && e->type->kind == TY_ARRAY)))
        op->imm_sym = e->sym;
}

/* M19a: `[name]` before the constraint string. */
static void parse_asm_operand_name(Parser *p, AsmOperand *op)
{
    int i = 0;

    if (!at(p, TK_LBRACKET))
        return;
    advance(p);
    if (at(p, TK_IDENT)) {
        Token *nt = advance(p);
        while (nt->text && nt->text[i] && i < (int)sizeof(op->name) - 1) {
            op->name[i] = nt->text[i];
            i++;
        }
    } else {
        perrf(p, cur(p), "expected an operand name after '['");
    }
    op->name[i] = 0;
    expect(p, TK_RBRACKET, "']'");
}

/* M19a: resolve `[name]` matching constraints against operands parsed so far. */
static int asm_find_named_op(Node *n, const char *name)
{
    int i;

    for (i = 0; i < n->asm_nops; i++) {
        if (n->asm_ops[i].name[0] && strcmp(n->asm_ops[i].name, name) == 0)
            return i;
    }
    return -1;
}

/* M19a: `"constraint"(expression), ...` inside one asm operand section. */
static void parse_asm_operand_list(Parser *p, Node *n, int is_out)
{
    while (at(p, TK_STR) || at(p, TK_LBRACKET)) {
        Token *ct;
        AsmOperand *op;
        const char *c;
        int i;

        if (n->asm_nops >= 30) {
            perrf(p, cur(p), "too many inline assembly operands (max 30)");
            break;
        }
        op = &n->asm_ops[n->asm_nops];
        memset(op, 0, sizeof(*op));
        op->is_out = is_out;
        op->match_op = -1;
        op->reg = -1;
        op->reg_hi = -1;
        op->slot_hi = -1;
        parse_asm_operand_name(p, op);
        if (!at(p, TK_STR)) {
            perrf(p, cur(p), "expected an inline assembly constraint string");
            break;
        }
        ct = advance(p);
        for (i = 0; i < (int)sizeof(op->cons) - 1 && ct->text && ct->text[i];
             i++)
            op->cons[i] = ct->text[i];
        op->cons[i] = 0;

        c = op->cons;
        while (*c == '=' || *c == '+' || *c == '&') {
            if (*c == '=')
                op->is_out = 1;
            if (*c == '+') {
                op->is_out = 1;
                op->is_rw = 1;
            }
            if (*c == '&')
                op->is_earlyclobber = 1;
            c++;
        }
        if (*c >= '0' && *c <= '9')
            op->match_op = *c - '0';
        else if (*c == '[') {
            char mn[32];
            int k = 0;
            c++;
            while (*c && *c != ']' && k < (int)sizeof(mn) - 1)
                mn[k++] = *c++;
            mn[k] = 0;
            op->match_op = asm_find_named_op(n, mn);
            if (op->match_op < 0)
                perrf(p, ct, "unknown inline assembly operand name '%s'", mn);
        }
        asm_classify_constraint(op);

        if (!expect(p, TK_LPAREN, "'('"))
            break;
        op->expr = parse_assignment(p);
        expect(p, TK_RPAREN, "')'");
        if (op->expr &&
            (op->is_out || op->is_mem) && !is_lvalue(op->expr))
            perrf(p, ct, "inline assembly operand is not an lvalue");
        op->width = (op->expr && op->expr->type) ? op->expr->type->size : 4;
        if (op->width != 8)
            op->width = (op->width >= 1 && op->width <= 4) ? op->width : 4;
        op->slot = alloc_temp(p, 4, 4);
        if (op->width == 8)
            op->slot_hi = alloc_temp(p, 4, 4);
        asm_note_imm(p, op);
        n->asm_nops++;
        if (op->is_out)
            n->asm_nouts++;
        if (!accept(p, TK_COMMA))
            break;
    }
}

/* M19a: map one clobber spelling to an asm_clobber_mask bit. */
static int asm_clobber_bit(const char *s)
{
    char b[24];
    int i = 0;

    if (!s)
        return -1;
    if (*s == '%')
        s++;
    while (*s && *s != '(' && i < (int)sizeof(b) - 1) {
        char ch = *s++;
        if (ch >= 'A' && ch <= 'Z')
            ch = (char)(ch - 'A' + 'a');
        b[i++] = ch;
    }
    /* Keep a trailing "(...)" off `st(0)`..`st(7)`. */
    b[i] = 0;
    if (strcmp(b, "eax") == 0 || strcmp(b, "ax") == 0 ||
        strcmp(b, "al") == 0 || strcmp(b, "ah") == 0)
        return 0;
    if (strcmp(b, "ecx") == 0 || strcmp(b, "cx") == 0 ||
        strcmp(b, "cl") == 0 || strcmp(b, "ch") == 0)
        return 1;
    if (strcmp(b, "edx") == 0 || strcmp(b, "dx") == 0 ||
        strcmp(b, "dl") == 0 || strcmp(b, "dh") == 0)
        return 2;
    if (strcmp(b, "ebx") == 0 || strcmp(b, "bx") == 0 ||
        strcmp(b, "bl") == 0 || strcmp(b, "bh") == 0)
        return 3;
    if (strcmp(b, "esp") == 0 || strcmp(b, "sp") == 0)
        return 4;
    if (strcmp(b, "ebp") == 0 || strcmp(b, "bp") == 0)
        return 5;
    if (strcmp(b, "esi") == 0 || strcmp(b, "si") == 0)
        return 6;
    if (strcmp(b, "edi") == 0 || strcmp(b, "di") == 0)
        return 7;
    if (strcmp(b, "cc") == 0 || strcmp(b, "flags") == 0 ||
        strcmp(b, "eflags") == 0)
        return 8;
    if (strcmp(b, "memory") == 0)
        return 9;
    if (strcmp(b, "st") == 0)
        return 10;
    return -1;
}

static void asm_add_clobbers(Node *n, const char *s)
{
    while (s && *s) {
        char one[32];
        int k = 0;
        int bit;

        while (*s == ',' || *s == ' ' || *s == '\t' || *s == '\n')
            s++;
        if (!*s)
            break;
        while (*s && *s != ',' && *s != ' ' && *s != '\t' && *s != '\n' &&
               k < (int)sizeof(one) - 1)
            one[k++] = *s++;
        one[k] = 0;
        bit = asm_clobber_bit(one);
        if (bit >= 0)
            n->asm_clobber_mask |= 1u << bit;
    }
}

/* M17b/M19a: GNU extended inline assembly statement.  Basic `__asm__("...")`
 * declaration annotations keep using skip_attributes() and are untouched. */
static Node *parse_asm_statement(Parser *p)
{
    Token *t = cur(p);
    Node *n;
    int is_volatile = 0;
    int is_goto = 0;

    advance(p);                 /* __asm__ / __asm / asm */
    for (;;) {
        if (at_kw(p, "__volatile__") || at_kw(p, "volatile")) {
            advance(p);
            is_volatile = 1;
        } else if (at_kw(p, "__inline__") || at_kw(p, "inline")) {
            advance(p);
        } else if (at_kw(p, "goto")) {
            advance(p);
            is_goto = 1;
        } else {
            break;
        }
    }
    if (!expect(p, TK_LPAREN, "'('"))
        return new_node(p, ND_NULL, t);
    n = new_node(p, ND_ASM, t);
    n->asm_ops = (AsmOperand *)cc_alloc(p->cc,
                                        (int)sizeof(AsmOperand) * 30);
    n->asm_goto_labels = (char **)cc_alloc(p->cc,
                                           (int)sizeof(char *) * 30);
    n->asm_dialect = -1;
    n->asm_is_volatile = is_volatile ? 1u : 0u;
    n->asm_is_goto = is_goto ? 1u : 0u;
    n->asm_text = parse_asm_template(p);
    if (accept(p, TK_COLON)) {
        n->asm_extended = 1;
        if (!at(p, TK_COLON) && !at(p, TK_RPAREN) && !at(p, TK_SEMI))
            parse_asm_operand_list(p, n, 1);
        if (accept(p, TK_COLON)) {
            if (!at(p, TK_COLON) && !at(p, TK_RPAREN) && !at(p, TK_SEMI))
                parse_asm_operand_list(p, n, 0);
            if (accept(p, TK_COLON)) {
                while (at(p, TK_STR)) {         /* clobber list */
                    Token *ct = advance(p);
                    asm_add_clobbers(n, ct->text);
                    if (!accept(p, TK_COMMA))
                        break;
                }
                if (n->asm_is_goto && accept(p, TK_COLON)) {
                    while (at(p, TK_IDENT)) {
                        Token *lt = advance(p);
                        if (n->asm_ngoto < 30) {
                            Node *g;
                            n->asm_goto_labels[n->asm_ngoto++] = lt->text;
                            g = new_node(p, ND_GOTO, lt);
                            g->name = lt->text;
                            add_goto(p, g);
                        }
                        if (!accept(p, TK_COMMA))
                            break;
                    }
                }
            }
        }
    }
    expect(p, TK_RPAREN, "')'");
    expect(p, TK_SEMI, "';'");
    return n;
}


static Node *parse_statement(Parser *p)
{
    Token *t = cur(p);

    if (at_kw(p, "__asm__") || at_kw(p, "__asm") || at_kw(p, "asm")) {
        Token *nx = peek(p, 1);
        if (nx->kind == TK_LPAREN ||
            (nx->kind == TK_IDENT &&
             (strcmp(nx->text, "volatile") == 0 ||
              strcmp(nx->text, "__volatile__") == 0 ||
              strcmp(nx->text, "inline") == 0 ||
              strcmp(nx->text, "__inline__") == 0 ||
              strcmp(nx->text, "goto") == 0)))
            return parse_asm_statement(p);
    }

    if (at_attr_prefix(p)) {
        Attrs attrs;
        memset(&attrs, 0, sizeof(attrs));
        parse_attributes(p, &attrs);
        if (accept(p, TK_SEMI))
            return new_node(p, ND_NULL, t);
        if (is_declspec_start(p, cur(p)))
            return parse_local_decl(p);
        return parse_statement(p);
    }

    if (at(p, TK_LBRACE))
        return parse_compound(p, 1);

    if (at(p, TK_SEMI)) {
        advance(p);
        return new_node(p, ND_NULL, t);
    }

    if (at_kw(p, "_Static_assert") || at_kw(p, "static_assert")) {
        parse_static_assert(p);
        return new_node(p, ND_NULL, t);
    }

    if (at(p, TK_IDENT)) {
        if (strcmp(t->text, "if") == 0) {
            Node *n;
            advance(p);
            n = new_node(p, ND_IF, t);
            expect(p, TK_LPAREN, "'('");
            n->cond = parse_expression(p);
            check_cond(p, n->cond, t, "if");
            expect(p, TK_RPAREN, "')'");
            n->then = parse_statement(p);
            if (accept_kw(p, "else"))
                n->els = parse_statement(p);
            return n;
        }
        if (strcmp(t->text, "while") == 0) {
            Node *n;
            advance(p);
            n = new_node(p, ND_WHILE, t);
            expect(p, TK_LPAREN, "'('");
            n->cond = parse_expression(p);
            check_cond(p, n->cond, t, "while");
            expect(p, TK_RPAREN, "')'");
            p->loop_depth++;
            n->body = parse_statement(p);
            p->loop_depth--;
            return n;
        }
        if (strcmp(t->text, "do") == 0) {
            Node *n;
            advance(p);
            n = new_node(p, ND_DO, t);
            p->loop_depth++;
            n->body = parse_statement(p);
            p->loop_depth--;
            if (!accept_kw(p, "while"))
                perrf(p, cur(p), "expected 'while' after do body");
            expect(p, TK_LPAREN, "'('");
            n->cond = parse_expression(p);
            check_cond(p, n->cond, t, "do-while");
            expect(p, TK_RPAREN, "')'");
            expect(p, TK_SEMI, "';'");
            return n;
        }
        if (strcmp(t->text, "for") == 0) {
            Node *n;
            enter_scope(p);
            advance(p);
            n = new_node(p, ND_FOR, t);
            expect(p, TK_LPAREN, "'('");
            if (at_attr_prefix(p) ? attrs_then_declspec(p)
                                  : is_declspec_start(p, cur(p))) {
                n->init = parse_local_decl(p);
            } else if (accept(p, TK_SEMI)) {
                n->init = NULL;
            } else {
                Node *e = parse_expression(p);
                Node *st = new_node(p, ND_EXPR_STMT, t);
                st->lhs = e;
                n->init = st;
                expect(p, TK_SEMI, "';'");
            }
            if (!at(p, TK_SEMI)) {
                n->cond = parse_expression(p);
                check_cond(p, n->cond, t, "for");
            }
            expect(p, TK_SEMI, "';'");
            if (!at(p, TK_RPAREN))
                n->inc = parse_expression(p);
            expect(p, TK_RPAREN, "')'");
            p->loop_depth++;
            n->body = parse_statement(p);
            p->loop_depth--;
            leave_scope(p);
            return n;
        }
        if (strcmp(t->text, "switch") == 0) {
            Node *n;
            advance(p);
            n = new_node(p, ND_SWITCH, t);
            expect(p, TK_LPAREN, "'('");
            n->cond = parse_expression(p);
            if (n->cond && !cc_is_integer(cc_decay(p->cc, n->cond->type))) {
                if (cc_is_float(cc_decay(p->cc, n->cond->type)))
                    perrf(p, t, "switch requires an integer expression, not floating-point");
                else
                    perrf(p, t, "switch requires an integer expression");
            }
            expect(p, TK_RPAREN, "')'");
            p->switch_depth++;
            n->body = parse_statement(p);
            p->switch_depth--;
            return n;
        }
        if (strcmp(t->text, "case") == 0) {
            Node *n;
            int64_t v = 0;
            int uns = 0;
            advance(p);
            n = new_node(p, ND_CASE, t);
            if (p->switch_depth == 0)
                perrf(p, t, "'case' outside switch");
            n->cond = parse_conditional(p);
            if (n->cond && n->cond->type && cc_is_float(n->cond->type))
                perrf(p, t, "'case' label cannot have floating-point type");
            if (!cc_eval_const(p->cc, n->cond, &v, &uns))
                perrf(p, t, "case label is not a constant expression");
            n->case_value = v;
            expect(p, TK_COLON, "':'");
            n->body = parse_labeled_item(p);
            return n;
        }
        if (strcmp(t->text, "default") == 0) {
            Node *n;
            advance(p);
            if (p->switch_depth == 0)
                perrf(p, t, "'default' outside switch");
            n = new_node(p, ND_CASE, t);
            n->is_default = 1;
            expect(p, TK_COLON, "':'");
            n->body = parse_labeled_item(p);
            return n;
        }
        if (strcmp(t->text, "break") == 0) {
            Node *n;
            advance(p);
            if (p->loop_depth == 0 && p->switch_depth == 0)
                perrf(p, t, "'break' outside loop or switch");
            n = new_node(p, ND_BREAK, t);
            expect(p, TK_SEMI, "';'");
            return n;
        }
        if (strcmp(t->text, "continue") == 0) {
            Node *n;
            advance(p);
            if (p->loop_depth == 0)
                perrf(p, t, "'continue' outside loop");
            n = new_node(p, ND_CONTINUE, t);
            expect(p, TK_SEMI, "';'");
            return n;
        }
        if (strcmp(t->text, "return") == 0) {
            Node *n;
            advance(p);
            n = new_node(p, ND_RETURN, t);
            if (!at(p, TK_SEMI)) {
                n->lhs = parse_expression(p);
                if (p->func && p->func->type && p->func->type->base) {
                    Type *rt = p->func->type->base;
                    if (rt->kind == TY_VOID) {
                        if (cc_decay(p->cc, n->lhs->type)->kind != TY_VOID)
                            perrf(p, t,
                                  "void function should not return a value");
                    } else if (!assign_ok(rt, cc_decay(p->cc, n->lhs->type),
                                          n->lhs)) {
                        if (!ptr_sign_warn(p, t, rt,
                                           cc_decay(p->cc, n->lhs->type)))
                            perrf(p, t, "return type mismatch");
                    }
                }
            }
            expect(p, TK_SEMI, "';'");
            return n;
        }
        if (strcmp(t->text, "goto") == 0) {
            Node *n;
            advance(p);
            n = new_node(p, ND_GOTO, t);
            n->name = expect_ident(p, "label name");
            expect(p, TK_SEMI, "';'");
            add_goto(p, n);
            return n;
        }
        if (peek(p, 1)->kind == TK_COLON) {
            Node *n = new_node(p, ND_LABEL, t);
            n->name = advance(p)->text;
            advance(p); /* ':' */
            add_label(p, n);
            n->body = parse_labeled_item(p);
            return n;
        }
    }

    {
        Node *e = parse_expression(p);
        Node *n = new_node(p, ND_EXPR_STMT, t);
        n->lhs = e;
        warn_nodiscard_call(p, e, t);
        expect(p, TK_SEMI, "';'");
        return n;
    }
}

static Node *parse_compound(Parser *p, int new_scope)
{
    Token *t = cur(p);
    Node *block = new_node(p, ND_BLOCK, t);
    Node *head = NULL;
    Node **tail = &head;
    Node *saved_block = p->block;

    p->block = block;
    if (new_scope)
        enter_scope(p);
    expect(p, TK_LBRACE, "'{'");

    while (!at(p, TK_RBRACE) && !at(p, TK_EOF)) {
        int before = p->pos;
        if (at_kw(p, "_Static_assert") || at_kw(p, "static_assert")) {
            Node *st = parse_statement(p);
            if (st) {
                *tail = st;
                tail = &st->next;
            }
        } else if (at_attr_prefix(p) ? attrs_then_declspec(p)
                                     : is_declspec_start(p, cur(p))) {
            Node *list = parse_local_decl(p);
            while (list) {
                Node *next = list->next;
                *tail = list;
                tail = &list->next;
                list = next;
            }
        } else {
            Node *st = parse_statement(p);
            if (st) {
                *tail = st;
                tail = &st->next;
            }
        }
        if (p->pos == before) {
            perrf(p, cur(p), "unable to parse declaration or statement");
            advance(p);
        }
    }
    expect(p, TK_RBRACE, "'}'");
    p->block = saved_block;
    if (new_scope)
        leave_scope(p);
    block->body = head;
    return block;
}

/* ------------------------------------------------------------------ */
/* Local declarations                                                  */
/* ------------------------------------------------------------------ */

static int alloc_temp(Parser *p, int size, int align)
{
    int off;

    if (size < 1)
        size = 1;
    if (align < 1)
        align = 1;
    off = cc_align_up(p->frame_off + size, align);
    p->frame_off = off;
    return -off;
}

static int alloc_local(Parser *p, Type *ty)
{
    int size = ty ? ty->size : 1;
    int align = ty ? ty->align : 1;

    return alloc_temp(p, size, align);
}

/* Effective alignment of an object: the natural alignment of its type or the
 * C11 `_Alignas` request, whichever is stricter. */
static int sym_effective_align(Sym *s)
{
    int a = (s && s->type) ? cc_type_align(s->type) : 1;

    if (s && s->explicit_align > a)
        a = s->explicit_align;
    return a;
}

/* Allocate automatic storage for `s`.  i386 cdecl only guarantees that EBP
 * is 4-byte aligned, so a local whose effective alignment exceeds 4 gets a
 * raw stack buffer plus a 4-byte pointer slot; the function prologue later
 * rounds the buffer address up and stores it in the slot.  cg_gen_addr()
 * loads that pointer exactly like a VLA base pointer. */
static void alloc_local_sym(Parser *p, Sym *s)
{
    int align;
    int size;

    if (!s) {
        (void)alloc_temp(p, 4, 4);
        return;
    }
    align = sym_effective_align(s);
    size = s->type ? s->type->size : 0;
    if (align > 4 && size > 0 && s->type && !s->type->is_vla) {
        s->is_overaligned = 1;
        s->raw_offset = alloc_temp(p, cc_align_up(size + align - 1, 4), 4);
        s->offset = alloc_temp(p, 4, 4);
        return;
    }
    s->offset = alloc_local(p, s->type);
}

/* C99 6.5.2.5 compound literal `(type-name){...}`.  Function-scope literals
 * become an anonymous stack object initialized at every evaluation; file-scope
 * literals become an anonymous static object with a constant initializer so
 * `static int *p = (int[]){1, 2, 3};` resolves in .data.
 *
 * ISO C23 6.5.3.6 permits `static`, `constexpr`, `register` and
 * `_Thread_local`/`thread_local` before the type name.  `force_static` makes
 * the anonymous object a file-scope static one even inside a function, so
 * `(static int){0}` is initialized once and keeps its mutations across loop
 * iterations.  `is_constexpr` additionally makes the object const-qualified
 * and materializes its compile-time image through consteval. */
static Node *parse_compound_literal(Parser *p, Type *ty, Token *tok,
                                    int force_static, int is_constexpr)
{
    Node *n;
    InitItem *root;
    Sym *s;
    char name[64];

    if (!ty) {
        perrf(p, tok, "compound literal needs a type");
        ty = p->cc->ty_int;
    }
    if (is_constexpr)
        ty = apply_constexpr_qual(p->cc, ty);
    if (ty->kind != TY_ARRAY && ty->kind != TY_STRUCT &&
        ty->kind != TY_UNION && !cc_is_scalar(ty)) {
        perrf(p, tok, "invalid compound literal type");
        ty = p->cc->ty_int;
    }

    if (string_init_target(ty) && at(p, TK_STR)) {
        root = parse_string_init_item(p, ty, 0, tok);
    } else {
        root = parse_braced(p, ty, 0);
    }

    snprintf(name, sizeof(name), "__cc_clit_%d",
             ++p->cc->next_static_label);

    n = new_node(p, ND_COMPOUND, tok);
    n->type = ty;

    if (p->func && !force_static) {
        s = new_sym(p, name, SYM_VAR, ty);
        s->is_local = 1;
        s->is_defined = 1;
        s->has_init = 1;
        alloc_local_sym(p, s);
        s->next_local = p->func->locals;
        p->func->locals = s;
    } else {
        /* Anonymous static-duration object (file scope, or a C23 static /
         * thread_local / constexpr compound literal in a block). */
        s = new_sym(p, name, SYM_VAR, ty);
        s->is_static = 1;
        s->is_defined = 1;
        s->has_init = 1;
        s->is_tentative = 0;
        s->next_global = p->cc->globals;
        p->cc->globals = s;
    }
    s->init = root;
    if (is_constexpr) {
        s->is_constexpr = 1;
        (void)cc_ce_build(p->cc, s, tok->file, tok->line, tok->col);
    }
    n->sym = s;
    n->init_items = root;
    return n;
}

static Sym *add_local_sym(Parser *p, const char *name, Type *ty, Token *t)
{
    Sym *s;

    if (!name) {
        perrf(p, t, "declaration needs a name");
        return NULL;
    }
    if (find_this_scope(p, name))
        perrf(p, t, "redefinition of '%s'", name);
    s = new_sym(p, name, SYM_VAR, ty);
    s->is_local = 1;
    add_sym(p, s);
    if (p->func) {
        s->next_local = p->func->locals;
        p->func->locals = s;
    }
    return s;
}

static Node *make_local_init(Parser *p, Sym *s, Token *t)
{
    Node *n;
    InitItem *root;

    if (!s)
        return NULL;
    if (accept(p, TK_ASSIGN)) {
        Token *it = cur(p);
        if (string_init_target(s->type) && at(p, TK_STR)) {
            StrLit *str = parse_string_for_type(p, s->type, it);
            apply_string_type(p, s->type, str, it);
            n = new_node(p, ND_INIT, t);
            n->sym = s;
            n->strlit = str;
            s->str_init = str;
            return n;
        }
        root = parse_init_value(p, s->type, 0, 0);
        n = new_node(p, ND_INIT, t);
        n->sym = s;
        n->init_items = root;
        s->init = root;
        return n;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* C23 `auto` type inference (M10a)                                    */
/* ------------------------------------------------------------------ */

static int decl_is_plain_name(Decl *d)
{
    while (d && d->kind == D_PAREN)
        d = d->inner;
    return d && d->kind == D_NAME;
}

static Type *auto_infer_type(Parser *p, Type *ty)
{
    if (!ty)
        return p->cc->ty_int;
    /* C23 6.7.9: the initializer undergoes lvalue conversion: arrays and
     * functions decay, and the top-level const/_Atomic qualifiers vanish. */
    ty = cc_decay(p->cc, ty);
    if (ty->is_const || ty->is_atomic)
        ty = strip_top_qualifiers(p->cc, ty);
    return ty;
}

static Type *auto_apply_quals(Parser *p, Type *ty, DeclSpec *ds)
{
    if (ds->is_const)
        ty = cc_type_qual(p->cc, ty, 1);
    if (ds->is_atomic)
        ty = cc_type_atomic(p->cc, ty);
    if (ds->is_constexpr)
        ty = apply_constexpr_qual(p->cc, ty);
    return ty;
}

static void skip_decl_to_semicolon(Parser *p)
{
    int depth = 0;
    while (!at(p, TK_EOF)) {
        TokKind k = cur(p)->kind;
        if (k == TK_SEMI && depth == 0) {
            advance(p);
            return;
        }
        if (k == TK_LBRACE || k == TK_LPAREN || k == TK_LBRACKET)
            depth++;
        else if (k == TK_RBRACE || k == TK_RPAREN || k == TK_RBRACKET) {
            if (depth > 0)
                depth--;
        }
        advance(p);
    }
}

/* Parse the initializer of an inferred `auto` declaration and return the
 * inferred object type (before declaration qualifiers).  The initializer is
 * represented as one INIT_EXPR InitItem, including single-expression braced
 * forms such as `{ 42 }`. */
static Type *parse_inferred_auto_init(Parser *p, Token *t, InitItem **out)
{
    Node *e = NULL;

    if (out)
        *out = NULL;
    if (!accept(p, TK_ASSIGN)) {
        perrf(p, t, "inferred 'auto' declaration requires an initializer");
        return NULL;
    }
    if (at(p, TK_LBRACE)) {
        Token *open = cur(p);
        advance(p);
        if (at(p, TK_RBRACE)) {
            perrf(p, open, "empty initializer for inferred 'auto'");
            advance(p);
            return NULL;
        }
        e = parse_assignment(p);
        if (accept(p, TK_COMMA)) {
            perrf(p, open, "inferred 'auto' requires a single-element "
                           "initializer");
            while (!at(p, TK_RBRACE) && !at(p, TK_EOF)) {
                if (at(p, TK_LBRACE)) {
                    int depth = 0;
                    do {
                        if (at(p, TK_LBRACE))
                            depth++;
                        else if (at(p, TK_RBRACE))
                            depth--;
                        advance(p);
                    } while (depth > 0 && !at(p, TK_EOF));
                } else {
                    (void)parse_assignment(p);
                }
                if (!accept(p, TK_COMMA))
                    break;
                if (at(p, TK_RBRACE))
                    break;
            }
        }
        expect(p, TK_RBRACE, "'}'");
    } else {
        e = parse_assignment(p);
    }
    if (!e)
        return p->cc->ty_int;
    if (out) {
        *out = new_init(p, INIT_EXPR, 0);
        (*out)->expr = e;
    }
    return auto_infer_type(p, e->type);
}

static Node *parse_local_auto_decl(Parser *p, DeclSpec *ds)
{
    Token *t = cur(p);
    Decl *d = parse_declarator(p, 0);
    char *name = d ? d->name : NULL;
    Type *ty;
    InitItem *root = NULL;
    Sym *s;

    if (!decl_is_plain_name(d))
        perrf(p, t, "inferred 'auto' cannot be used with a pointer, array "
                    "or function declarator");
    if (!name)
        perrf(p, t, "inferred 'auto' declaration needs a name");
    if (ds->is_typedef)
        perrf(p, t, "typedef cannot be combined with inferred 'auto'");

    ty = parse_inferred_auto_init(p, t, &root);
    if (!ty)
        ty = p->cc->ty_int;
    ty = auto_apply_quals(p, ty, ds);
    type_is_valid(p, ty, t, ty->kind == TY_ARRAY);

    if (at(p, TK_COMMA)) {
        perrf(p, t, "inferred 'auto' declaration cannot have multiple "
                    "declarators");
        skip_decl_to_semicolon(p);
    } else {
        expect(p, TK_SEMI, "';'");
    }

    if (!name)
        return NULL;

    if (ds->is_static || ds->is_thread_local) {
        Buf b;
        s = new_sym(p, name, SYM_VAR, ty);
        s->is_local = 1;
        s->is_static = 1;
        s->is_thread_local = ds->is_thread_local ? 1u : 0u;
        s->is_defined = 1;
        s->explicit_align = ds_align_of(ds);
        attrs_apply_sym(s, &ds->attrs);
        buf_init(&b);
        buf_printf(&b, "__cc_static_%d_%s", ++p->cc->next_static_label,
                   name);
        s->asm_label = cc_strndup(p->cc, b.data, b.len);
        buf_free(&b);
        add_sym(p, s);
        if (p->func) {
            s->next_local = p->func->locals;
            p->func->locals = s;
        }
        s->init = root;
        s->has_init = root ? 1u : 0u;
        if (ds->is_constexpr) {
            s->is_constexpr = 1;
            (void)cc_ce_build(p->cc, s, t->file, t->line, t->col);
        }
        return NULL;
    }

    s = add_local_sym(p, name, ty, t);
    if (s) {
        Node *n;
        s->explicit_align = ds_align_of(ds);
        attrs_apply_sym(s, &ds->attrs);
        alloc_local_sym(p, s);
        s->init = root;
        s->has_init = root ? 1u : 0u;
        if (ds->is_constexpr) {
            s->is_constexpr = 1;
            (void)cc_ce_build(p->cc, s, t->file, t->line, t->col);
        }
        if (!root)
            return NULL;
        n = new_node(p, ND_INIT, t);
        n->sym = s;
        n->init_items = root;
        return n;
    }
    return NULL;
}

static Node *parse_local_decl(Parser *p)
{
    DeclSpec ds = parse_declspec(p, 1);
    Node *head = NULL;
    Node **tail = &head;

    if (ds.is_auto_infer)
        return parse_local_auto_decl(p, &ds);

    if (accept(p, TK_SEMI))
        return NULL;

    for (;;) {
        Token *t = cur(p);
        Decl *d = parse_declarator(p, 0);
        Type *ty = apply_decl(p, ds.type, d);
        char *name = d->name;
        Attrs attrs = ds.attrs;

        parse_attributes(p, &attrs);
        if (attrs.aligned > ds.gnu_align)
            ds.gnu_align = attrs.aligned;
        if (ds.is_constexpr)
            ty = apply_constexpr_qual(p->cc, ty);
        check_constexpr_decl(p, &ds, ty, t);

        if (ds.is_noreturn && ty->kind != TY_FUNC)
            perrf(p, t, "_Noreturn can only be applied to a function");
        if (ds.is_thread_local && ty->kind == TY_FUNC)
            perrf(p, t, "_Thread_local cannot be applied to a function");
        if (ds.align_req) {
            if (ds.is_typedef)
                perrf(p, t, "_Alignas cannot be applied to a typedef");
            else if (ty->kind == TY_FUNC)
                perrf(p, t, "_Alignas cannot be applied to a function");
            else if (ds.is_register)
                perrf(p, t, "_Alignas cannot be applied to a register "
                            "variable");
            else
                (void)check_alignas_type(p, t, ty, ds.align_req);
        }

        if (ds.is_typedef) {
            Sym *s;
            if (!name) {
                perrf(p, t, "typedef needs a name");
            } else {
                if (find_this_scope(p, name))
                    perrf(p, t, "redefinition of '%s'", name);
                s = new_sym(p, name, SYM_TYPEDEF, ty);
                attrs_apply_sym(s, &attrs);
                add_sym(p, s);
            }
        } else if (ty->kind == TY_FUNC) {
            /* Block-scope function declaration: an extern alias. */
            if (name) {
                Sym *s = new_sym(p, name, SYM_FUNC, ty);
                s->is_local = 1;
                s->is_extern = 1;
                s->is_static = ds.is_static ? 1u : 0u;
                s->is_noreturn = ds.is_noreturn ? 1u : 0u;
                attrs_apply_sym(s, &attrs);
                s->rt_addr = rt_find_export(name);
                if (s->rt_addr)
                    s->is_rt = 1;
                add_sym(p, s);
                if (p->func) {
                    s->next_local = p->func->locals;
                    p->func->locals = s;
                }
            } else {
                perrf(p, t, "function declaration needs a name");
            }
        } else if (ds.is_extern) {
            Sym *s;
            if (type_has_vla(ty))
                perrf(p, t, "variable-length array cannot have extern linkage");
            if (!name) {
                perrf(p, t, "extern declaration needs a name");
            } else {
                s = new_sym(p, name, SYM_VAR, ty);
                s->is_local = 1;
                s->is_extern = 1;
                s->is_defined = 0;
                s->is_thread_local = ds.is_thread_local ? 1u : 0u;
                attrs_apply_sym(s, &attrs);
                s->rt_addr = rt_find_export(name);
                if (s->rt_addr)
                    s->is_rt = 1;
                add_sym(p, s);
                if (p->func) {
                    s->next_local = p->func->locals;
                    p->func->locals = s;
                }
            }
            if (accept(p, TK_ASSIGN))
                perrf(p, t, "extern local cannot have an initializer");
        } else if (ds.is_static || ds.is_thread_local) {
            Sym *s;
            Buf b;
            if (type_has_vla(ty))
                perrf(p, t, "variable-length array cannot be static");
            if (!name) {
                perrf(p, t, "static local needs a name");
            } else {
                s = new_sym(p, name, SYM_VAR, ty);
                s->is_local = 1;
                s->is_static = 1;
                s->is_thread_local = ds.is_thread_local ? 1u : 0u;
                s->is_defined = 1;
                s->explicit_align = ds_align_of(&ds);
                attrs_apply_sym(s, &attrs);
                buf_init(&b);
                buf_printf(&b, "__cc_static_%d_%s",
                           ++p->cc->next_static_label, name);
                s->asm_label = cc_strndup(p->cc, b.data, b.len);
                buf_free(&b);
                add_sym(p, s);
                if (p->func) {
                    s->next_local = p->func->locals;
                    p->func->locals = s;
                }
                if (accept(p, TK_ASSIGN)) {
                    if (string_init_target(ty) && at(p, TK_STR)) {
                        Token *st = cur(p);
                        s->str_init = parse_string_for_type(p, ty, st);
                        apply_string_type(p, ty, s->str_init, st);
                    } else {
                        s->init = parse_init_value(p, ty, 0, 0);
                    }
                    s->has_init = 1;
                } else if (ds.is_constexpr) {
                    perrf(p, t, "constexpr object declaration requires an "
                                "initializer");
                }
                if (ds.is_constexpr && !ds.is_thread_local) {
                    s->is_constexpr = 1;
                    if (s->has_init)
                        (void)cc_ce_build(p->cc, s, t->file, t->line, t->col);
                }
            }
        } else {
            Sym *s;
            Node *init;
            int vla_obj = (ty->kind == TY_ARRAY && ty->is_vla);
            type_is_valid(p, ty, t, ty->kind == TY_ARRAY);
            if (!name) {
                perrf(p, t, "declaration needs a name");
            }
            if (type_has_vla(ty))
                vla_assign_slots(p, ty);
            s = add_local_sym(p, name, ty, t);
            if (s) {
                s->explicit_align = ds_align_of(&ds);
                attrs_apply_sym(s, &attrs);
                if (vla_obj) {
                    /* C99 VLA object: [ebp+offset] holds the dynamically
                     * allocated base pointer, not the object bytes. */
                    int vla_zero = 0;
                    s->offset = alloc_temp(p, 4, 4);
                    if (accept(p, TK_ASSIGN)) {
                        if (at(p, TK_LBRACE) &&
                            peek(p, 1)->kind == TK_RBRACE) {
                            /* C23 6.7.10: `int v[n] = {};` zero-fills the
                             * whole VLA after allocation. */
                            advance(p);
                            advance(p);
                            vla_zero = 1;
                        } else {
                            perrf(p, t, "variable-length array cannot be "
                                        "initialized");
                            /* Consume the offending initializer to keep the
                             * declaration list in sync. */
                            if (at(p, TK_LBRACE)) {
                                int depth = 0;
                                do {
                                    if (at(p, TK_LBRACE))
                                        depth++;
                                    else if (at(p, TK_RBRACE))
                                        depth--;
                                    advance(p);
                                } while (depth > 0 && !at(p, TK_EOF));
                            } else {
                                (void)parse_assignment(p);
                            }
                        }
                    }
                    if (p->block) {
                        if (!p->block->has_vla) {
                            p->block->has_vla = 1;
                            p->block->saved_esp_off = alloc_temp(p, 4, 4);
                        }
                    }
                    {
                        Node *vla = new_node(p, ND_VLA_DECL, t);
                        vla->sym = s;
                        vla->type = ty;
                        vla->vla_zero_init = vla_zero ? 1u : 0u;
                        *tail = vla;
                        tail = &vla->next;
                    }
                } else {
                    if (type_has_vla(ty)) {
                        /* Pointer-to-VLA: evaluate the pointed-to dimensions
                         * once before the initializer runs. */
                        Node *vla = new_node(p, ND_VLA_DECL, t);
                        vla->sym = s;
                        vla->type = ty;
                        *tail = vla;
                        tail = &vla->next;
                    }
                    if (ty->kind == TY_ARRAY && ty->array_len < 0) {
                        /* char s[] = "..." grows the type while parsing. */
                        init = make_local_init(p, s, t);
                        alloc_local_sym(p, s);
                    } else {
                        alloc_local_sym(p, s);
                        init = make_local_init(p, s, t);
                    }
                    if (ds.is_constexpr) {
                        s->is_constexpr = 1;
                        if (!init)
                            perrf(p, t, "constexpr object declaration "
                                        "requires an initializer");
                        else
                            (void)cc_ce_build(p->cc, s, t->file, t->line,
                                              t->col);
                    }
                    if (init) {
                        *tail = init;
                        tail = &init->next;
                    }
                }
            }
        }

        if (accept(p, TK_COMMA))
            continue;
        expect(p, TK_SEMI, "';'");
        break;
    }
    return head;
}

/* ------------------------------------------------------------------ */
/* Global declarations and functions                                   */
/* ------------------------------------------------------------------ */

static Sym *declare_global_sym(Parser *p, const char *name, SymKind kind,
                               Type *ty, DeclSpec *ds, Token *t)
{
    Sym *s;

    if (!name) {
        perrf(p, t, "declaration needs a name");
        return NULL;
    }
    s = find_global(p, name);
    /* M13a: `static` in this unit against a link-visible declaration from an
     * earlier unit means two distinct objects (internal vs external
     * linkage), so no merging happens. */
    if (s && s->tu_decl != p->cc->tu_id && ds->is_static && !s->is_static)
        s = NULL;
    if (s) {
        int new_tu = s->tu_decl != p->cc->tu_id;

        if (s->kind != kind) {
            perrf(p, t, "conflicting declaration of '%s'", name);
            return s;
        }
        /* M13a: the same external-linkage name declared again by a later
         * translation unit is a fresh declaration (ISO C 6.2.7 is per
         * translation unit): no cross-unit type comparison, and the newest
         * declared type wins so call sites agree with the callee. */
        if (new_tu) {
            s->tu_decl = p->cc->tu_id;
            /* An `extern` declaration in a later translation unit often
             * repeats a definition as an incomplete array (`extern const
             * char name[];`).  Keep the completed definition type so code
             * generation still knows the object's size (SQLite does this
             * for sqlite3_version[]). */
            if (!(ty && ty->kind == TY_ARRAY && ty->array_len < 0 &&
                  s->type && s->type->kind == TY_ARRAY &&
                  s->type->array_len >= 0 && type_compat(s->type, ty)))
                s->type = ty;
        } else if (!type_compat(s->type, ty)) {
            perrf(p, t, "conflicting types for '%s'", name);
        }
        if (kind == SYM_VAR) {
            if (ds->is_static)
                s->is_static = 1;
            if (ds->is_thread_local)
                s->is_thread_local = 1;
            if (ds->is_constexpr)
                s->is_constexpr = 1;
            if (ds->is_extern) {
                s->is_extern = 1;
            } else {
                s->is_extern = 0;
                s->is_defined = 1;
                s->is_rt = 0;
            }
            if (!s->is_defined) {
                s->rt_addr = rt_find_export(name);
                if (s->rt_addr)
                    s->is_rt = 1;
            }
        } else if (kind == SYM_FUNC) {
            if (ds->is_static)
                s->is_static = 1;
            if (ds->is_inline)
                s->is_inline = 1;
            if (ds->is_noreturn)
                s->is_noreturn = 1;
            if (!s->is_defined && !s->is_static) {
                unsigned int addr = rt_find_export(name);
                if (addr) {
                    s->is_rt = 1;
                    s->rt_addr = addr;
                    s->is_extern = 1;
                }
            }
        }
        attrs_apply_sym(s, &ds->attrs);
        return s;
    }

    s = new_sym(p, name, kind, ty);
    if (kind == SYM_FUNC) {
        if (ds->is_inline)
            s->is_inline = 1;
        if (ds->is_noreturn)
            s->is_noreturn = 1;
        s->is_extern = 1;
        if (ds->is_static) {
            s->is_static = 1;
            s->is_extern = 0;
        } else {
            s->rt_addr = rt_find_export(name);
            if (s->rt_addr)
                s->is_rt = 1;
            s->is_extern = 1;
        }
    } else {
        s->is_extern = ds->is_extern ? 1u : 0u;
        s->is_static = ds->is_static ? 1u : 0u;
        s->is_thread_local = ds->is_thread_local ? 1u : 0u;
        s->is_constexpr = ds->is_constexpr ? 1u : 0u;
        if (!ds->is_extern) {
            s->is_defined = 1;
            s->is_tentative = 1;
        } else {
            s->rt_addr = rt_find_export(name);
            if (s->rt_addr)
                s->is_rt = 1;
        }
    }
    attrs_apply_sym(s, &ds->attrs);
    s->next_global = p->cc->globals;
    p->cc->globals = s;
    return s;
}

static void parse_global_init(Parser *p, Sym *s, Token *t)
{
    if (!s)
        return;

    if (s->has_init) {
        perrf(p, t, "redefinition of '%s'", s->name);
        return;
    }
    s->is_defined = 1;
    s->is_extern = 0;
    s->is_rt = 0;
    s->is_tentative = 0;
    s->rt_addr = 0;
    if (string_init_target(s->type) && at(p, TK_STR)) {
        Token *st = cur(p);
        s->str_init = parse_string_for_type(p, s->type, st);
        apply_string_type(p, s->type, s->str_init, st);
        s->has_init = 1;
        return;
    }
    s->init = parse_init_value(p, s->type, 0, 0);
    s->has_init = 1;
}

static void parse_external_auto(Parser *p, DeclSpec *ds)
{
    Token *t = cur(p);
    Decl *d = parse_declarator(p, 0);
    char *name = d ? d->name : NULL;
    Type *ty;
    InitItem *root = NULL;
    Sym *s;

    if (!decl_is_plain_name(d))
        perrf(p, t, "inferred 'auto' cannot be used with a pointer, array "
                    "or function declarator");
    if (!name)
        perrf(p, t, "inferred 'auto' declaration needs a name");
    if (ds->is_typedef)
        perrf(p, t, "typedef cannot be combined with inferred 'auto'");

    ty = parse_inferred_auto_init(p, t, &root);
    if (!ty)
        ty = p->cc->ty_int;
    ty = auto_apply_quals(p, ty, ds);
    type_is_valid(p, ty, t, ty->kind == TY_ARRAY);

    if (at(p, TK_COMMA)) {
        perrf(p, t, "inferred 'auto' declaration cannot have multiple "
                    "declarators");
        skip_decl_to_semicolon(p);
    } else {
        expect(p, TK_SEMI, "';'");
    }

    if (!name)
        return;
    s = declare_global_sym(p, name, SYM_VAR, ty, ds, t);
    if (!s)
        return;
    s->is_defined = 1;
    s->is_extern = 0;
    s->is_tentative = 0;
    s->is_rt = 0;
    s->rt_addr = 0;
    s->init = root;
    s->has_init = root ? 1u : 0u;
    if (ds->is_constexpr)
        (void)cc_ce_build(p->cc, s, t->file, t->line, t->col);
}

static void find_last_func(Parser *p, Decl *d)
{
    if (!d)
        return;
    if (d->kind == D_FUNC)
        p->last_func_decl = d;
    find_last_func(p, d->inner);
}

static void define_function(Parser *p, DeclSpec *ds, Type *ty, Decl *decl,
                            Token *t)
{
    char *name = decl->name;
    Sym *fn;
    ParamDecl *pd;
    int index = 0;
    Node *body;

    if (!name) {
        perrf(p, t, "function definition needs a name");
        return;
    }
    if (ty->base->kind == TY_ARRAY || ty->base->kind == TY_FUNC) {
        perrf(p, t, "invalid function return type");
        return;
    }

    fn = declare_global_sym(p, name, SYM_FUNC, ty, ds, t);
    if (!fn)
        return;
    if (fn->is_defined) {
        perrf(p, t, "redefinition of function '%s'", name);
        return;
    }
    fn->is_defined = 1;
    fn->is_rt = 0;
    fn->rt_addr = 0;
    fn->defined_line = t->line;
    fn->type = ty;

    enter_scope(p);
    p->func = fn;
    p->frame_off = 0;
    /* M7a: aggregate returns use a hidden sret pointer at [ebp+8]. */
    p->param_off =
        (ty->base && (ty->base->kind == TY_STRUCT ||
                      ty->base->kind == TY_UNION ||
                      cc_bitint_wide(ty->base) ||
                      cc_is_complex(ty->base))) ? 12 : 8;
    p->loop_depth = 0;
    p->switch_depth = 0;
    p->labels = NULL;
    p->gotos = NULL;

    p->last_func_decl = NULL;
    find_last_func(p, decl);
    pd = p->last_func_decl ? p->last_func_decl->params : NULL;

    for (; pd; pd = pd->next) {
        Sym *ps = pd->sym;
        Type *pt = pd->type;
        int sz = pt->size;
        int named = pd->name != NULL;
        char pname[32];

        snprintf(pname, sizeof(pname), "__arg%d", index);
        /* C23 6.9.1: a function definition may leave parameters unnamed.
         * They still consume their exact cdecl ABI stack bytes. */
        if (!ps) {
            ps = new_sym(p, named ? pd->name : pname, SYM_VAR, pt);
        }
        ps->type = pt;
        ps->is_local = 1;
        ps->is_param = 1;
        ps->is_defined = 1;
        ps->param_index = index;
        ps->offset = p->param_off;
        p->param_off += cc_align_up(sz < 4 ? 4 : sz, 4);
        /* A pointer-to-VLA parameter needs its pointed-to dimensions
         * evaluated in the function prologue. */
        if (type_has_vla(pt))
            vla_assign_slots(p, pt);
        if (named)
            add_sym(p, ps);
        ps->next_local = fn->locals;
        fn->locals = ps;
        if (!fn->params)
            fn->params = ps;
        else {
            Sym *q = fn->params;
            while (q->next_param)
                q = q->next_param;
            q->next_param = ps;
        }
        index++;
    }

    body = parse_compound(p, 0);
    fn->body = body;
    fn->frame_size = cc_align_up(p->frame_off, 16);

    {
        Node *g;
        for (g = p->gotos; g; g = g->link) {
            Node *l;
            int found = 0;
            for (l = p->labels; l; l = l->link) {
                if (g->name && l->name && strcmp(g->name, l->name) == 0) {
                    found = 1;
                    break;
                }
            }
            if (!found && g->name)
                cc_error(p->cc, g->file, g->line, g->col,
                         "label '%s' used but not defined", g->name);
        }
    }

    p->func = NULL;
    leave_scope(p);
}

static void parse_external(Parser *p)
{
    DeclSpec ds = parse_declspec(p, 1);
    int first = 1;

    if (ds.is_auto_infer) {
        parse_external_auto(p, &ds);
        return;
    }

    if (accept(p, TK_SEMI))
        return;

    for (;;) {
        Token *t = cur(p);
        Decl *d = parse_declarator(p, 0);
        Type *ty = apply_decl(p, ds.type, d);
        char *name = d->name;
        DeclSpec dds = ds;

        parse_attributes(p, &dds.attrs);
        if (dds.attrs.aligned > ds.gnu_align)
            ds.gnu_align = dds.attrs.aligned;
        if (ds.is_constexpr)
            ty = apply_constexpr_qual(p->cc, ty);
        check_constexpr_decl(p, &dds, ty, t);

        if (ds.is_noreturn && ty->kind != TY_FUNC)
            perrf(p, t, "_Noreturn can only be applied to a function");
        if (ds.is_thread_local && ty->kind == TY_FUNC)
            perrf(p, t, "_Thread_local cannot be applied to a function");
        if (ds.align_req) {
            if (ds.is_typedef)
                perrf(p, t, "_Alignas cannot be applied to a typedef");
            else if (ty->kind == TY_FUNC)
                perrf(p, t, "_Alignas cannot be applied to a function");
            else if (ds.is_register)
                perrf(p, t, "_Alignas cannot be applied to a register "
                            "variable");
            else
                (void)check_alignas_type(p, t, ty, ds.align_req);
        }

        if (first && ty->kind == TY_FUNC && at(p, TK_LBRACE)) {
            define_function(p, &dds, ty, d, t);
            return;
        }
        first = 0;

        if (ds.is_typedef) {
            Sym *s;
            if (!name) {
                perrf(p, t, "typedef needs a name");
            } else {
                s = find_global(p, name);
                if (s && s->kind != SYM_TYPEDEF)
                    perrf(p, t, "conflicting declaration of '%s'", name);
                else if (s && !type_compat(s->type, ty))
                    perrf(p, t, "conflicting typedef for '%s'", name);
                else if (!s) {
                    s = new_sym(p, name, SYM_TYPEDEF, ty);
                    attrs_apply_sym(s, &dds.attrs);
                    s->next_global = p->cc->globals;
                    p->cc->globals = s;
                }
            }
        } else if (ty->kind == TY_FUNC) {
            (void)declare_global_sym(p, name, SYM_FUNC, ty, &dds, t);
            if (at(p, TK_ASSIGN))
                perrf(p, cur(p), "function cannot have an initializer");
        } else {
            Sym *s;
            type_is_valid(p, ty, t, ds.is_extern || ty->kind == TY_ARRAY);
            if ((ty->kind == TY_ARRAY || ty->kind == TY_PTR) &&
                type_has_vla(ty))
                perrf(p, t, "variable-length array declared at file scope");
            s = declare_global_sym(p, name, SYM_VAR, ty, &dds, t);
            if (s && ds_align_of(&ds) > s->explicit_align)
                s->explicit_align = ds_align_of(&ds);
            if (s && ds.is_constexpr) {
                if (accept(p, TK_ASSIGN)) {
                    parse_global_init(p, s, t);
                    (void)cc_ce_build(p->cc, s, t->file, t->line, t->col);
                } else if (!ds.is_extern) {
                    perrf(p, t, "constexpr object declaration requires an "
                                "initializer");
                }
            } else if (accept(p, TK_ASSIGN)) {
                parse_global_init(p, s, t);
            }
        }

        if (accept(p, TK_COMMA))
            continue;
        expect(p, TK_SEMI, "';'");
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Translation unit driver                                             */
/* ------------------------------------------------------------------ */

/* M19a: file-scope GNU `asm("...");` block.  Operand sections are a statement
 * feature and are rejected here (GCC also only allows the basic form at file
 * scope). */
static void parse_top_asm(Parser *p)
{
    Token *t = cur(p);
    char *text;

    advance(p);                 /* asm / __asm / __asm__ */
    while (at_kw(p, "__volatile__") || at_kw(p, "volatile") ||
           at_kw(p, "__inline__") || at_kw(p, "inline")) {
        advance(p);
    }
    if (!expect(p, TK_LPAREN, "'('"))
        return;
    text = parse_asm_template(p);
    expect(p, TK_RPAREN, "')'");
    expect(p, TK_SEMI, "';'");
    if (text)
        (void)cc_add_top_asm(p->cc, text, t->file, t->line, -1);
}

int cc_parse_tokens(CcState *cc, TokenVec *toks)
{
    Parser p;

    memset(&p, 0, sizeof(p));
    p.cc = cc;
    p.toks = toks->data;
    p.ntok = toks->len;
    p.pos = 0;

    while (p.pos < p.ntok && !at(&p, TK_EOF)) {
        int before = p.pos;
        if (accept(&p, TK_SEMI))
            continue;
        if (at(&p, TK_IDENT) &&
            (strcmp(cur(&p)->text, "asm") == 0 ||
             strcmp(cur(&p)->text, "__asm") == 0 ||
             strcmp(cur(&p)->text, "__asm__") == 0) &&
            (peek(&p, 1)->kind == TK_LPAREN ||
             (peek(&p, 1)->kind == TK_IDENT &&
              (strcmp(peek(&p, 1)->text, "volatile") == 0 ||
               strcmp(peek(&p, 1)->text, "__volatile__") == 0 ||
               strcmp(peek(&p, 1)->text, "inline") == 0 ||
               strcmp(peek(&p, 1)->text, "__inline__") == 0)))) {
            parse_top_asm(&p);
            continue;
        }
        if (at_kw(&p, "_Static_assert") || at_kw(&p, "static_assert")) {
            parse_static_assert(&p);
            continue;
        }
        parse_external(&p);
        if (p.pos == before) {
            perrf(&p, cur(&p), "unable to parse declaration");
            advance(&p);
        }
    }
    return cc->error_count > 0 ? -1 : 0;
}
