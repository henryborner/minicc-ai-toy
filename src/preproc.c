/* MiniCC compiler frontend - preprocessor (Milestone M3).
 *
 * 100% original MIT code.  Token based:
 *   - #include <...> (builtin headers first, then disk)
 *   - #include "..." (disk first, then builtin)
 *   - object-like and function-like #define, #undef
 *   - #ifdef/#ifndef/#if/#elif/#else/#endif with defined(), &&, ||, !,
 *     comparisons, arithmetic and ?:
 *   - comments and line splicing with accurate file:line:col tracking
 *
 * The output token stream is handed directly to the recursive-descent parser.
 */
/* M19d: glibc hides localtime_r() under strict -std=c11 unless a POSIX
 * feature-test macro is requested.  Windows/MSYS2 exposes it unconditionally,
 * which is why the Linux host build caught this.  Only the host libc headers
 * are affected; the freestanding/guest builds ignore the macro. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "minicc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int cc_parse_tokens(CcState *cc, TokenVec *toks);

#define PP_MAX_COND 64
#define PP_MAX_ARGS 32

typedef struct Cond {
    int parent_active;
    int active;
    int taken;
    int seen_else;
} Cond;

/* ------------------------------------------------------------------ */
/* Macro table                                                         */
/* ------------------------------------------------------------------ */

static Macro *macro_find(CcState *cc, const char *name)
{
    Macro *m;

    for (m = cc->macros; m; m = m->next) {
        if (m->name && strcmp(m->name, name) == 0)
            return m;
    }
    return NULL;
}

static void macro_remove(CcState *cc, const char *name)
{
    Macro **pp = &cc->macros;

    while (*pp) {
        Macro *m = *pp;
        if (m->name && strcmp(m->name, name) == 0) {
            *pp = m->next;
            tokvec_free(&m->body);
            return;
        }
        pp = &m->next;
    }
}

static int macro_param_index(Macro *m, const char *name)
{
    MacroParam *p;
    int i = 0;

    if (!m || !m->is_function)
        return -1;
    for (p = m->params; p; p = p->next, i++) {
        if (p->name && strcmp(p->name, name) == 0)
            return i;
    }
    return -1;
}

static Macro *macro_install(CcState *cc, const char *name)
{
    Macro *m;

    macro_remove(cc, name);
    m = (Macro *)cc_alloc(cc, (int)sizeof(Macro));
    m->name = cc_strdup(cc, name);
    tokvec_init(&m->body);
    m->next = cc->macros;
    cc->macros = m;
    return m;
}

/* Install a macro from its replacement text without touching the recorded
 * baseline definition (`cc->macro_base`).  Shared by `cc_define_macro` (which
 * also records the definition) and the per-translation-unit restore in
 * `cc_reset_tu` (M13a). */
static int macro_define_text(CcState *cc, const char *name, const char *value)
{
    TokenVec toks;
    Macro *m;
    int i;

    tokvec_init(&toks);
    if (value && value[0]) {
        if (cc_lex(cc, "<command-line>", value, (int)strlen(value), &toks) != 0) {
            tokvec_free(&toks);
            return -1;
        }
    }

    m = macro_install(cc, name);
    for (i = 0; i < toks.len; i++) {
        if (toks.data[i].kind != TK_NL && toks.data[i].kind != TK_EOF)
            tokvec_push(&m->body, &toks.data[i]);
    }
    tokvec_free(&toks);
    return 0;
}

/* M17a: GNU `__attribute__((...))` is now parsed by the parser so that
 * `packed` and `aligned(N)` take effect.  It is deliberately NOT turned into
 * an empty preprocessor macro any more: the parser consumes and classifies
 * every attribute, ignoring the ones it does not implement. */

int cc_define_macro(CcState *cc, const char *name, const char *value)
{
    MacroBase *b;

    if (!cc || !name || !name[0])
        return -1;
    if (macro_define_text(cc, name, value) != 0)
        return -1;

    /* M13a: remember the definition so `cc_reset_tu` can re-establish it for
     * every translation unit.  Predefined macros and `-D` options are the
     * only definitions that survive a `.c` file. */
    b = (MacroBase *)cc_alloc(cc, (int)sizeof(MacroBase));
    if (b) {
        b->name = cc_strdup(cc, name);
        b->value = cc_strdup(cc, value ? value : "");
        b->next = cc->macro_base;
        cc->macro_base = b;
    }
    return 0;
}

/* M13a: drop every macro and rebuild the predefined + `-D` baseline. */
static void macro_restore_base(CcState *cc)
{
    Macro *m;
    MacroBase *b;

    for (m = cc->macros; m; m = m->next)
        tokvec_free(&m->body);
    cc->macros = NULL;
    for (b = cc->macro_base; b; b = b->next)
        (void)macro_define_text(cc, b->name, b->value);
}

/* ------------------------------------------------------------------ */
/* Predefined standard feature-test macros (M8c/M8e)                   */
/* ------------------------------------------------------------------ */

/* ISO C23 __STDC_VERSION__ (M9d), plus the C11/C23 optional-feature macros
 * that describe this implementation (M12b final conformance audit).
 *
 * C11 <uchar.h> 6.4.1: char16_t / char32_t have UTF-16 / UTF-32 encoding.
 * The i386 MiniCC data model is ILP32 with 4-byte wchar_t (UTF-32).
 * MiniOS has no threads, so __STDC_NO_THREADS__ is predefined as 1.
 * ISO C23 6.10.9.3: `_Complex` is supported (M15d), so
 * __STDC_NO_COMPLEX__ is deliberately NOT defined. */
void cc_predefine_std_macros(CcState *cc)
{
    (void)cc_define_macro(cc, "__STDC_VERSION__", "202311L");
    (void)cc_define_macro(cc, "__STDC_NO_THREADS__", "1");
    (void)cc_define_macro(cc, "__STDC_UTF_16__", "1");
    (void)cc_define_macro(cc, "__STDC_UTF_32__", "1");
    /* ISO C23 6.10.10.2: __DATE__/__TIME__ are predefined macros.  Their
     * replacement lists are empty here because pp_expand_range synthesizes
     * the per-translation-unit string literal; the definitions make
     * `#ifdef __DATE__` / `defined(__TIME__)` behave correctly. */
    (void)cc_define_macro(cc, "__DATE__", "");
    (void)cc_define_macro(cc, "__TIME__", "");
    /* ISO C23 6.10.1: #embed / __has_embed result constants (M9b). */
    (void)cc_define_macro(cc, "__STDC_EMBED_NOT_FOUND__", "0");
    (void)cc_define_macro(cc, "__STDC_EMBED_FOUND__", "1");
    (void)cc_define_macro(cc, "__STDC_EMBED_EMPTY__", "2");
}

/* ISO C23 6.10.10.2 `__DATE__` / `__TIME__` (M15a).
 *
 * The snapshot is taken once per translation unit (cc_new / cc_reset_tu) so
 * every expansion in one unit yields the same string.  <time.h> is available
 * both from the host C library and from c/minicc/rt/include.  Windows' CRT
 * has no localtime_r(), so the host branch uses localtime() and copies the
 * result; the freestanding i386 and MiniCC self-host builds use localtime_r().
 * If no clock is available the deterministic fallback keeps the bootstrap
 * reproducible. */
void cc_init_datetime(CcState *cc)
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    static const char fallback_date[] = "Jan  1 2026";
    static const char fallback_time[] = "00:00:00";
    struct tm tmv;
    struct tm *tp = NULL;
    time_t now;
    int ok = 0;

    if (!cc)
        return;

    now = time(NULL);
    if (now != (time_t)-1) {
#if defined(_WIN32) && !defined(__MINICC__)
        /* The Windows CRT exposes localtime() but not the POSIX _r variant. */
        tp = localtime(&now);
        if (tp) {
            tmv = *tp;
            tp = &tmv;
        }
#else
        tp = localtime_r(&now, &tmv);
#endif
    }

    if (tp && tp->tm_mon >= 0 && tp->tm_mon <= 11 && tp->tm_mday >= 1 &&
        tp->tm_mday <= 31 && tp->tm_hour >= 0 && tp->tm_hour <= 23 &&
        tp->tm_min >= 0 && tp->tm_min <= 59 && tp->tm_sec >= 0 &&
        tp->tm_sec <= 60) {
        int year = tp->tm_year + 1900;
        if (year < 0)
            year = 0;
        else if (year > 9999)
            year = 9999;
        snprintf(cc->date_str, sizeof(cc->date_str), "%.3s %2d %04d",
                 months + tp->tm_mon * 3, tp->tm_mday, year);
        snprintf(cc->time_str, sizeof(cc->time_str), "%02d:%02d:%02d",
                 tp->tm_hour, tp->tm_min, tp->tm_sec);
        ok = (strlen(cc->date_str) == 11 && strlen(cc->time_str) == 8);
    }

    if (!ok) {
        memcpy(cc->date_str, fallback_date, sizeof(fallback_date));
        memcpy(cc->time_str, fallback_time, sizeof(fallback_time));
    }
}

/* ------------------------------------------------------------------ */
/* File helpers                                                        */
/* ------------------------------------------------------------------ */

static int read_whole_file(CcState *cc, const char *path, char **out, int *len)
{
    FILE *fp;
    Buf b;
    char chunk[4096];
    size_t n;

    *out = NULL;
    *len = 0;
    fp = fopen(path, "rb");
    if (!fp)
        return 0;
    buf_init(&b);
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0)
        buf_put(&b, chunk, (int)n);
    if (ferror(fp)) {
        fclose(fp);
        buf_free(&b);
        return 0;
    }
    fclose(fp);

    *len = b.len;
    *out = cc_strndup(cc, b.data ? b.data : "", b.len);
    buf_free(&b);
    return *out != NULL;
}

static const char *path_dirname(CcState *cc, const char *path)
{
    int i;
    int cut = -1;

    if (!path || path[0] == '<')
        return "";
    for (i = 0; path[i]; i++) {
        if (path[i] == '/' || path[i] == '\\')
            cut = i;
    }
    if (cut < 0) {
        if (path[1] == ':' && ((path[0] >= 'A' && path[0] <= 'Z') ||
                               (path[0] >= 'a' && path[0] <= 'z')))
            return cc_strndup(cc, path, 2);
        return "";
    }
    if (cut == 0) {
        char root[2];
        root[0] = path[0];
        root[1] = '\0';
        return cc_strdup(cc, root);
    }
    return cc_strndup(cc, path, cut);
}

static int path_is_absolute(const char *p)
{
    if (!p || !p[0])
        return 0;
    if (p[0] == '/' || p[0] == '\\')
        return 1;
    if (p[1] == ':' && ((p[0] >= 'A' && p[0] <= 'Z') ||
                        (p[0] >= 'a' && p[0] <= 'z')))
        return 1;
    return 0;
}

static char *path_join(CcState *cc, const char *dir, const char *name)
{
    Buf b;
    char *r;

    if (!dir || !dir[0] || path_is_absolute(name))
        return cc_strdup(cc, name);
    buf_init(&b);
    buf_puts(&b, dir);
    if (b.len > 0 && b.data[b.len - 1] != '/' && b.data[b.len - 1] != '\\')
        buf_putc(&b, '/');
    buf_puts(&b, name);
    r = cc_strndup(cc, b.data, b.len);
    buf_free(&b);
    return r;
}

static int file_readable(const char *path)
{
    FILE *fp;

    if (!path || !path[0])
        return 0;
    fp = fopen(path, "rb");
    if (!fp)
        return 0;
    fclose(fp);
    return 1;
}

/* Shared header search used by #include, #embed, __has_include and
 * __has_embed (M9b).  Search order per ISO C23 6.10.2:
 *   "name": directory of the including file, bare "name" (host cwd /
 *           MiniOS RAMFS+MiniFS flat namespace), then the -I directories.
 *   <name>: -I directories, then bare "name".
 * Returns an arena-owned path, or NULL when nothing is readable. */
static char *resolve_header_path(CcState *cc, const char *curfile,
                                 const char *name, int quoted)
{
    int i;

    if (!name || !name[0])
        return NULL;
    if (quoted) {
        const char *dir = path_dirname(cc, curfile);
        if (dir[0]) {
            char *p = path_join(cc, dir, name);
            if (file_readable(p))
                return p;
        }
        if (file_readable(name))
            return cc_strdup(cc, name);
    }
    for (i = 0; i < cc->n_include_dirs; i++) {
        char *p = path_join(cc, cc->include_dirs[i], name);
        if (file_readable(p))
            return p;
    }
    if (!quoted && file_readable(name))
        return cc_strdup(cc, name);
    return NULL;
}

/* Read a binary resource into a malloc-owned buffer so #embed can release
 * it immediately after emitting tokens.  Empty files return success with
 * *out == NULL and *len == 0.  Windows binary mode preserves 0x00, 0x1A,
 * CR/LF and 0xFF bytes exactly. */
static int read_raw_file(const char *path, unsigned char **out, int *len)
{
    FILE *fp;
    Buf b;
    char chunk[4096];
    size_t n;

    *out = NULL;
    *len = 0;
    fp = fopen(path, "rb");
    if (!fp)
        return 0;
    buf_init(&b);
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0)
        buf_put(&b, chunk, (int)n);
    if (ferror(fp)) {
        fclose(fp);
        buf_free(&b);
        return 0;
    }
    fclose(fp);
    *out = (unsigned char *)b.data;
    *len = b.len;
    return 1;
}


/* ------------------------------------------------------------------ */
/* Token spelling helpers                                              */
/* ------------------------------------------------------------------ */

static const char *tok_spell(Token *t)
{
    if (!t)
        return "";
    /* Digraph tokens carry their original spelling in t->text (M15a); normal
     * punctuation tokens point at the canonical cc_tok_text() spelling, so
     * preferring t->text is equivalent for them and exact for digraphs. */
    if (t->text && t->kind != TK_NL && t->kind != TK_EOF)
        return t->text;
    return cc_tok_text(t->kind);
}

static void spell_append(Buf *b, Token *t)
{
    int i;

    if (t->kind == TK_STR) {
        buf_putc(b, '"');
        if (t->text) {
            for (i = 0; i < t->len - 1 && t->text[i]; i++) {
                unsigned char c = (unsigned char)t->text[i];
                if (c == '"' || c == '\\')
                    buf_putc(b, '\\');
                if (c == '\n') {
                    buf_putc(b, '\\');
                    buf_putc(b, 'n');
                } else {
                    buf_putc(b, c);
                }
            }
        }
        buf_putc(b, '"');
    } else {
        buf_puts(b, tok_spell(t));
    }
}

/* ------------------------------------------------------------------ */
/* #if expression evaluator                                            */
/* ------------------------------------------------------------------ */

typedef struct IfEval {
    CcState *cc;
    Token *t;
    int n;
    int pos;
    int err;
    int quiet;          /* inside a short-circuited operand: no div diag */
    const char *file;
    int line;
    int col;
} IfEval;

static void ife_error(IfEval *e, const char *msg)
{
    if (!e->err)
        cc_error(e->cc, e->file, e->line, e->col, "%s", msg);
    e->err = 1;
}

static Token *ife_peek(IfEval *e)
{
    if (e->pos >= e->n)
        return NULL;
    return &e->t[e->pos];
}

static int ife_at(IfEval *e, TokKind k)
{
    Token *t = ife_peek(e);
    return t && t->kind == k;
}

typedef struct IfVal {
    uint64_t u;
    int uns;
} IfVal;

static IfVal ifv_make(uint64_t u, int uns)
{
    IfVal v;
    v.u = u;
    v.uns = uns ? 1 : 0;
    return v;
}

static IfVal ife_cond(IfEval *e);
static IfVal ife_unary(IfEval *e);

static IfVal ife_primary(IfEval *e)
{
    Token *t = ife_peek(e);

    if (!t) {
        ife_error(e, "unexpected end of #if expression");
        return ifv_make(0, 0);
    }
    if (t->kind == TK_NUM) {
        e->pos++;
        return ifv_make((uint64_t)t->ival, t->is_unsigned);
    }
    if (t->kind == TK_IDENT) {
        /* Undefined identifiers evaluate to zero in #if. */
        e->pos++;
        return ifv_make(0, 0);
    }
    if (t->kind == TK_LPAREN) {
        IfVal v;
        e->pos++;
        v = ife_cond(e);
        if (!ife_at(e, TK_RPAREN)) {
            ife_error(e, "expected ')' in #if expression");
            return v;
        }
        e->pos++;
        return v;
    }
    ife_error(e, "invalid token in #if expression");
    e->pos++;
    return ifv_make(0, 0);
}

static IfVal ife_unary(IfEval *e)
{
    Token *t = ife_peek(e);

    if (!t) {
        ife_error(e, "unexpected end of #if expression");
        return ifv_make(0, 0);
    }
    if (t->kind == TK_PLUS) {
        e->pos++;
        return ife_unary(e);
    }
    if (t->kind == TK_MINUS) {
        IfVal v;
        e->pos++;
        v = ife_unary(e);
        return ifv_make(0u - v.u, v.uns);
    }
    if (t->kind == TK_BANG) {
        IfVal v;
        e->pos++;
        v = ife_unary(e);
        return ifv_make(v.u == 0, 0);
    }
    if (t->kind == TK_TILDE) {
        IfVal v;
        e->pos++;
        v = ife_unary(e);
        return ifv_make(~v.u, v.uns);
    }
    return ife_primary(e);
}

static IfVal ife_mul(IfEval *e)
{
    IfVal v = ife_unary(e);
    for (;;) {
        Token *t = ife_peek(e);
        if (!t)
            return v;
        if (t->kind == TK_STAR) {
            IfVal r;
            e->pos++;
            r = ife_unary(e);
            v = ifv_make(v.u * r.u, v.uns || r.uns);
        } else if (t->kind == TK_SLASH || t->kind == TK_PERCENT) {
            IfVal r;
            int is_div = (t->kind == TK_SLASH);
            e->pos++;
            r = ife_unary(e);
            if (r.u == 0) {
                if (!e->quiet)
                    ife_error(e, "division by zero in #if expression");
                v = ifv_make(0, 0);
            } else if (v.uns || r.uns) {
                v = ifv_make(is_div ? v.u / r.u : v.u % r.u, 1);
            } else {
                int64_t a = (int64_t)v.u;
                int64_t b = (int64_t)r.u;
                if (a == INT64_MIN && b == -1) {
                    v = ifv_make(is_div ? (uint64_t)INT64_MIN : 0ull, 0);
                } else {
                    v = ifv_make((uint64_t)(is_div ? a / b : a % b), 0);
                }
            }
        } else {
            return v;
        }
    }
}

static IfVal ife_add(IfEval *e)
{
    IfVal v = ife_mul(e);
    for (;;) {
        Token *t = ife_peek(e);
        if (!t)
            return v;
        if (t->kind == TK_PLUS) {
            IfVal r;
            e->pos++;
            r = ife_mul(e);
            v = ifv_make(v.u + r.u, v.uns || r.uns);
        } else if (t->kind == TK_MINUS) {
            IfVal r;
            e->pos++;
            r = ife_mul(e);
            v = ifv_make(v.u - r.u, v.uns || r.uns);
        } else {
            return v;
        }
    }
}

static IfVal ife_shift(IfEval *e)
{
    IfVal v = ife_add(e);
    for (;;) {
        Token *t = ife_peek(e);
        if (!t)
            return v;
        if (t->kind == TK_SHL) {
            IfVal r;
            e->pos++;
            r = ife_add(e);
            v = ifv_make(v.u << (r.u & 63u), v.uns);
        } else if (t->kind == TK_SHR) {
            IfVal r;
            e->pos++;
            r = ife_add(e);
            if (v.uns)
                v = ifv_make(v.u >> (r.u & 63u), 1);
            else
                v = ifv_make((uint64_t)((int64_t)v.u >> (r.u & 63u)), 0);
        } else {
            return v;
        }
    }
}

static IfVal ife_rel(IfEval *e)
{
    IfVal v = ife_shift(e);
    for (;;) {
        Token *t = ife_peek(e);
        int op;
        if (!t)
            return v;
        if (t->kind == TK_LT) op = 1;
        else if (t->kind == TK_LE) op = 2;
        else if (t->kind == TK_GT) op = 3;
        else if (t->kind == TK_GE) op = 4;
        else return v;
        e->pos++;
        {
            IfVal r = ife_shift(e);
            int uns = v.uns || r.uns;
            int res;
            if (uns) {
                if (op == 1) res = v.u < r.u;
                else if (op == 2) res = v.u <= r.u;
                else if (op == 3) res = v.u > r.u;
                else res = v.u >= r.u;
            } else {
                int64_t a = (int64_t)v.u;
                int64_t b = (int64_t)r.u;
                if (op == 1) res = a < b;
                else if (op == 2) res = a <= b;
                else if (op == 3) res = a > b;
                else res = a >= b;
            }
            v = ifv_make((uint64_t)(res != 0), 0);
        }
    }
}

static IfVal ife_eq(IfEval *e)
{
    IfVal v = ife_rel(e);
    for (;;) {
        Token *t = ife_peek(e);
        if (!t)
            return v;
        if (t->kind == TK_EQ || t->kind == TK_NE) {
            int eqop = (t->kind == TK_EQ);
            IfVal r;
            e->pos++;
            r = ife_rel(e);
            v = ifv_make((uint64_t)(eqop ? (v.u == r.u) : (v.u != r.u)), 0);
        } else {
            return v;
        }
    }
}

static IfVal ife_band(IfEval *e)
{
    IfVal v = ife_eq(e);
    while (ife_at(e, TK_AMP)) {
        IfVal r;
        e->pos++;
        r = ife_eq(e);
        v = ifv_make(v.u & r.u, v.uns || r.uns);
    }
    return v;
}

static IfVal ife_bxor(IfEval *e)
{
    IfVal v = ife_band(e);
    while (ife_at(e, TK_CARET)) {
        IfVal r;
        e->pos++;
        r = ife_band(e);
        v = ifv_make(v.u ^ r.u, v.uns || r.uns);
    }
    return v;
}

static IfVal ife_bor(IfEval *e)
{
    IfVal v = ife_bxor(e);
    while (ife_at(e, TK_PIPE)) {
        IfVal r;
        e->pos++;
        r = ife_bxor(e);
        v = ifv_make(v.u | r.u, v.uns || r.uns);
    }
    return v;
}

static IfVal ife_land(IfEval *e)
{
    IfVal v = ife_bor(e);
    while (ife_at(e, TK_LAND)) {
        IfVal r;
        int old;
        e->pos++;
        old = e->quiet;
        if (v.u == 0)
            e->quiet = 1;
        r = ife_bor(e);
        e->quiet = old;
        v = ifv_make((uint64_t)(v.u != 0 && r.u != 0), 0);
    }
    return v;
}

static IfVal ife_lor(IfEval *e)
{
    IfVal v = ife_land(e);
    while (ife_at(e, TK_LOR)) {
        IfVal r;
        int old;
        e->pos++;
        old = e->quiet;
        if (v.u != 0)
            e->quiet = 1;
        r = ife_land(e);
        e->quiet = old;
        v = ifv_make((uint64_t)(v.u != 0 || r.u != 0), 0);
    }
    return v;
}

static IfVal ife_cond(IfEval *e)
{
    IfVal c = ife_lor(e);

    if (ife_at(e, TK_QUESTION)) {
        IfVal a;
        IfVal b;
        int old;
        e->pos++;
        old = e->quiet;
        if (c.u == 0)
            e->quiet = 1;
        a = ife_cond(e);
        e->quiet = old;
        if (!ife_at(e, TK_COLON)) {
            ife_error(e, "expected ':' in #if expression");
            return c.u ? a : ifv_make(0, 0);
        }
        e->pos++;
        old = e->quiet;
        if (c.u != 0)
            e->quiet = 1;
        b = ife_cond(e);
        e->quiet = old;
        return c.u ? a : b;
    }
    return c;
}

/* ------------------------------------------------------------------ */
/* Macro expansion                                                     */
/* ------------------------------------------------------------------ */

static void pp_expand_range(CcState *cc, Token *toks, int start, int end,
                            TokenVec *out, int depth);
static void pp_handle_pragma(CcState *cc, Token *toks, int start, int end);

/* ISO C23 6.10.11 `_Pragma("...")`: destringize the operand.  The lexer has
 * already decoded the literal contents, while a `#`-stringified operand still
 * carries the source escapes; deleting the enclosing quotes / encoding prefix
 * (when present) and replacing \" and \\ covers both forms. */
static char *pp_destringize(CcState *cc, Token *t)
{
    const char *s;
    char *out;
    int n;
    int i;
    int k = 0;

    if (!t || !t->text)
        return cc_strdup(cc, "");
    s = t->text;
    n = (int)strlen(s);
    if (n >= 3 && s[0] == 'u' && s[1] == '8' && s[2] == '"') {
        s += 3;
        n -= 3;
    } else if (n >= 2 && (s[0] == 'L' || s[0] == 'u' || s[0] == 'U') &&
               s[1] == '"') {
        s += 2;
        n -= 2;
    } else if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
        s++;
        n -= 2;
    }
    out = (char *)cc_alloc(cc, n + 1);
    if (!out)
        return NULL;
    for (i = 0; i < n; i++) {
        if (s[i] == '\\' && i + 1 < n &&
            (s[i + 1] == '"' || s[i + 1] == '\\')) {
            out[k++] = s[++i];
        } else {
            out[k++] = s[i];
        }
    }
    out[k] = '\0';
    return out;
}

/* Lex the destringized text and hand it to the ordinary #pragma machinery. */
static void pp_exec_pragma(CcState *cc, Token *loc, const char *text)
{
    TokenVec tv;

    tokvec_init(&tv);
    (void)cc_lex(cc, loc ? loc->file : "<_Pragma>", text ? text : "",
                 text ? (int)strlen(text) : 0, &tv);
    pp_handle_pragma(cc, tv.data, 0, tv.len);
    tokvec_free(&tv);
}

static void expand_append_arg(CcState *cc, TokenVec *arg, const Token *loc,
                              TokenVec *out, int depth)
{
    TokenVec e;
    int i;

    if (arg->len == 0)
        return;
    tokvec_init(&e);
    pp_expand_range(cc, arg->data, 0, arg->len, &e, depth + 1);
    for (i = 0; i < e.len; i++)
        tokvec_push_copy(out, &e.data[i], loc);
    tokvec_free(&e);
}

static char *stringify_arg(CcState *cc, Token *toks, int n)
{
    Buf b;
    char *r;
    int i;

    buf_init(&b);
    for (i = 0; i < n; i++) {
        if (toks[i].kind == TK_NL || toks[i].kind == TK_EOF ||
            toks[i].kind == TK_PLACEMARKER)
            continue;
        /* ISO C 6.10.4.2: leading/trailing whitespace is deleted and each
         * whitespace sequence between preprocessing tokens becomes one
         * space.  Inserting a space before *every* token corrupted the
         * spelling of macro-expanded arguments (`( PAINT_F ( 2 ) + 1 )`). */
        if (b.len > 0 && toks[i].space_before)
            buf_putc(&b, ' ');
        spell_append(&b, &toks[i]);
    }
    r = cc_strndup(cc, b.data ? b.data : "", b.len);
    buf_free(&b);
    return r;
}

static void paste_tokens(CcState *cc, TokenVec *out, Token *next,
                         const Token *loc)
{
    Buf b;
    TokenVec tv;
    Token *last;

    /* ISO C23 6.10.4.3 placemarker rules used by __VA_OPT__:
     *   lhs ## placemarker -> lhs
     *   placemarker ## rhs -> rhs
     *   placemarker ## placemarker -> placemarker */
    if (next->kind == TK_PLACEMARKER)
        return;
    if (out->len == 0) {
        /* Placemarker semantics: no left operand, keep the right one. */
        tokvec_push_copy(out, next, loc);
        return;
    }
    last = &out->data[out->len - 1];
    if (last->kind == TK_PLACEMARKER) {
        Token copy = *next;
        if (loc) {
            copy.file = loc->file;
            copy.line = loc->line;
            copy.col = loc->col;
        }
        out->data[out->len - 1] = copy;
        return;
    }
    buf_init(&b);
    spell_append(&b, last);
    spell_append(&b, next);
    tokvec_init(&tv);
    if (b.len == 0) {
        buf_free(&b);
        out->len--;
        return;
    }
    if (cc_lex(cc, loc ? loc->file : "<paste>", b.data, b.len, &tv) == 0 &&
        tv.len >= 2 && tv.data[1].kind == TK_EOF &&
        tv.data[0].kind != TK_NL && tv.data[0].kind != TK_EOF) {
        out->data[out->len - 1] = tv.data[0];
        out->data[out->len - 1].file = loc ? loc->file : "<paste>";
        out->data[out->len - 1].line = loc ? loc->line : 1;
        out->data[out->len - 1].col = loc ? loc->col : 1;
    } else {
        cc_error(cc, loc ? loc->file : "<paste>", loc ? loc->line : 1,
                 loc ? loc->col : 1,
                 "token pasting produced an invalid token");
    }
    tokvec_free(&tv);
    buf_free(&b);
}

static void expand_object(CcState *cc, Macro *m, const Token *loc,
                          TokenVec *out, int depth)
{
    TokenVec body;
    int i;

    tokvec_init(&body);
    for (i = 0; i < m->body.len; i++) {
        if (m->body.data[i].kind == TK_NL || m->body.data[i].kind == TK_EOF)
            continue;
        tokvec_push_copy(&body, &m->body.data[i], loc);
    }
    m->expanding = 1;
    pp_expand_range(cc, body.data, 0, body.len, out, depth + 1);
    m->expanding = 0;
    tokvec_free(&body);
}

/* ------------------------------------------------------------------ */
/* __VA_OPT__ support (ISO C23 6.10.4.2, M9b)                          */
/* ------------------------------------------------------------------ */

static void push_placemarker(TokenVec *out, const Token *loc)
{
    Token pm;

    memset(&pm, 0, sizeof(pm));
    pm.kind = TK_PLACEMARKER;
    pm.file = loc ? loc->file : "<macro>";
    pm.line = loc ? loc->line : 1;
    pm.col = loc ? loc->col : 1;
    pm.text = (char *)cc_tok_text(TK_PLACEMARKER);
    tokvec_push(out, &pm);
}

static void push_comma(TokenVec *out, const Token *loc)
{
    Token comma;

    memset(&comma, 0, sizeof(comma));
    comma.kind = TK_COMMA;
    comma.file = loc ? loc->file : "<macro>";
    comma.line = loc ? loc->line : 1;
    comma.col = loc ? loc->col : 1;
    comma.text = (char *)cc_tok_text(TK_COMMA);
    comma.len = 1;
    tokvec_push(out, &comma);
}

/* Position of the '(' that must follow __VA_OPT__, or -1. */
static int va_opt_open(Token *toks, int k, int end)
{
    int j = k + 1;

    while (j < end && (toks[j].kind == TK_NL || toks[j].kind == TK_EOF))
        j++;
    if (j < end && toks[j].kind == TK_LPAREN)
        return j;
    return -1;
}

/* Matching ')' for an already-located '(' (balanced nested parentheses). */
static int va_opt_close(Token *toks, int open, int end)
{
    int depth = 1;
    int j;

    for (j = open + 1; j < end; j++) {
        if (toks[j].kind == TK_LPAREN)
            depth++;
        else if (toks[j].kind == TK_RPAREN) {
            depth--;
            if (depth == 0)
                return j;
        }
    }
    return -1;
}

/* ISO C23 __VA_OPT__ decides emptiness after macro expansion of the
 * variadic argument tokens, so `#define EMPTY` + M(1, EMPTY) is empty. */
static int macro_variadic_empty(CcState *cc, Macro *m, TokenVec *args,
                                int nargs, int depth)
{
    TokenVec all;
    TokenVec exp;
    int a;
    int i;
    int was_expanding;

    if (nargs <= m->nparams)
        return 1;

    tokvec_init(&all);
    for (a = m->nparams; a < nargs; a++) {
        if (a > m->nparams)
            push_comma(&all, NULL);
        for (i = 0; i < args[a].len; i++) {
            if (args[a].data[i].kind == TK_NL ||
                args[a].data[i].kind == TK_EOF)
                continue;
            tokvec_push(&all, &args[a].data[i]);
        }
    }
    if (all.len == 0) {
        tokvec_free(&all);
        return 1;
    }

    tokvec_init(&exp);
    was_expanding = m->expanding;
    m->expanding = 1;
    pp_expand_range(cc, all.data, 0, all.len, &exp, depth + 1);
    m->expanding = was_expanding;
    i = exp.len;
    tokvec_free(&all);
    tokvec_free(&exp);
    return i == 0;
}

static char *stringify_expanded(CcState *cc, TokenVec *content, int depth)
{
    TokenVec exp;
    char *s;

    tokvec_init(&exp);
    pp_expand_range(cc, content->data, 0, content->len, &exp, depth + 1);
    s = stringify_arg(cc, exp.data, exp.len);
    tokvec_free(&exp);
    return s;
}

/* Expand a macro replacement-list token range, substituting parameters,
 * __VA_ARGS__, # and ##.  `nested_va_opt` is non-zero while expanding the
 * content of a __VA_OPT__ (where a further __VA_OPT__ is ill-formed). */
static void expand_repl_range(CcState *cc, Macro *m, TokenVec *args,
                              int nargs, const Token *loc,
                              Token *toks, int start, int end,
                              TokenVec *out, int depth,
                              int va_empty, int nested_va_opt)
{
    int fixed = m ? m->nparams : 0;
    int i = start;

    while (i < end) {
        Token *t = &toks[i];

        if (t->kind == TK_NL || t->kind == TK_EOF) {
            i++;
            continue;
        }

        if (t->kind == TK_HASH) {
            int j = i + 1;
            while (j < end &&
                   (toks[j].kind == TK_NL || toks[j].kind == TK_EOF))
                j++;
            if (j < end && toks[j].kind == TK_IDENT &&
                strcmp(toks[j].text, "__VA_OPT__") == 0) {
                int open = va_opt_open(toks, j, end);
                int close = open >= 0 ? va_opt_close(toks, open, end) : -1;
                TokenVec content;
                char *s;
                Token nt;

                if (!m || !m->is_variadic)
                    cc_error(cc, toks[j].file, toks[j].line, toks[j].col,
                             "__VA_OPT__ used in a non-variadic macro");
                if (open < 0 || close < 0) {
                    cc_error(cc, toks[j].file, toks[j].line, toks[j].col,
                             "__VA_OPT__ must be followed by '('");
                    i = j + 1;
                    continue;
                }
                if (nested_va_opt)
                    cc_error(cc, toks[j].file, toks[j].line, toks[j].col,
                             "nested __VA_OPT__ is not allowed");
                tokvec_init(&content);
                expand_repl_range(cc, m, args, nargs, loc, toks, open + 1,
                                  close, &content, depth + 1, va_empty, 1);
                if (va_empty && !nested_va_opt) {
                    tokvec_free(&content);
                    tokvec_init(&content);
                }
                s = stringify_expanded(cc, &content, depth);
                memset(&nt, 0, sizeof(nt));
                nt.kind = TK_STR;
                nt.file = loc ? loc->file : toks[j].file;
                nt.line = loc ? loc->line : toks[j].line;
                nt.col = loc ? loc->col : toks[j].col;
                nt.text = s;
                nt.len = (int)strlen(s) + 1;
                tokvec_push(out, &nt);
                tokvec_free(&content);
                i = close + 1;
                continue;
            }
            if (j < end && toks[j].kind == TK_IDENT) {
                int pi = macro_param_index(m, toks[j].text);
                if (pi >= 0) {
                    char *s;
                    Token nt;

                    if (pi < nargs)
                        s = stringify_arg(cc, args[pi].data, args[pi].len);
                    else
                        s = cc_strdup(cc, "");
                    memset(&nt, 0, sizeof(nt));
                    nt.kind = TK_STR;
                    nt.file = loc ? loc->file : toks[j].file;
                    nt.line = loc ? loc->line : toks[j].line;
                    nt.col = loc ? loc->col : toks[j].col;
                    nt.text = s;
                    nt.len = (int)strlen(s) + 1;
                    tokvec_push(out, &nt);
                    i = j + 1;
                    continue;
                }
                if (m && m->is_variadic &&
                    strcmp(toks[j].text, "__VA_ARGS__") == 0) {
                    Buf vb;
                    Token nt;
                    int a;

                    buf_init(&vb);
                    for (a = fixed; a < nargs; a++) {
                        char *one = stringify_arg(cc, args[a].data,
                                                  args[a].len);
                        if (a > fixed)
                            buf_puts(&vb, ", ");
                        buf_puts(&vb, one);
                    }
                    memset(&nt, 0, sizeof(nt));
                    nt.kind = TK_STR;
                    nt.file = loc ? loc->file : toks[j].file;
                    nt.line = loc ? loc->line : toks[j].line;
                    nt.col = loc ? loc->col : toks[j].col;
                    nt.text = cc_strndup(cc, vb.data ? vb.data : "", vb.len);
                    nt.len = vb.len + 1;
                    tokvec_push(out, &nt);
                    buf_free(&vb);
                    i = j + 1;
                    continue;
                }
            }
            tokvec_push_copy(out, t, loc);
            i++;
            continue;
        }

        if (t->kind == TK_HASHHASH) {
            int j = i + 1;
            while (j < end &&
                   (toks[j].kind == TK_NL || toks[j].kind == TK_EOF))
                j++;
            if (j < end) {
                Token *nx = &toks[j];

                if (nx->kind == TK_IDENT &&
                    strcmp(nx->text, "__VA_OPT__") == 0) {
                    int open = va_opt_open(toks, j, end);
                    int close = open >= 0 ? va_opt_close(toks, open, end)
                                          : -1;
                    TokenVec content;
                    int k;

                    if (!m || !m->is_variadic)
                        cc_error(cc, nx->file, nx->line, nx->col,
                                 "__VA_OPT__ used in a non-variadic macro");
                    if (open < 0 || close < 0) {
                        cc_error(cc, nx->file, nx->line, nx->col,
                                 "__VA_OPT__ must be followed by '('");
                        i = j + 1;
                        continue;
                    }
                    if (nested_va_opt)
                        cc_error(cc, nx->file, nx->line, nx->col,
                                 "nested __VA_OPT__ is not allowed");
                    tokvec_init(&content);
                    expand_repl_range(cc, m, args, nargs, loc, toks,
                                      open + 1, close, &content, depth + 1,
                                      va_empty, 1);
                    if (va_empty && !nested_va_opt) {
                        tokvec_free(&content);
                        tokvec_init(&content);
                    }
                    if (content.len > 0) {
                        paste_tokens(cc, out, &content.data[0], loc);
                        for (k = 1; k < content.len; k++)
                            tokvec_push_copy(out, &content.data[k], loc);
                    }
                    /* Empty content: lhs ## placemarker -> lhs. */
                    tokvec_free(&content);
                    i = close + 1;
                    continue;
                }

                {
                    int pi = (nx->kind == TK_IDENT)
                                 ? macro_param_index(m, nx->text) : -1;
                    if (pi >= 0) {
                        if (pi < nargs && args[pi].len > 0)
                            paste_tokens(cc, out, &args[pi].data[0], loc);
                        i = j + 1;
                        continue;
                    }
                }
                if (m && m->is_variadic && nx->kind == TK_IDENT &&
                    strcmp(nx->text, "__VA_ARGS__") == 0) {
                    if (nargs > fixed && args[nargs - 1].len > 0)
                        paste_tokens(cc, out,
                                     &args[nargs - 1].data[
                                         args[nargs - 1].len - 1], loc);
                    i = j + 1;
                    continue;
                }
                paste_tokens(cc, out, nx, loc);
                i = j + 1;
                continue;
            }
            i++;
            continue;
        }

        if (t->kind == TK_IDENT && strcmp(t->text, "__VA_OPT__") == 0) {
            int open = va_opt_open(toks, i, end);
            int close = open >= 0 ? va_opt_close(toks, open, end) : -1;
            TokenVec content;
            int k;

            if (!m || !m->is_variadic)
                cc_error(cc, t->file, t->line, t->col,
                         "__VA_OPT__ used in a non-variadic macro");
            if (open < 0 || close < 0) {
                cc_error(cc, t->file, t->line, t->col,
                         "__VA_OPT__ must be followed by '('");
                i++;
                continue;
            }
            if (nested_va_opt)
                cc_error(cc, t->file, t->line, t->col,
                         "nested __VA_OPT__ is not allowed");
            tokvec_init(&content);
            expand_repl_range(cc, m, args, nargs, loc, toks, open + 1, close,
                              &content, depth + 1, va_empty, 1);
            if (va_empty && !nested_va_opt) {
                tokvec_free(&content);
                tokvec_init(&content);
            }
            if (content.len == 0) {
                push_placemarker(out, loc ? loc : t);
            } else {
                for (k = 0; k < content.len; k++)
                    tokvec_push_copy(out, &content.data[k], loc);
            }
            tokvec_free(&content);
            i = close + 1;
            continue;
        }

        if (t->kind == TK_IDENT) {
            int pi = macro_param_index(m, t->text);

            if (pi >= 0) {
                if (pi < nargs)
                    expand_append_arg(cc, &args[pi], loc, out, depth);
                i++;
                continue;
            }
            if (m && m->is_variadic &&
                strcmp(t->text, "__VA_ARGS__") == 0) {
                int a;
                for (a = fixed; a < nargs; a++) {
                    if (a > fixed)
                        push_comma(out, loc);
                    expand_append_arg(cc, &args[a], loc, out, depth);
                }
                i++;
                continue;
            }
        }

        tokvec_push_copy(out, t, loc);
        i++;
    }
}

static void expand_function(CcState *cc, Macro *m, const Token *loc,
                            TokenVec *args, int nargs,
                            TokenVec *out, int depth)
{
    TokenVec subst;
    TokenVec clean;
    int fixed = m->nparams;
    int va_empty;
    int i;

    if ((!m->is_variadic && nargs != fixed) ||
        (m->is_variadic && nargs < fixed)) {
        cc_error(cc, loc->file, loc->line, loc->col,
                 "macro '%s' expects %d argument%s, got %d",
                 m->name, fixed, fixed == 1 ? "" : "s", nargs);
    }

    va_empty = m->is_variadic
                   ? macro_variadic_empty(cc, m, args, nargs, depth)
                   : 1;

    tokvec_init(&subst);
    expand_repl_range(cc, m, args, nargs, loc, m->body.data, 0, m->body.len,
                      &subst, depth, va_empty, 0);

    /* Placemarkers are a preprocessor concept only: strip them before the
     * replacement list is macro-expanded and emitted to the parser. */
    tokvec_init(&clean);
    for (i = 0; i < subst.len; i++) {
        if (subst.data[i].kind == TK_PLACEMARKER)
            continue;
        tokvec_push_copy(&clean, &subst.data[i], NULL);
    }
    tokvec_free(&subst);

    m->expanding = 1;
    pp_expand_range(cc, clean.data, 0, clean.len, out, depth + 1);
    m->expanding = 0;
    tokvec_free(&clean);
}

static int collect_args(CcState *cc, Token *toks, int open, int end,
                        TokenVec *args, int *nargs_out, int *after_out)
{
    int i = open + 1;
    int depth = 1;
    int nargs = 0;
    int started = 0;

    *nargs_out = 0;
    *after_out = end;

    while (i < end) {
        Token *t = &toks[i];

        if (t->kind == TK_NL || t->kind == TK_EOF) {
            i++;
            continue;
        }

        if (!started) {
            if (nargs >= PP_MAX_ARGS) {
                cc_error(cc, t->file, t->line, t->col,
                         "too many macro arguments (max %d)", PP_MAX_ARGS);
                *nargs_out = nargs;
                *after_out = end;
                return 1;
            }
            tokvec_init(&args[nargs]);
            if (t->kind == TK_RPAREN && depth == 1) {
                if (nargs == 0) {
                    i++;
                    *nargs_out = 0;
                    *after_out = i;
                    return 0;
                }
                nargs++;
                i++;
                *nargs_out = nargs;
                *after_out = i;
                return 0;
            }
            started = 1;
        }

        if (t->kind == TK_LPAREN) {
            depth++;
            tokvec_push(&args[nargs], t);
            i++;
            continue;
        }
        if (t->kind == TK_RPAREN) {
            depth--;
            if (depth == 0) {
                nargs++;
                i++;
                *nargs_out = nargs;
                *after_out = i;
                return 0;
            }
            tokvec_push(&args[nargs], t);
            i++;
            continue;
        }
        if (t->kind == TK_COMMA && depth == 1) {
            nargs++;
            started = 0;
            i++;
            if (nargs >= PP_MAX_ARGS) {
                cc_error(cc, t->file, t->line, t->col,
                         "too many macro arguments (max %d)", PP_MAX_ARGS);
                *nargs_out = nargs;
                *after_out = end;
                return 1;
            }
            continue;
        }
        tokvec_push(&args[nargs], t);
        i++;
    }

    cc_error(cc, toks[open].file, toks[open].line, toks[open].col,
             "unterminated macro argument list");
    if (started)
        nargs++;
    *nargs_out = nargs;
    *after_out = end;
    return 1;
}

/* Persistent blue-paint bookkeeping (ISO C 6.10.4.2). */
static int token_painted(const Token *t, const char *name)
{
    int i;
    if (!t || !name)
        return 0;
    for (i = 0; i < (int)(sizeof(t->paint) / sizeof(t->paint[0])); i++) {
        if (t->paint[i] && strcmp(t->paint[i], name) == 0)
            return 1;
    }
    return 0;
}

static void token_paint(Token *t, const char *name)
{
    int i;
    if (!t || !name || token_painted(t, name))
        return;
    for (i = 0; i < (int)(sizeof(t->paint) / sizeof(t->paint[0])); i++) {
        if (!t->paint[i]) {
            t->paint[i] = name;
            return;
        }
    }
}

/* ISO C 6.10.4.2: a macro replacement list is rescanned together with the
 * rest of the source.  This implementation expands a replacement list in
 * isolation, so a macro name that lands at the end of the expansion must
 * still be able to consume a following '(' from the caller's token stream
 * (`#define AB(x) ...` reached through CAT(A,B)(x)).  Re-expand that boundary
 * until it settles. */
static int pp_boundary_open(CcState *cc, TokenVec *out, Token *toks,
                            int i, int end)
{
    Token *last;
    Macro *m;
    int j;

    if (!out || out->len == 0)
        return -1;
    last = &out->data[out->len - 1];
    if (last->kind != TK_IDENT)
        return -1;
    m = macro_find(cc, last->text);
    if (!m || !m->is_function || m->expanding ||
        token_painted(last, m->name))
        return -1;
    j = i;
    while (j < end && toks[j].kind == TK_NL)
        j++;
    if (j >= end || toks[j].kind != TK_LPAREN)
        return -1;
    return j;
}

static int pp_rescan_boundary(CcState *cc, Token *toks, int i, int end,
                              TokenVec *out, int depth)
{
    int j;

    while ((j = pp_boundary_open(cc, out, toks, i, end)) >= 0) {
        TokenVec args[PP_MAX_ARGS];
        int nargs = 0;
        int after = j;
        int eff;
        int k;
        Token name = out->data[out->len - 1];
        Macro *m = macro_find(cc, name.text);

        out->len--;
        if (collect_args(cc, toks, j, end, args, &nargs, &after) != 0) {
            for (k = 0; k < nargs; k++)
                tokvec_free(&args[k]);
            tokvec_push(out, &name);
            break;
        }
        eff = nargs;
        if (nargs == 0 && m->nparams > 0) {
            tokvec_init(&args[0]);
            nargs = 1;
            eff = 1;
        } else if (nargs == 1 && args[0].len == 0 && m->nparams == 0) {
            eff = 0;
        }
        expand_function(cc, m, &name, args, eff, out, depth);
        for (k = 0; k < nargs; k++)
            tokvec_free(&args[k]);
        i = after;
    }
    return i;
}

static void pp_expand_range(CcState *cc, Token *toks, int start, int end,
                            TokenVec *out, int depth)
{
    int i = start;

    if (depth > CC_MAX_MACRO_DEPTH) {
        if (depth == CC_MAX_MACRO_DEPTH + 1 && toks && start < end)
            cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                     "macro expansion nested too deeply");
        return;
    }

    while (i < end) {
        Token *t = &toks[i];

        if (t->kind == TK_NL || t->kind == TK_EOF) {
            i++;
            continue;
        }

        if (t->kind == TK_STRAY) {
            cc_error(cc, t->file, t->line, t->col,
                     "stray character in program");
            i++;
            continue;
        }

        if (t->kind == TK_IDENT) {
            Macro *m;

            /* ISO C23 6.10.11 `_Pragma ( string-literal )`: consume all four
             * tokens and dispatch the destringized text through #pragma. */
            if (strcmp(t->text, "_Pragma") == 0) {
                int j = i + 1;
                int k;
                while (j < end && toks[j].kind == TK_NL)
                    j++;
                if (j < end && toks[j].kind == TK_LPAREN) {
                    k = j + 1;
                    while (k < end && toks[k].kind == TK_NL)
                        k++;
                    if (k < end && toks[k].kind == TK_STR) {
                        int r = k + 1;
                        while (r < end && toks[r].kind == TK_NL)
                            r++;
                        if (r < end && toks[r].kind == TK_RPAREN) {
                            char *txt = pp_destringize(cc, &toks[k]);
                            pp_exec_pragma(cc, t, txt);
                            i = r + 1;
                            continue;
                        }
                        cc_error(cc, toks[k].file, toks[k].line, toks[k].col,
                                 "expected ')' after the _Pragma string");
                        i = r < end ? r + 1 : r;
                        continue;
                    }
                    cc_error(cc, t->file, t->line, t->col,
                             "_Pragma requires a string literal operand");
                    i = k;
                    continue;
                }
                cc_error(cc, t->file, t->line, t->col,
                         "expected '(' after _Pragma");
                i++;
                continue;
            }

            /* ISO C23 6.10.10.2 mandatory predefined macros.  Their values
             * are snapshots taken once per translation unit. */
            if (strcmp(t->text, "__DATE__") == 0 ||
                strcmp(t->text, "__TIME__") == 0) {
                Token nt;
                int is_date = (t->text[2] == 'D');
                const char *s = is_date ? cc->date_str : cc->time_str;
                memset(&nt, 0, sizeof(nt));
                nt.kind = TK_STR;
                nt.file = t->file;
                nt.line = t->line;
                nt.col = t->col;
                nt.text = (char *)s;
                nt.len = is_date ? 12 : 9;
                nt.str_enc = STR_NONE;
                tokvec_push(out, &nt);
                i++;
                continue;
            }

            if (strcmp(t->text, "__LINE__") == 0) {
                Token nt;
                char *buf = (char *)cc_alloc(cc, 24);
                snprintf(buf, 24, "%d", t->line);
                memset(&nt, 0, sizeof(nt));
                nt.kind = TK_NUM;
                nt.file = t->file;
                nt.line = t->line;
                nt.col = t->col;
                nt.text = buf;
                nt.len = (int)strlen(buf);
                nt.ival = t->line;
                tokvec_push(out, &nt);
                i++;
                continue;
            }
            if (strcmp(t->text, "__FILE__") == 0) {
                Token nt;
                const char *src = t->file ? t->file : "";
                int n = (int)strlen(src);
                char *buf = (char *)cc_alloc(cc, n + 3);
                int k = 0;
                buf[k++] = '"';
                for (int q = 0; q < n; q++) {
                    if (src[q] == '"' || src[q] == '\\')
                        buf[k++] = '\\';
                    buf[k++] = src[q];
                }
                buf[k++] = '"';
                buf[k] = '\0';
                memset(&nt, 0, sizeof(nt));
                nt.kind = TK_STR;
                nt.file = t->file;
                nt.line = t->line;
                nt.col = t->col;
                nt.text = buf;
                nt.len = k;
                tokvec_push(out, &nt);
                i++;
                continue;
            }

            m = macro_find(cc, t->text);

            if (m && !m->expanding && !token_painted(t, m->name)) {
                if (!m->is_function) {
                    expand_object(cc, m, t, out, depth);
                    i = pp_rescan_boundary(cc, toks, i + 1, end, out, depth);
                    continue;
                }

                {
                    int j = i + 1;
                    while (j < end && toks[j].kind == TK_NL)
                        j++;
                    if (j < end && toks[j].kind == TK_LPAREN) {
                        TokenVec args[PP_MAX_ARGS];
                        int nargs = 0;
                        int after = j;
                        int k;

                        if (collect_args(cc, toks, j, end, args, &nargs,
                                         &after) == 0) {
                            int eff = nargs;
                            if (nargs == 0 && m->nparams > 0) {
                                /* F() supplies one empty argument to F(x). */
                                tokvec_init(&args[0]);
                                nargs = 1;
                                eff = 1;
                            } else if (nargs == 1 && args[0].len == 0 &&
                                       m->nparams == 0) {
                                eff = 0;
                            }
                            expand_function(cc, m, t, args, eff, out, depth);
                            for (k = 0; k < nargs; k++)
                                tokvec_free(&args[k]);
                            i = pp_rescan_boundary(cc, toks, after, end, out,
                                                   depth);
                            continue;
                        }
                        for (k = 0; k < nargs; k++)
                            tokvec_free(&args[k]);
                    }
                }
            }
        }

        tokvec_push_copy(out, t, NULL);
        if (t->kind == TK_IDENT) {
            Macro *pm = macro_find(cc, t->text);
            if (pm && pm->expanding)
                token_paint(&out->data[out->len - 1], pm->name);
        }
        i++;
    }
}

/* ------------------------------------------------------------------ */
/* #embed / __has_embed support (ISO C23 6.10.3, M9b)                  */
/* ------------------------------------------------------------------ */

typedef struct EmbedParams {
    int has_limit;
    uint64_t limit;
    int limit_negative;
    TokenVec prefix;
    TokenVec suffix;
    TokenVec if_empty;
    int bad;
} EmbedParams;

static IfVal pp_eval_if_val(CcState *cc, Token *toks, int start, int end,
                            int *err);

static void embed_params_init(EmbedParams *p)
{
    memset(p, 0, sizeof(*p));
    tokvec_init(&p->prefix);
    tokvec_init(&p->suffix);
    tokvec_init(&p->if_empty);
}

static void embed_params_free(EmbedParams *p)
{
    tokvec_free(&p->prefix);
    tokvec_free(&p->suffix);
    tokvec_free(&p->if_empty);
}

static void embed_copy_tokens(TokenVec *dst, Token *toks, int start, int end)
{
    int i;

    for (i = start; i < end; i++) {
        if (toks[i].kind == TK_NL || toks[i].kind == TK_EOF)
            continue;
        tokvec_push(dst, &toks[i]);
    }
}

/* Parse the optional C23 embed parameters (limit/prefix/suffix/if_empty) in
 * any order.  `quiet` suppresses diagnostics for __has_embed, which reports
 * an unknown parameter as __STDC_EMBED_NOT_FOUND__ instead. */
static int embed_parse_params(CcState *cc, Token *toks, int start, int end,
                              EmbedParams *p, int quiet)
{
    int i = start;

    while (i < end) {
        Token *t = &toks[i];
        int open;
        int close = -1;
        int depth;
        int j;
        const char *pname;

        if (t->kind == TK_NL || t->kind == TK_EOF) {
            i++;
            continue;
        }
        if (t->kind != TK_IDENT) {
            if (!quiet)
                cc_error(cc, t->file, t->line, t->col,
                         "expected an #embed parameter");
            p->bad = 1;
            return 0;
        }
        pname = t->text;
        j = i + 1;
        while (j < end && (toks[j].kind == TK_NL || toks[j].kind == TK_EOF))
            j++;
        if (j >= end || toks[j].kind != TK_LPAREN) {
            if (!quiet)
                cc_error(cc, t->file, t->line, t->col,
                         "#embed parameter '%s' requires '('", pname);
            p->bad = 1;
            return 0;
        }
        open = j;
        depth = 1;
        for (j = open + 1; j < end; j++) {
            if (toks[j].kind == TK_LPAREN) {
                depth++;
            } else if (toks[j].kind == TK_RPAREN) {
                depth--;
                if (depth == 0) {
                    close = j;
                    break;
                }
            }
        }
        if (close < 0) {
            if (!quiet)
                cc_error(cc, t->file, t->line, t->col,
                         "unterminated #embed parameter '%s'", pname);
            p->bad = 1;
            return 0;
        }
        if (strcmp(pname, "limit") == 0) {
            int ev_err = 0;
            IfVal v = pp_eval_if_val(cc, toks, open + 1, close, &ev_err);

            if (ev_err) {
                p->bad = 1;
                return 0;
            }
            p->has_limit = 1;
            if (!v.uns && (int64_t)v.u < 0) {
                p->limit_negative = 1;
                p->bad = 1;
                if (!quiet)
                    cc_error(cc, t->file, t->line, t->col,
                             "#embed limit must not be negative");
            } else {
                p->limit = v.u;
            }
        } else if (strcmp(pname, "prefix") == 0) {
            embed_copy_tokens(&p->prefix, toks, open + 1, close);
        } else if (strcmp(pname, "suffix") == 0) {
            embed_copy_tokens(&p->suffix, toks, open + 1, close);
        } else if (strcmp(pname, "if_empty") == 0) {
            embed_copy_tokens(&p->if_empty, toks, open + 1, close);
        } else {
            if (!quiet)
                cc_error(cc, t->file, t->line, t->col,
                         "unknown #embed parameter '%s'", pname);
            p->bad = 1;
            return 0;
        }
        i = close + 1;
    }
    return 1;
}

/* Parse "name" / <name> into a flat name.  Macro-expanded names simply
 * arrive as a TK_STR from pp_expand_range before this helper runs. */
static int embed_parse_name(CcState *cc, Token *toks, int start, int end,
                            int quiet, char *name, int cap, int *after,
                            int *quoted_out)
{
    int i = start;
    int n = 0;

    while (i < end && (toks[i].kind == TK_NL || toks[i].kind == TK_EOF))
        i++;
    if (i < end && toks[i].kind == TK_STR) {
        int k;

        *quoted_out = 1;
        for (k = 0; k < toks[i].len - 1 && toks[i].text[k] &&
                    n < cap - 1; k++)
            name[n++] = toks[i].text[k];
        i++;
    } else if (i < end && toks[i].kind == TK_LT) {
        *quoted_out = 0;
        i++;
        while (i < end && toks[i].kind != TK_GT) {
            if (toks[i].kind != TK_NL && toks[i].kind != TK_EOF) {
                const char *s = tok_spell(&toks[i]);
                while (*s && n < cap - 1)
                    name[n++] = *s++;
            }
            i++;
        }
        if (i >= end || toks[i].kind != TK_GT) {
            if (!quiet && start < end)
                cc_error(cc, toks[start].file, toks[start].line,
                         toks[start].col,
                         "expected '>' after #embed file name");
            return 0;
        }
        i++;
    } else {
        if (!quiet && start < end)
            cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                     "expected <file> or \"file\" after #embed");
        return 0;
    }
    name[n] = '\0';
    if (n == 0) {
        if (!quiet && start < end)
            cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                     "empty #embed file name");
        return 0;
    }
    *after = i;
    return 1;
}

/* Load an embed resource.  On success the caller owns *raw_out (free) and
 * must call embed_params_free(p).  On failure p is already freed. */
static int embed_load(CcState *cc, const char *curfile, Token *toks,
                      int start, int end, int quiet, EmbedParams *p,
                      unsigned char **raw_out, int *raw_len_out, int *eff_out)
{
    char name[256];
    int after = start;
    int quoted = 0;
    char *path;
    unsigned char *raw = NULL;
    int rawlen = 0;
    int eff;

    *raw_out = NULL;
    *raw_len_out = 0;
    *eff_out = 0;
    embed_params_init(p);
    if (!embed_parse_name(cc, toks, start, end, quiet, name,
                          (int)sizeof(name), &after, &quoted)) {
        embed_params_free(p);
        return 0;
    }
    if (!embed_parse_params(cc, toks, after, end, p, quiet)) {
        embed_params_free(p);
        return 0;
    }
    path = resolve_header_path(cc, curfile, name, quoted);
    if (!path) {
        if (!quiet && start < end)
            cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                     "embed file not found: %s", name);
        embed_params_free(p);
        return 0;
    }
    if (!read_raw_file(path, &raw, &rawlen)) {
        if (!quiet && start < end)
            cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                     "cannot read embed file: %s", name);
        embed_params_free(p);
        return 0;
    }
    eff = rawlen;
    if (p->has_limit) {
        if (p->limit_negative)
            eff = 0;
        else if (p->limit < (uint64_t)rawlen)
            eff = (int)p->limit;
    }
    *raw_out = raw;
    *raw_len_out = rawlen;
    *eff_out = eff;
    return 1;
}

/* #embed directive: emit comma-separated integer constants plus the
 * prefix/suffix/if_empty token sequences. */
static void pp_embed(CcState *cc, const char *curfile, Token *toks,
                     int start, int end, TokenVec *out)
{
    TokenVec exp;
    EmbedParams p;
    unsigned char *raw = NULL;
    int rawlen = 0;
    int eff = 0;
    Token loc;
    int i;

    memset(&loc, 0, sizeof(loc));
    if (start < end) {
        loc = toks[start];
    } else {
        cc_error(cc, curfile, 1, 1,
                 "expected a file name after #embed");
        return;
    }

    tokvec_init(&exp);
    pp_expand_range(cc, toks, start, end, &exp, 0);
    if (!embed_load(cc, curfile, exp.data, 0, exp.len, 0, &p,
                    &raw, &rawlen, &eff)) {
        tokvec_free(&exp);
        return;
    }

    if (eff == 0) {
        for (i = 0; i < p.if_empty.len; i++)
            tokvec_push_copy(out, &p.if_empty.data[i], &loc);
    } else {
        for (i = 0; i < p.prefix.len; i++)
            tokvec_push_copy(out, &p.prefix.data[i], &loc);
        for (i = 0; i < eff; i++) {
            Token nt;
            char tmp[8];

            if (i > 0)
                push_comma(out, &loc);
            snprintf(tmp, sizeof(tmp), "%d", (int)raw[i]);
            memset(&nt, 0, sizeof(nt));
            nt.kind = TK_NUM;
            nt.file = loc.file;
            nt.line = loc.line;
            nt.col = loc.col;
            nt.text = cc_strdup(cc, tmp);
            nt.len = (int)strlen(nt.text);
            nt.ival = raw[i];
            nt.is_unsigned = 0;
            tokvec_push(out, &nt);
        }
        for (i = 0; i < p.suffix.len; i++)
            tokvec_push_copy(out, &p.suffix.data[i], &loc);
    }

    if (raw)
        free(raw);
    embed_params_free(&p);
    tokvec_free(&exp);
}

/* Evaluate __has_include(...) / __has_embed(...) in an #if expression. */
static int pp_has_construct(CcState *cc, Token *toks, int i, int end,
                            int *after, int64_t *value)
{
    int is_embed = strcmp(toks[i].text, "__has_embed") == 0;
    int open;
    int close = -1;
    int depth;
    int j;
    TokenVec arg;
    int result = 0;

    j = i + 1;
    while (j < end && (toks[j].kind == TK_NL || toks[j].kind == TK_EOF))
        j++;
    if (j >= end || toks[j].kind != TK_LPAREN) {
        cc_error(cc, toks[i].file, toks[i].line, toks[i].col,
                 "expected '(' after %s", toks[i].text);
        *after = i + 1;
        *value = 0;
        return 1;
    }
    open = j;
    depth = 1;
    for (j = open + 1; j < end; j++) {
        if (toks[j].kind == TK_LPAREN) {
            depth++;
        } else if (toks[j].kind == TK_RPAREN) {
            depth--;
            if (depth == 0) {
                close = j;
                break;
            }
        }
    }
    if (close < 0) {
        cc_error(cc, toks[i].file, toks[i].line, toks[i].col,
                 "unterminated %s(...)", toks[i].text);
        *after = end;
        *value = 0;
        return 1;
    }

    tokvec_init(&arg);
    pp_expand_range(cc, toks, open + 1, close, &arg, 0);
    if (is_embed) {
        EmbedParams p;
        unsigned char *raw = NULL;
        int rawlen = 0;
        int eff = 0;

        if (embed_load(cc, toks[i].file, arg.data, 0, arg.len, 1, &p,
                       &raw, &rawlen, &eff)) {
            if (p.bad)
                result = 0;
            else
                result = (eff == 0) ? 2 : 1;
            embed_params_free(&p);
            if (raw)
                free(raw);
        } else {
            result = 0;
        }
    } else {
        char name[256];
        int after_name = 0;
        int quoted = 0;

        if (embed_parse_name(cc, arg.data, 0, arg.len, 1, name,
                             (int)sizeof(name), &after_name, &quoted)) {
            int blen = 0;
            if (cc_builtin_header(name, &blen) != NULL)
                result = 1;
            else if (resolve_header_path(cc, toks[i].file, name, quoted) !=
                     NULL)
                result = 1;
        }
    }
    tokvec_free(&arg);
    *after = close + 1;
    *value = result;
    return 1;
}

/* C23 6.10.1 `__has_c_attribute(attribute-token)`.  Standard attributes
 * report their implementation year (202311L); unknown and vendor-prefixed
 * attributes report zero.  The optional `__name__` spelling is accepted. */
static int pp_attr_name_is(const char *name, const char *std)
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

static void pp_has_c_attribute(CcState *cc, Token *toks, int i, int end,
                               int *after, int64_t *value)
{
    int j = i + 1;
    int open;
    int close = -1;
    int depth;
    int vendor = 0;
    const char *name = NULL;
    char nbuf[128];

    *value = 0;
    *after = i + 1;

    while (j < end && (toks[j].kind == TK_NL || toks[j].kind == TK_EOF))
        j++;
    if (j >= end || toks[j].kind != TK_LPAREN) {
        cc_error(cc, toks[i].file, toks[i].line, toks[i].col,
                 "expected '(' after __has_c_attribute");
        return;
    }
    open = j;
    depth = 1;
    for (j = open + 1; j < end; j++) {
        if (toks[j].kind == TK_LPAREN) {
            depth++;
        } else if (toks[j].kind == TK_RPAREN) {
            depth--;
            if (depth == 0) {
                close = j;
                break;
            }
        }
    }
    if (close < 0) {
        cc_error(cc, toks[i].file, toks[i].line, toks[i].col,
                 "unterminated __has_c_attribute(...)");
        *after = end;
        return;
    }
    *after = close + 1;

    j = open + 1;
    while (j < close && toks[j].kind == TK_NL)
        j++;
    if (j < close && toks[j].kind == TK_IDENT) {
        name = toks[j].text;
        j++;
        while (j < close && toks[j].kind == TK_NL)
            j++;
        if (j + 1 < close && toks[j].kind == TK_COLON &&
            toks[j + 1].kind == TK_COLON) {
            vendor = 1;
            j += 2;
            while (j < close && toks[j].kind == TK_NL)
                j++;
            name = (j < close && toks[j].kind == TK_IDENT)
                       ? toks[j].text : NULL;
            j++;
        }
    }
    while (j < close && toks[j].kind == TK_NL)
        j++;
    if (!name || j != close) {
        cc_error(cc, toks[i].file, toks[i].line, toks[i].col,
                 "__has_c_attribute requires a single attribute-token");
        return;
    }
    if (vendor)
        return;
    nbuf[0] = '\0';
    if ((int)strlen(name) < (int)sizeof(nbuf))
        strcpy(nbuf, name);

    if (pp_attr_name_is(nbuf, "deprecated") ||
        pp_attr_name_is(nbuf, "fallthrough") ||
        pp_attr_name_is(nbuf, "maybe_unused") ||
        pp_attr_name_is(nbuf, "nodiscard") ||
        pp_attr_name_is(nbuf, "noreturn") ||
        pp_attr_name_is(nbuf, "_Noreturn") ||
        pp_attr_name_is(nbuf, "reproducible") ||
        pp_attr_name_is(nbuf, "unsequenced"))
        *value = 202311L;
}

/* ------------------------------------------------------------------ */
/* #if evaluation over a token range                                   */
/* ------------------------------------------------------------------ */

static IfVal pp_eval_if_val(CcState *cc, Token *toks, int start, int end,
                            int *err)
{
    TokenVec pre;
    TokenVec exp;
    IfEval e;
    int i;
    IfVal v;
    static const char *const result_text[3] = { "0", "1", "2" };

    tokvec_init(&pre);
    for (i = start; i < end; i++) {
        Token *t = &toks[i];
        if (t->kind == TK_NL || t->kind == TK_EOF)
            continue;
        if (t->kind == TK_IDENT && strcmp(t->text, "defined") == 0) {
            Token nt;
            int j = i + 1;
            int paren = 0;
            int def = 0;
            while (j < end && toks[j].kind == TK_NL)
                j++;
            if (j < end && toks[j].kind == TK_LPAREN) {
                paren = 1;
                j++;
                while (j < end && toks[j].kind == TK_NL)
                    j++;
            }
            if (j < end && toks[j].kind == TK_IDENT) {
                def = macro_find(cc, toks[j].text) != NULL;
                j++;
                while (j < end && toks[j].kind == TK_NL)
                    j++;
            } else {
                cc_error(cc, t->file, t->line, t->col,
                         "expected identifier after defined");
            }
            if (paren) {
                if (j < end && toks[j].kind == TK_RPAREN)
                    j++;
                else
                    cc_error(cc, t->file, t->line, t->col,
                             "expected ')' after defined(...)");
            }
            memset(&nt, 0, sizeof(nt));
            nt.kind = TK_NUM;
            nt.file = t->file;
            nt.line = t->line;
            nt.col = t->col;
            nt.text = (char *)(def ? "1" : "0");
            nt.len = 1;
            nt.ival = def;
            tokvec_push(&pre, &nt);
            i = j - 1;
            continue;
        }
        if (t->kind == TK_IDENT &&
            strcmp(t->text, "__has_c_attribute") == 0) {
            Token nt;
            int after = i;
            int64_t val = 0;

            pp_has_c_attribute(cc, toks, i, end, &after, &val);
            memset(&nt, 0, sizeof(nt));
            nt.kind = TK_NUM;
            nt.file = t->file;
            nt.line = t->line;
            nt.col = t->col;
            nt.text = (char *)(val ? "202311L" : "0");
            nt.len = (int)strlen(nt.text);
            nt.ival = val;
            tokvec_push(&pre, &nt);
            i = after - 1;
            continue;
        }
        if (t->kind == TK_IDENT &&
            (strcmp(t->text, "__has_include") == 0 ||
             strcmp(t->text, "__has_embed") == 0)) {
            Token nt;
            int after = i;
            int64_t val = 0;

            (void)pp_has_construct(cc, toks, i, end, &after, &val);
            memset(&nt, 0, sizeof(nt));
            nt.kind = TK_NUM;
            nt.file = t->file;
            nt.line = t->line;
            nt.col = t->col;
            if (val < 0 || val > 2)
                val = 0;
            nt.text = (char *)result_text[val];
            nt.len = 1;
            nt.ival = val;
            tokvec_push(&pre, &nt);
            i = after - 1;
            continue;
        }
        tokvec_push(&pre, t);
    }

    tokvec_init(&exp);
    pp_expand_range(cc, pre.data, 0, pre.len, &exp, 0);
    tokvec_free(&pre);

    for (i = 0; i < exp.len; i++) {
        if (exp.data[i].kind == TK_IDENT) {
            /* C23 native boolean constants are available in #if too. */
            int is_true = exp.data[i].text &&
                          strcmp(exp.data[i].text, "true") == 0;
            int is_false = exp.data[i].text &&
                           strcmp(exp.data[i].text, "false") == 0;
            exp.data[i].kind = TK_NUM;
            exp.data[i].ival = is_true ? 1 : 0;
            exp.data[i].is_unsigned = 0;
            exp.data[i].text = (char *)(is_true ? "1" :
                                        is_false ? "0" : "0");
            exp.data[i].len = 1;
        }
    }

    e.cc = cc;
    e.t = exp.data;
    e.n = exp.len;
    e.pos = 0;
    e.err = 0;
    e.quiet = 0;
    e.file = (start < end) ? toks[start].file : "<if>";
    e.line = (start < end) ? toks[start].line : 0;
    e.col = (start < end) ? toks[start].col : 0;

    v = ife_cond(&e);
    if (e.pos < e.n && !e.err)
        cc_error(cc, e.file, e.line, e.col,
                 "unexpected token in #if expression");
    if (e.err)
        v = ifv_make(0, 0);
    tokvec_free(&exp);
    if (err)
        *err = e.err;
    return v;
}

static int pp_eval_if(CcState *cc, Token *toks, int start, int end)
{
    int err = 0;
    IfVal v = pp_eval_if_val(cc, toks, start, end, &err);

    (void)err;
    return v.u != 0;
}

/* ------------------------------------------------------------------ */
/* Directive processing                                                */
/* ------------------------------------------------------------------ */

static void pp_process_source(CcState *cc, const char *file, const char *src,
                              int len, int depth, TokenVec *out);

static void pp_include(CcState *cc, const char *curfile, Token *toks,
                       int start, int end, int depth, TokenVec *out)
{
    char name[256];
    int n = 0;
    int quoted = 0;
    int i;
    char *disk_text = NULL;
    int disk_len = 0;
    const char *disk_path = NULL;
    const char *builtin = NULL;
    int builtin_len = 0;
    const char *dlabel;
    const char *label;

    if (start >= end) {
        cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
                 "expected a file name after #include");
        return;
    }

    if (toks[start].kind == TK_STR) {
        quoted = 1;
        for (i = 0; i < toks[start].len - 1 && toks[start].text[i] &&
                    n < (int)sizeof(name) - 1; i++)
            name[n++] = toks[start].text[i];
    } else if (toks[start].kind == TK_LT) {
        quoted = 0;
        i = start + 1;
        while (i < end && toks[i].kind != TK_GT) {
            if (toks[i].kind != TK_NL) {
                const char *s = tok_spell(&toks[i]);
                while (*s && n < (int)sizeof(name) - 1)
                    name[n++] = *s++;
            }
            i++;
        }
        if (i >= end || toks[i].kind != TK_GT) {
            cc_error(cc, toks[start].file, toks[start].line,
                     toks[start].col, "expected '>' after include name");
            return;
        }
    } else {
        cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                 "expected <file> or \"file\" after #include");
        return;
    }
    name[n] = '\0';
    if (n == 0) {
        cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                 "empty include file name");
        return;
    }

    /* Disk search: "..." prefers the including file's directory, then the
     * bare flat name, then -I; <...> prefers -I then the bare flat name. */
    disk_path = resolve_header_path(cc, curfile, name, quoted);
    if (disk_path &&
        !read_whole_file(cc, disk_path, &disk_text, &disk_len))
        disk_path = NULL;

    builtin = cc_builtin_header(name, &builtin_len);

    /* Angle includes prefer builtin headers over disk copies. */
    if (!quoted && builtin) {
        dlabel = cc_strdup(cc, "<builtin>/");
        {
            Buf b;
            buf_init(&b);
            buf_puts(&b, dlabel);
            buf_puts(&b, name);
            label = cc_strndup(cc, b.data, b.len);
            buf_free(&b);
        }
        if (depth + 1 > CC_MAX_INCLUDE_DEPTH) {
            cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
                     "#include nested too deeply");
            return;
        }
        pp_process_source(cc, label, builtin, builtin_len, depth + 1, out);
        return;
    }

    if (disk_path) {
        if (depth + 1 > CC_MAX_INCLUDE_DEPTH) {
            cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
                     "#include nested too deeply");
            return;
        }
        pp_process_source(cc, disk_path, disk_text, disk_len, depth + 1, out);
        return;
    }

    if (builtin) {
        Buf b;
        buf_init(&b);
        buf_puts(&b, "<builtin>/");
        buf_puts(&b, name);
        label = cc_strndup(cc, b.data, b.len);
        buf_free(&b);
        if (depth + 1 > CC_MAX_INCLUDE_DEPTH) {
            cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
                     "#include nested too deeply");
            return;
        }
        pp_process_source(cc, label, builtin, builtin_len, depth + 1, out);
        return;
    }

    cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
             "include file not found: %s", name);
}

static void pp_define(CcState *cc, Token *toks, int start, int end)
{
    Macro *m;
    int i;
    char *name;

    if (start >= end || toks[start].kind != TK_IDENT) {
        cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
                 "expected macro name after #define");
        return;
    }
    name = toks[start].text;
    i = start + 1;

    m = macro_install(cc, name);

    if (i < end && toks[i].kind == TK_LPAREN && !toks[i].space_before) {
        MacroParam **tail = &m->params;
        m->is_function = 1;
        i++;
        while (i < end && toks[i].kind != TK_RPAREN) {
            if (toks[i].kind == TK_ELLIPSIS) {
                m->is_variadic = 1;
                i++;
                break;
            }
            if (toks[i].kind != TK_IDENT) {
                cc_error(cc, toks[i].file, toks[i].line, toks[i].col,
                         "expected macro parameter name");
                i++;
                continue;
            }
            {
                MacroParam *p = (MacroParam *)cc_alloc(cc,
                                                       (int)sizeof(MacroParam));
                p->name = toks[i].text;
                *tail = p;
                tail = &p->next;
                m->nparams++;
            }
            i++;
            if (i < end && toks[i].kind == TK_COMMA) {
                i++;
                continue;
            }
            break;
        }
        if (i < end && toks[i].kind == TK_RPAREN)
            i++;
        else
            cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
                     "expected ')' in macro parameter list");
        if (i < end && toks[i].kind == TK_ELLIPSIS) {
            m->is_variadic = 1;
            i++;
            if (i < end && toks[i].kind == TK_RPAREN)
                i++;
        }
    }

    for (; i < end; i++) {
        if (toks[i].kind == TK_NL || toks[i].kind == TK_EOF)
            continue;
        tokvec_push(&m->body, &toks[i]);
    }

    /* ISO C23 6.10.4.2: __VA_OPT__ is only valid in a variadic macro. */
    if (!m->is_variadic) {
        int k;
        for (k = 0; k < m->body.len; k++) {
            Token *bt = &m->body.data[k];
            if (bt->kind == TK_IDENT && bt->text &&
                strcmp(bt->text, "__VA_OPT__") == 0) {
                cc_error(cc, bt->file, bt->line, bt->col,
                         "__VA_OPT__ used in a non-variadic macro");
                break;
            }
        }
    }
}

static void pp_undef(CcState *cc, Token *toks, int start, int end)
{
    if (start >= end || toks[start].kind != TK_IDENT) {
        cc_error(cc, toks[0].file, toks[0].line, toks[0].col,
                 "expected macro name after #undef");
        return;
    }
    macro_remove(cc, toks[start].text);
}

static void pp_error_directive(CcState *cc, Token *toks, int start, int end,
                               const char *kind)
{
    Buf b;
    int i;

    buf_init(&b);
    for (i = start; i < end; i++) {
        if (toks[i].kind == TK_NL || toks[i].kind == TK_EOF)
            continue;
        if (b.len > 0)
            buf_putc(&b, ' ');
        buf_puts(&b, tok_spell(&toks[i]));
    }
    if (strcmp(kind, "error") == 0) {
        cc_error(cc, toks[0].file, toks[0].line, toks[0].col, "%s",
                 b.data ? b.data : "");
    } else {
        /* ISO C23 6.10.6 #warning: non-fatal, error_count unchanged. */
        cc_warn(cc, toks[0].file, toks[0].line, toks[0].col, "%s",
                b.data ? b.data : "");
    }
    buf_free(&b);
}

/* ISO/GCC `#pragma push_macro("name")` / `pop_macro("name")` (also used by
 * the c-testsuite corpus).  The saved replacement list is deep-copied because
 * a later #define frees the macro's old token vector. */
typedef struct MacroSave {
    char *name;
    int had;
    int is_function;
    int is_variadic;
    int nparams;
    MacroParam *params;
    TokenVec body;
} MacroSave;

#define PP_MACRO_SAVE 32
static MacroSave pp_macro_saves[PP_MACRO_SAVE];
static int pp_macro_save_depth;

static char *pp_unquote_token(CcState *cc, Token *t)
{
    const char *s;
    int n;
    char *out;
    int i = 0;
    int k = 0;

    if (!t || t->kind != TK_STR || !t->text || t->len < 2)
        return NULL;
    s = t->text;
    n = t->len;
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
        n -= 2;
        s++;
    }
    out = (char *)cc_alloc(cc, n + 1);
    while (i < n) {
        if (s[i] == '\\' && i + 1 < n) {
            i++;
            out[k++] = s[i++];
        } else {
            out[k++] = s[i++];
        }
    }
    out[k] = '\0';
    return out;
}

static void pp_handle_pragma(CcState *cc, Token *toks, int start, int end)
{
    int i = start;
    char *op;
    char *name;

    while (i < end && (toks[i].kind == TK_NL || toks[i].kind == TK_EOF))
        i++;
    if (i >= end || toks[i].kind != TK_IDENT)
        return;
    op = toks[i].text;
    if (strcmp(op, "push_macro") != 0 && strcmp(op, "pop_macro") != 0)
        return;
    i++;
    if (i >= end || toks[i].kind != TK_LPAREN)
        return;
    i++;
    while (i < end && toks[i].kind == TK_NL)
        i++;
    if (i >= end || toks[i].kind != TK_STR)
        return;
    name = pp_unquote_token(cc, &toks[i]);
    if (!name)
        return;

    if (strcmp(op, "push_macro") == 0) {
        MacroSave *sv;
        Macro *m;
        int n;
        if (pp_macro_save_depth >= PP_MACRO_SAVE) {
            cc_error(cc, toks[i].file, toks[i].line, toks[i].col,
                     "push_macro stack overflow");
            return;
        }
        sv = &pp_macro_saves[pp_macro_save_depth++];
        memset(sv, 0, sizeof(*sv));
        sv->name = cc_strdup(cc, name);
        sv->body.data = NULL;
        sv->body.len = 0;
        sv->body.cap = 0;
        m = macro_find(cc, name);
        if (m) {
            n = m->body.len;
            sv->had = 1;
            sv->is_function = m->is_function;
            sv->is_variadic = m->is_variadic;
            sv->nparams = m->nparams;
            sv->params = m->params;
            if (n > 0) {
                sv->body.data = (Token *)malloc((size_t)n * sizeof(Token));
                if (sv->body.data) {
                    memcpy(sv->body.data, m->body.data,
                           (size_t)n * sizeof(Token));
                    sv->body.len = n;
                    sv->body.cap = n;
                }
            }
        }
        return;
    }

    /* pop_macro: restore the most recent save for this name. */
    for (i = pp_macro_save_depth - 1; i >= 0; i--) {
        MacroSave *sv = &pp_macro_saves[i];
        if (!sv->name || strcmp(sv->name, name) != 0)
            continue;
        if (sv->had) {
            Macro *m = macro_install(cc, name);
            m->is_function = sv->is_function;
            m->is_variadic = sv->is_variadic;
            m->nparams = sv->nparams;
            m->params = sv->params;
            m->body = sv->body;     /* transfer ownership */
            m->expanding = 0;
            tokvec_init(&sv->body);
        } else {
            macro_remove(cc, name);
        }
        sv->had = 0;
        sv->name = NULL;
        sv->params = NULL;
        /* Unwind the LIFO depth to the consumed entry. */
        pp_macro_save_depth = i;
        break;
    }
}

static void pp_directive(CcState *cc, const char *file, Token *toks, int start,
                         int end, int depth, TokenVec *out, Cond *conds,
                         int *ncond, int *active)
{
    Token *d;
    const char *name;

    if (start >= end || toks[start].kind == TK_NL) {
        return; /* null directive */
    }
    if (toks[start].kind == TK_NUM) {
        return; /* numeric line marker: # 1 "file" */
    }
    if (toks[start].kind != TK_IDENT) {
        cc_error(cc, toks[start].file, toks[start].line, toks[start].col,
                 "invalid preprocessing directive");
        return;
    }
    d = &toks[start];
    name = d->text;

    if (strcmp(name, "if") == 0 || strcmp(name, "ifdef") == 0 ||
        strcmp(name, "ifndef") == 0) {
        Cond c;
        int cond = 0;
        c.parent_active = *active;
        c.taken = 1;
        c.seen_else = 0;
        if (*ncond >= PP_MAX_COND) {
            cc_error(cc, d->file, d->line, d->col,
                     "conditional directives nested too deeply");
            return;
        } else {
            if (c.parent_active) {
                if (strcmp(name, "if") == 0) {
                    cond = pp_eval_if(cc, toks, start + 1, end) != 0;
                } else {
                    int has = 0;
                    int j = start + 1;
                    while (j < end && toks[j].kind == TK_NL)
                        j++;
                    if (j < end && toks[j].kind == TK_IDENT)
                        has = macro_find(cc, toks[j].text) != NULL;
                    else
                        cc_error(cc, d->file, d->line, d->col,
                                 "expected macro name after #%s", name);
                    cond = (strcmp(name, "ifdef") == 0) ? has : !has;
                }
                c.active = cond;
                c.taken = cond;
            } else {
                c.active = 0;
                c.taken = 1;
            }
            conds[(*ncond)++] = c;
            *active = c.active;
            return;
        }
        conds[(*ncond)++] = c;
        *active = c.active;
        return;
    }

    if (strcmp(name, "elif") == 0 || strcmp(name, "elifdef") == 0 ||
        strcmp(name, "elifndef") == 0) {
        Cond *c;
        if (*ncond <= 0) {
            cc_error(cc, d->file, d->line, d->col, "#%s without #if", name);
            return;
        }
        c = &conds[*ncond - 1];
        if (c->seen_else) {
            cc_error(cc, d->file, d->line, d->col, "#%s after #else", name);
            return;
        }
        if (!c->parent_active || c->taken) {
            /* Outer group inactive or an earlier branch was taken: stay
             * skipped and do not diagnose the (unused) argument. */
            c->active = 0;
        } else if (strcmp(name, "elif") == 0) {
            c->active = pp_eval_if(cc, toks, start + 1, end) != 0;
            if (c->active)
                c->taken = 1;
        } else {
            int has = 0;
            int j = start + 1;
            while (j < end && toks[j].kind == TK_NL)
                j++;
            if (j < end && toks[j].kind == TK_IDENT)
                has = macro_find(cc, toks[j].text) != NULL;
            else
                cc_error(cc, d->file, d->line, d->col,
                         "expected macro name after #%s", name);
            c->active = (strcmp(name, "elifdef") == 0) ? has : !has;
            if (c->active)
                c->taken = 1;
        }
        *active = c->active;
        return;
    }

    if (strcmp(name, "else") == 0) {
        Cond *c;
        if (*ncond <= 0) {
            cc_error(cc, d->file, d->line, d->col, "#else without #if");
            return;
        }
        c = &conds[*ncond - 1];
        if (c->seen_else) {
            cc_error(cc, d->file, d->line, d->col, "duplicate #else");
            return;
        }
        c->seen_else = 1;
        c->active = c->parent_active && !c->taken;
        c->taken = 1;
        *active = c->active;
        return;
    }

    if (strcmp(name, "endif") == 0) {
        if (*ncond <= 0) {
            cc_error(cc, d->file, d->line, d->col, "#endif without #if");
            return;
        }
        (*ncond)--;
        *active = (*ncond > 0) ? conds[*ncond - 1].active : 1;
        return;
    }

    if (!*active)
        return;

    if (strcmp(name, "define") == 0) {
        pp_define(cc, toks, start + 1, end);
    } else if (strcmp(name, "undef") == 0) {
        pp_undef(cc, toks, start + 1, end);
    } else if (strcmp(name, "include") == 0 ||
               strcmp(name, "include_next") == 0) {
        pp_include(cc, file, toks, start + 1, end, depth, out);
    } else if (strcmp(name, "embed") == 0) {
        pp_embed(cc, file, toks, start + 1, end, out);
    } else if (strcmp(name, "error") == 0) {
        pp_error_directive(cc, toks, start + 1, end, "error");
    } else if (strcmp(name, "warning") == 0) {
        pp_error_directive(cc, toks, start + 1, end, "warning");
    } else if (strcmp(name, "pragma") == 0) {
        pp_handle_pragma(cc, toks, start + 1, end);
    } else if (strcmp(name, "line") == 0) {
        /* Handled in pp_process_source (renumbers following lines). */
    } else {
        cc_error(cc, d->file, d->line, d->col,
                 "invalid preprocessing directive #%s", name);
    }
}

/* ------------------------------------------------------------------ */
/* Source processing driver                                            */
/* ------------------------------------------------------------------ */

static void pp_process_source(CcState *cc, const char *file, const char *src,
                              int len, int depth, TokenVec *out)
{
    TokenVec raw;
    Cond conds[PP_MAX_COND];
    int ncond = 0;
    int active = 1;
    int i = 0;
    int normal_start = 0;

    if (depth > CC_MAX_INCLUDE_DEPTH) {
        cc_error(cc, file, 1, 1, "#include nested too deeply");
        return;
    }

    tokvec_init(&raw);
    (void)cc_lex(cc, file, src, len, &raw);

    while (i < raw.len) {
        Token *t = &raw.data[i];

        if (t->kind == TK_EOF)
            break;

        if (t->kind == TK_NL) {
            i++;
            continue;
        }

        if (t->at_bol && t->kind == TK_HASH) {
            int end;

            if (active && i > normal_start)
                pp_expand_range(cc, raw.data, normal_start, i, out, 0);

            end = i + 1;
            while (end < raw.len && raw.data[end].kind != TK_NL &&
                   raw.data[end].kind != TK_EOF)
                end++;
            /* ISO C23 6.10.4: #line is macro-expanded and renumbers every
             * following logical source line. */
            if (active && i + 1 < end && raw.data[i + 1].kind == TK_IDENT &&
                strcmp(raw.data[i + 1].text, "line") == 0) {
                TokenVec largs;
                tokvec_init(&largs);
                pp_expand_range(cc, raw.data, i + 2, end, &largs, 0);
                {
                    int k;
                    int got = 0;
                    int64_t target = 0;
                    for (k = 0; k < largs.len; k++) {
                        if (largs.data[k].kind == TK_NL ||
                            largs.data[k].kind == TK_EOF)
                            continue;
                        if (largs.data[k].kind == TK_NUM) {
                            target = largs.data[k].ival;
                            got = 1;
                        }
                        break;
                    }
                    if (!got) {
                        cc_error(cc, t->file, t->line, t->col,
                                 "#line requires an integer constant");
                    } else {
                        int delta = (int)(target - (int64_t)(t->line + 1));
                        for (k = end + 1; k < raw.len; k++)
                            raw.data[k].line += delta;
                    }
                }
                tokvec_free(&largs);
            }
            pp_directive(cc, file, raw.data, i + 1, end, depth, out, conds,
                         &ncond, &active);
            i = (end < raw.len && raw.data[end].kind == TK_NL) ? end + 1 : end;
            normal_start = i;
            continue;
        }
        i++;
    }

    if (active && raw.len > normal_start)
        pp_expand_range(cc, raw.data, normal_start, raw.len, out, 0);

    if (ncond != 0)
        cc_error(cc, file, raw.data[raw.len - 1].line, 1,
                 "unterminated conditional directive");

    tokvec_free(&raw);
}

/* ------------------------------------------------------------------ */
/* Public entry points                                                 */
/* ------------------------------------------------------------------ */

static int parse_source(CcState *cc, const char *name, const char *src,
                        int len)
{
    TokenVec out;
    Token eof;
    int before = cc->error_count;
    const char *fname = cc_strdup(cc, name ? name : "<input>");

    tokvec_init(&out);
    pp_process_source(cc, fname, src, len, 0, &out);

    memset(&eof, 0, sizeof(eof));
    eof.kind = TK_EOF;
    eof.file = fname;
    eof.line = 1;
    eof.col = 1;
    eof.text = (char *)cc_tok_text(TK_EOF);
    tokvec_push(&out, &eof);

    {
        /* A malformed pp-number is only an error if it survives macro
         * expansion: `GLUE(0x, FF)` is valid even though `0x` alone is not a
         * C integer constant (ISO C23 6.4.1 pp-number + 6.10.4.3 pasting). */
        int ti;
        for (ti = 0; ti < out.len; ti++) {
            Token *tk = &out.data[ti];
            if (tk->kind == TK_NUM && tk->bad_num) {
                const char *txt = tk->text ? tk->text : "?";
                if ((txt[0] == '0') && (txt[1] == 'x' || txt[1] == 'X') &&
                    !((txt[2] >= '0' && txt[2] <= '9') ||
                      (txt[2] >= 'a' && txt[2] <= 'f') ||
                      (txt[2] >= 'A' && txt[2] <= 'F'))) {
                    cc_error(cc, tk->file, tk->line, tk->col,
                             "hexadecimal constant has no digits");
                } else if ((txt[0] == '0') &&
                           (txt[1] == 'b' || txt[1] == 'B') &&
                           !(txt[2] >= '0' && txt[2] <= '1')) {
                    cc_error(cc, tk->file, tk->line, tk->col,
                             "binary constant has no digits");
                } else {
                    cc_error(cc, tk->file, tk->line, tk->col,
                             "invalid integer constant '%s'", txt);
                }
                tk->bad_num = 0;
            }
        }
    }

    (void)cc_parse_tokens(cc, &out);
    tokvec_free(&out);
    return cc->error_count > before ? -1 : 0;
}

int cc_parse_file(CcState *cc, const char *path, const char *display_name)
{
    char *text = NULL;
    int len = 0;
    const char *name;

    if (!cc || !path)
        return -1;
    name = display_name ? display_name : path;
    if (!read_whole_file(cc, path, &text, &len)) {
        cc_error(cc, name, 1, 1, "cannot open source file '%s'", path);
        return -1;
    }
    return parse_source(cc, name, text, len);
}

int cc_parse_text(CcState *cc, const char *name, const char *text)
{
    if (!cc || !text)
        return -1;
    return parse_source(cc, name ? name : "<input>", text,
                        (int)strlen(text));
}

/* ------------------------------------------------------------------ */
/* M19a: file-scope assembly and `.S` preprocessor                     */
/* ------------------------------------------------------------------ */

int cc_add_top_asm(CcState *cc, const char *text, const char *file, int line,
                   int dialect)
{
    TopAsm *ta;

    if (!cc || !text)
        return -1;
    ta = (TopAsm *)cc_alloc(cc, (int)sizeof(TopAsm));
    if (!ta)
        return -1;
    ta->text = cc_strdup(cc, text);
    ta->file = cc_strdup(cc, file ? file : "<asm>");
    ta->line = line;
    ta->dialect = dialect;
    ta->next = NULL;
    if (cc->top_asms_tail)
        cc->top_asms_tail->next = ta;
    else
        cc->top_asms = ta;
    cc->top_asms_tail = ta;
    return 0;
}

/* A deliberately small textual macro table for `.S` files.  Assembly spelling
 * is preserved verbatim: only identifiers outside string/char literals are
 * candidates for expansion. */
typedef struct AsmMacro {
    char *name;
    char *body;
    char *params[16];
    int nparams;
    int is_function;
    int variadic;
    struct AsmMacro *next;
} AsmMacro;

static int asmpp_id_start(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int asmpp_id_char(int c)
{
    return asmpp_id_start(c) || (c >= '0' && c <= '9');
}

static AsmMacro *asmpp_find(AsmMacro *m, const char *name, int len)
{
    for (; m; m = m->next) {
        if ((int)strlen(m->name) == len && strncmp(m->name, name, (size_t)len) == 0)
            return m;
    }
    return NULL;
}

static int asmpp_defined(CcState *cc, AsmMacro *macros, const char *name,
                         int len)
{
    char buf[128];
    if (len <= 0 || len >= (int)sizeof(buf))
        return 0;
    memcpy(buf, name, (size_t)len);
    buf[len] = 0;
    if (asmpp_find(macros, buf, len))
        return 1;
    return macro_find(cc, buf) != NULL;
}

static void asmpp_remove(AsmMacro **head, const char *name, int len)
{
    AsmMacro **pp = head;

    while (*pp) {
        AsmMacro *m = *pp;
        if ((int)strlen(m->name) == len &&
            strncmp(m->name, name, (size_t)len) == 0) {
            *pp = m->next;
            return;
        }
        pp = &m->next;
    }
}

static void asmpp_expand_text(CcState *cc, AsmMacro *macros, const char *s,
                              int len, Buf *out, int depth);

static void asmpp_emit_body(CcState *cc, AsmMacro *macros, AsmMacro *m,
                            Buf *args, int nargs, Buf *out, int depth)
{
    Buf sub;
    const char *b = m->body;
    int i = 0;
    int blen = (int)strlen(b);

    buf_init(&sub);
    while (i < blen) {
        int c = (unsigned char)b[i];
        if (c == '"' || c == '\'') {
            int q = c;
            buf_putc(&sub, c);
            i++;
            while (i < blen) {
                c = (unsigned char)b[i++];
                buf_putc(&sub, c);
                if (c == '\\' && i < blen) {
                    buf_putc(&sub, (unsigned char)b[i++]);
                } else if (c == q) {
                    break;
                }
            }
            continue;
        }
        if (asmpp_id_start(c)) {
            int start = i;
            int k;
            int matched = 0;
            while (i < blen && asmpp_id_char((unsigned char)b[i]))
                i++;
            for (k = 0; k < m->nparams; k++) {
                if ((int)strlen(m->params[k]) == i - start &&
                    strncmp(m->params[k], b + start, (size_t)(i - start)) == 0) {
                    if (k < nargs)
                        buf_put(&sub, args[k].data ? args[k].data : "",
                                args[k].len);
                    matched = 1;
                    break;
                }
            }
            if (!matched && m->variadic &&
                i - start == 11 &&
                strncmp(b + start, "__VA_ARGS__", 11) == 0) {
                for (k = m->nparams; k < nargs; k++) {
                    if (k > m->nparams)
                        buf_putc(&sub, ',');
                    buf_put(&sub, args[k].data ? args[k].data : "",
                            args[k].len);
                }
                matched = 1;
            }
            if (!matched)
                buf_put(&sub, b + start, i - start);
            continue;
        }
        buf_putc(&sub, c);
        i++;
    }
    asmpp_expand_text(cc, macros, sub.data ? sub.data : "", sub.len, out,
                      depth + 1);
    buf_free(&sub);
}

/* Parse a function-like macro argument list starting at `*pi == '('`. */
static int asmpp_parse_args(CcState *cc, const char *s, int len, int *pi,
                            Buf *args, int maxargs)
{
    int i = *pi + 1;
    int depth = 0;
    int nargs = 0;
    Buf cur;

    buf_init(&cur);
    while (i < len) {
        int c = (unsigned char)s[i];
        if (c == '"' || c == '\'') {
            int q = c;
            buf_putc(&cur, c);
            i++;
            while (i < len) {
                c = (unsigned char)s[i++];
                buf_putc(&cur, c);
                if (c == '\\' && i < len)
                    buf_putc(&cur, (unsigned char)s[i++]);
                else if (c == q)
                    break;
            }
            continue;
        }
        if (c == '(') {
            depth++;
            buf_putc(&cur, c);
            i++;
            continue;
        }
        if (c == ')') {
            if (depth == 0) {
                i++;
                break;
            }
            depth--;
            buf_putc(&cur, c);
            i++;
            continue;
        }
        if (c == ',' && depth == 0) {
            if (nargs < maxargs)
                args[nargs++] = cur;
            else
                buf_free(&cur);
            buf_init(&cur);
            i++;
            continue;
        }
        buf_putc(&cur, c);
        i++;
    }
    if (nargs < maxargs)
        args[nargs++] = cur;
    else
        buf_free(&cur);
    (void)cc;
    *pi = i;
    return nargs;
}

static void asmpp_expand_text(CcState *cc, AsmMacro *macros, const char *s,
                              int len, Buf *out, int depth)
{
    int i = 0;

    if (!s || len <= 0)
        return;
    if (depth > 32) {
        buf_put(out, s, len);
        return;
    }
    while (i < len) {
        int c = (unsigned char)s[i];
        if (c == '#') {
            /* Assembly comments are preserved verbatim. */
            buf_put(out, s + i, len - i);
            break;
        }
        if (c == '"' || c == '\'') {
            int q = c;
            buf_putc(out, c);
            i++;
            while (i < len) {
                c = (unsigned char)s[i++];
                buf_putc(out, c);
                if (c == '\\' && i < len) {
                    buf_putc(out, (unsigned char)s[i++]);
                } else if (c == q) {
                    break;
                }
            }
            continue;
        }
        if (asmpp_id_start(c)) {
            int start = i;
            AsmMacro *m;
            while (i < len && asmpp_id_char((unsigned char)s[i]))
                i++;
            m = asmpp_find(macros, s + start, i - start);
            if (m) {
                int j = i;
                while (j < len && (s[j] == ' ' || s[j] == '\t'))
                    j++;
                if (m->is_function && j < len && s[j] == '(') {
                    Buf args[16];
                    int nargs;
                    int k;
                    for (k = 0; k < 16; k++)
                        buf_init(&args[k]);
                    nargs = asmpp_parse_args(cc, s, len, &j, args, 16);
                    asmpp_emit_body(cc, macros, m, args, nargs, out, depth);
                    for (k = 0; k < 16; k++)
                        buf_free(&args[k]);
                    i = j;
                } else if (!m->is_function) {
                    asmpp_expand_text(cc, macros, m->body ? m->body : "",
                                      (int)strlen(m->body ? m->body : ""),
                                      out, depth + 1);
                } else {
                    buf_put(out, s + start, i - start);
                }
            } else {
                Macro *cm = NULL;
                char nm[128];
                int nl = i - start;
                if (cc && nl > 0 && nl < (int)sizeof(nm)) {
                    memcpy(nm, s + start, (size_t)nl);
                    nm[nl] = 0;
                    cm = macro_find(cc, nm);
                }
                if (cm && !cm->is_function) {
                    Buf body;
                    int k;
                    buf_init(&body);
                    for (k = 0; k < cm->body.len; k++) {
                        if (cm->body.data[k].kind == TK_NL ||
                            cm->body.data[k].kind == TK_EOF)
                            continue;
                        spell_append(&body, &cm->body.data[k]);
                    }
                    asmpp_expand_text(cc, macros, body.data ? body.data : "",
                                      body.len, out, depth + 1);
                    buf_free(&body);
                } else {
                    buf_put(out, s + start, i - start);
                }
            }
            continue;
        }
        buf_putc(out, c);
        i++;
    }
}

static int asmpp_word_is(const char *s, int len, const char *word)
{
    return (int)strlen(word) == len && strncmp(s, word, (size_t)len) == 0;
}

static void asmpp_define(CcState *cc, AsmMacro **head, const char *s, int len)
{
    AsmMacro *m;
    int i = 0;
    int nstart;
    int nlen;

    while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
    nstart = i;
    while (i < len && asmpp_id_char((unsigned char)s[i]))
        i++;
    nlen = i - nstart;
    if (nlen <= 0)
        return;
    asmpp_remove(head, s + nstart, nlen);
    m = (AsmMacro *)cc_alloc(cc, (int)sizeof(AsmMacro));
    if (!m)
        return;
    memset(m, 0, sizeof(*m));
    m->name = cc_strndup(cc, s + nstart, nlen);
    if (i < len && s[i] == '(') {
        m->is_function = 1;
        i++;
        while (i < len && m->nparams < 16) {
            int pstart;
            while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n'))
                i++;
            if (i < len && s[i] == ')') {
                i++;
                break;
            }
            if (i + 2 < len && s[i] == '.' && s[i + 1] == '.' &&
                s[i + 2] == '.') {
                m->variadic = 1;
                i += 3;
                while (i < len && s[i] != ')')
                    i++;
                if (i < len)
                    i++;
                break;
            }
            pstart = i;
            while (i < len && asmpp_id_char((unsigned char)s[i]))
                i++;
            if (i > pstart)
                m->params[m->nparams++] = cc_strndup(cc, s + pstart,
                                                     i - pstart);
            while (i < len && (s[i] == ' ' || s[i] == '\t'))
                i++;
            if (i < len && s[i] == ',') {
                i++;
                continue;
            }
            if (i < len && s[i] == ')') {
                i++;
                break;
            }
        }
    }
    while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
    m->body = cc_strndup(cc, s + i, len - i);
    m->next = *head;
    *head = m;
}

static void asmpp_expand_defined(CcState *cc, AsmMacro *macros, const char *s,
                                 int len, Buf *out)
{
    int i = 0;

    while (i < len) {
        int c = (unsigned char)s[i];
        if (asmpp_id_start(c)) {
            int start = i;
            int is_def;
            while (i < len && asmpp_id_char((unsigned char)s[i]))
                i++;
            is_def = asmpp_word_is(s + start, i - start, "defined");
            if (is_def) {
                int paren = 0;
                int nstart;
                int nend;
                while (i < len && (s[i] == ' ' || s[i] == '\t'))
                    i++;
                if (i < len && s[i] == '(') {
                    paren = 1;
                    i++;
                    while (i < len && (s[i] == ' ' || s[i] == '\t'))
                        i++;
                }
                nstart = i;
                while (i < len && asmpp_id_char((unsigned char)s[i]))
                    i++;
                nend = i;
                if (paren) {
                    while (i < len && s[i] != ')')
                        i++;
                    if (i < len)
                        i++;
                }
                buf_putc(out, asmpp_defined(cc, macros, s + nstart,
                                            nend - nstart) ? '1' : '0');
            } else {
                buf_put(out, s + start, i - start);
            }
            continue;
        }
        buf_putc(out, c);
        i++;
    }
}

typedef struct AsmEval {
    const char *p;
    CcState *cc;
    AsmMacro *macros;
    int depth;
} AsmEval;

static void ae_ws(AsmEval *e)
{
    while (*e->p == ' ' || *e->p == '\t' || *e->p == '\r' || *e->p == '\n')
        e->p++;
}

static int64_t ae_cond(AsmEval *e);

static int64_t ae_cc_macro(AsmEval *e, const char *name, int len)
{
    char buf[128];
    Macro *m;
    Buf body;
    Buf exp;
    AsmEval sub;
    int64_t v = 0;
    int i;

    if (!e->cc || e->depth > 16 || len <= 0 || len >= (int)sizeof(buf))
        return 0;
    memcpy(buf, name, (size_t)len);
    buf[len] = 0;
    m = macro_find(e->cc, buf);
    if (!m || m->is_function)
        return 0;
    buf_init(&body);
    for (i = 0; i < m->body.len; i++) {
        if (m->body.data[i].kind == TK_NL ||
            m->body.data[i].kind == TK_EOF)
            continue;
        spell_append(&body, &m->body.data[i]);
    }
    buf_init(&exp);
    asmpp_expand_text(e->cc, e->macros, body.data ? body.data : "", body.len,
                      &exp, 0);
    sub.p = exp.data ? exp.data : "";
    sub.cc = e->cc;
    sub.macros = e->macros;
    sub.depth = e->depth + 1;
    v = ae_cond(&sub);
    buf_free(&body);
    buf_free(&exp);
    return v;
}

static int64_t ae_primary(AsmEval *e)
{
    int64_t v = 0;

    ae_ws(e);
    if (*e->p == '(') {
        e->p++;
        v = ae_cond(e);
        ae_ws(e);
        if (*e->p == ')')
            e->p++;
        return v;
    }
    if (*e->p == '\'') {
        int q;
        e->p++;
        q = (unsigned char)*e->p++;
        if (q == '\\' && *e->p) {
            int c = (unsigned char)*e->p++;
            switch (c) {
            case 'n': q = '\n'; break;
            case 'r': q = '\r'; break;
            case 't': q = '\t'; break;
            case '0': q = 0; break;
            default: q = c; break;
            }
        }
        if (*e->p == '\'')
            e->p++;
        return (int64_t)q;
    }
    if ((*e->p >= '0' && *e->p <= '9')) {
        int base = 10;
        if (e->p[0] == '0' && (e->p[1] == 'x' || e->p[1] == 'X')) {
            base = 16;
            e->p += 2;
        } else if (e->p[0] == '0' && (e->p[1] == 'b' || e->p[1] == 'B')) {
            base = 2;
            e->p += 2;
        } else if (e->p[0] == '0') {
            base = 8;
        }
        for (;;) {
            int d;
            int c = (unsigned char)*e->p;
            if (c >= '0' && c <= '9')
                d = c - '0';
            else if (c >= 'a' && c <= 'f')
                d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                d = c - 'A' + 10;
            else
                break;
            if (d >= base)
                break;
            v = v * base + d;
            e->p++;
        }
        while ((*e->p >= 'a' && *e->p <= 'z') ||
               (*e->p >= 'A' && *e->p <= 'Z'))
            e->p++;
        return v;
    }
    if (asmpp_id_start((unsigned char)*e->p)) {
        const char *name = e->p;
        while (asmpp_id_char((unsigned char)*e->p))
            e->p++;
        return ae_cc_macro(e, name, (int)(e->p - name));
    }
    if (*e->p) {
        e->p++;
    }
    return v;
}

static int64_t ae_unary(AsmEval *e)
{
    ae_ws(e);
    if (*e->p == '!') {
        e->p++;
        return !ae_unary(e);
    }
    if (*e->p == '~') {
        e->p++;
        return ~ae_unary(e);
    }
    if (*e->p == '-') {
        e->p++;
        return -ae_unary(e);
    }
    if (*e->p == '+') {
        e->p++;
        return ae_unary(e);
    }
    return ae_primary(e);
}

static int64_t ae_mul(AsmEval *e)
{
    int64_t v = ae_unary(e);
    for (;;) {
        ae_ws(e);
        if (*e->p == '*') {
            e->p++;
            v *= ae_unary(e);
        } else if (*e->p == '/') {
            int64_t r;
            e->p++;
            r = ae_unary(e);
            v = r ? v / r : 0;
        } else if (*e->p == '%') {
            int64_t r;
            e->p++;
            r = ae_unary(e);
            v = r ? v % r : 0;
        } else {
            return v;
        }
    }
}

static int64_t ae_add(AsmEval *e)
{
    int64_t v = ae_mul(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '+' && e->p[1] != '+') {
            e->p++;
            v += ae_mul(e);
        } else if (e->p[0] == '-' && e->p[1] != '-') {
            e->p++;
            v -= ae_mul(e);
        } else {
            return v;
        }
    }
}

static int64_t ae_shift(AsmEval *e)
{
    int64_t v = ae_add(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '<' && e->p[1] == '<') {
            e->p += 2;
            v <<= (ae_add(e) & 31);
        } else if (e->p[0] == '>' && e->p[1] == '>') {
            e->p += 2;
            v >>= (ae_add(e) & 31);
        } else {
            return v;
        }
    }
}

static int64_t ae_rel(AsmEval *e)
{
    int64_t v = ae_shift(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '<' && e->p[1] == '=') {
            e->p += 2;
            v = v <= ae_shift(e);
        } else if (e->p[0] == '>' && e->p[1] == '=') {
            e->p += 2;
            v = v >= ae_shift(e);
        } else if (e->p[0] == '<' && e->p[1] != '<') {
            e->p++;
            v = v < ae_shift(e);
        } else if (e->p[0] == '>' && e->p[1] != '>') {
            e->p++;
            v = v > ae_shift(e);
        } else {
            return v;
        }
    }
}

static int64_t ae_eq(AsmEval *e)
{
    int64_t v = ae_rel(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '=' && e->p[1] == '=') {
            e->p += 2;
            v = v == ae_rel(e);
        } else if (e->p[0] == '!' && e->p[1] == '=') {
            e->p += 2;
            v = v != ae_rel(e);
        } else {
            return v;
        }
    }
}

static int64_t ae_band(AsmEval *e)
{
    int64_t v = ae_eq(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '&' && e->p[1] != '&') {
            e->p++;
            v &= ae_eq(e);
        } else {
            return v;
        }
    }
}

static int64_t ae_bxor(AsmEval *e)
{
    int64_t v = ae_band(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '^') {
            e->p++;
            v ^= ae_band(e);
        } else {
            return v;
        }
    }
}

static int64_t ae_bor(AsmEval *e)
{
    int64_t v = ae_bxor(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '|' && e->p[1] != '|') {
            e->p++;
            v |= ae_bxor(e);
        } else {
            return v;
        }
    }
}

static int64_t ae_land(AsmEval *e)
{
    int64_t v = ae_bor(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '&' && e->p[1] == '&') {
            int64_t r;
            e->p += 2;
            r = ae_bor(e);
            v = (v != 0) && (r != 0);
        } else {
            return v;
        }
    }
}

static int64_t ae_lor(AsmEval *e)
{
    int64_t v = ae_land(e);
    for (;;) {
        ae_ws(e);
        if (e->p[0] == '|' && e->p[1] == '|') {
            int64_t r;
            e->p += 2;
            r = ae_land(e);
            v = (v != 0) || (r != 0);
        } else {
            return v;
        }
    }
}

static int64_t ae_cond(AsmEval *e)
{
    int64_t c = ae_lor(e);
    ae_ws(e);
    if (*e->p == '?') {
        int64_t a;
        int64_t b;
        e->p++;
        a = ae_cond(e);
        ae_ws(e);
        if (*e->p == ':')
            e->p++;
        b = ae_cond(e);
        return c ? a : b;
    }
    return c;
}

static int asmpp_eval_if(CcState *cc, AsmMacro *macros, const char *expr)
{
    Buf def;
    Buf exp;
    AsmEval e;
    int v;

    buf_init(&def);
    asmpp_expand_defined(cc, macros, expr, (int)strlen(expr), &def);
    buf_init(&exp);
    asmpp_expand_text(cc, macros, def.data ? def.data : "", def.len, &exp, 0);
    e.p = exp.data ? exp.data : "";
    e.cc = cc;
    e.macros = macros;
    e.depth = 0;
    v = (int)ae_cond(&e);
    buf_free(&def);
    buf_free(&exp);
    return v;
}

static void asmpp_process(CcState *cc, AsmMacro **macros, const char *path,
                          const char *display, const char *text, int len,
                          Buf *out, int depth);

static void asmpp_include(CcState *cc, AsmMacro **macros, const char *path,
                          const char *display, const char *rest, Buf *out,
                          int depth)
{
    Buf exp;
    const char *s;
    int quoted = 0;
    char name[512];
    int n = 0;
    char *resolved;
    char *text = NULL;
    int len = 0;

    buf_init(&exp);
    asmpp_expand_text(cc, *macros, rest, (int)strlen(rest), &exp, 0);
    s = exp.data ? exp.data : "";
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s == '"') {
        quoted = 1;
        s++;
        while (*s && *s != '"' && n < (int)sizeof(name) - 1)
            name[n++] = *s++;
    } else if (*s == '<') {
        s++;
        while (*s && *s != '>' && n < (int)sizeof(name) - 1)
            name[n++] = *s++;
    }
    name[n] = 0;
    buf_free(&exp);
    if (!n) {
        cc_error(cc, display, 1, 1, "#include requires a file name");
        return;
    }
    resolved = resolve_header_path(cc, path, name, quoted);
    if (!resolved ||
        !read_whole_file(cc, resolved, &text, &len)) {
        cc_error(cc, display, 1, 1, "cannot open assembly include '%s'", name);
        return;
    }
    asmpp_process(cc, macros, resolved, name, text, len, out, depth + 1);
}

static void asmpp_process(CcState *cc, AsmMacro **macros, const char *path,
                          const char *display, const char *text, int len,
                          Buf *out, int depth)
{
    typedef struct AsmCond {
        int parent;
        int active;
        int seen;
    } AsmCond;
    AsmCond conds[64];
    int ncond = 0;
    int i = 0;
    int lineno = 0;

    if (depth > CC_MAX_INCLUDE_DEPTH) {
        cc_error(cc, display, 1, 1, "assembly #include nested too deeply");
        return;
    }
    while (i < len) {
        Buf line;
        int active;
        const char *s;
        int n;

        buf_init(&line);
        lineno++;
        while (i < len) {
            int c = (unsigned char)text[i++];
            if (c == '\n') {
                int k = line.len;
                if (k > 0 && line.data[k - 1] == '\r')
                    k--;
                if (k > 0 && line.data[k - 1] == '\\') {
                    line.len = k - 1;
                    if (line.data)
                        line.data[line.len] = '\0';
                    continue;
                }
                break;
            }
            buf_putc(&line, c);
        }
        if (line.len > 0 && line.data[line.len - 1] == '\r') {
            line.len--;
            if (line.data)
                line.data[line.len] = '\0';
        }
        active = (ncond == 0) ? 1 : conds[ncond - 1].active;
        s = line.data ? line.data : "";
        n = line.len;
        {
            int k = 0;
            while (k < n && (s[k] == ' ' || s[k] == '\t'))
                k++;
            if (k < n && s[k] == '#') {
                int dstart;
                int dlen;
                const char *rest;
                k++;
                while (k < n && (s[k] == ' ' || s[k] == '\t'))
                    k++;
                dstart = k;
                while (k < n && asmpp_id_char((unsigned char)s[k]))
                    k++;
                dlen = k - dstart;
                rest = s + k;
                while (*rest == ' ' || *rest == '\t')
                    rest++;
                if (asmpp_word_is(s + dstart, dlen, "ifdef") ||
                    asmpp_word_is(s + dstart, dlen, "ifndef")) {
                    int is_ifndef =
                        asmpp_word_is(s + dstart, dlen, "ifndef");
                    int j = k;
                    int nstart;
                    int defined;
                    while (j < n && (s[j] == ' ' || s[j] == '\t'))
                        j++;
                    nstart = j;
                    while (j < n && asmpp_id_char((unsigned char)s[j]))
                        j++;
                    defined = asmpp_defined(cc, *macros, s + nstart,
                                            j - nstart);
                    if (ncond < 64) {
                        AsmCond *c = &conds[ncond++];
                        c->parent = active;
                        c->active = active && (is_ifndef ? !defined : defined);
                        c->seen = c->active;
                    }
                } else if (asmpp_word_is(s + dstart, dlen, "if")) {
                    int v = active ? asmpp_eval_if(cc, *macros, rest) : 0;
                    if (ncond < 64) {
                        AsmCond *c = &conds[ncond++];
                        c->parent = active;
                        c->active = active && v != 0;
                        c->seen = c->active;
                    }
                } else if (asmpp_word_is(s + dstart, dlen, "elif")) {
                    if (ncond > 0) {
                        AsmCond *c = &conds[ncond - 1];
                        int v = (c->parent && !c->seen)
                                    ? asmpp_eval_if(cc, *macros, rest) : 0;
                        c->active = c->parent && !c->seen && v != 0;
                        if (v)
                            c->seen = 1;
                    }
                } else if (asmpp_word_is(s + dstart, dlen, "else")) {
                    if (ncond > 0) {
                        AsmCond *c = &conds[ncond - 1];
                        c->active = c->parent && !c->seen;
                        c->seen = 1;
                    }
                } else if (asmpp_word_is(s + dstart, dlen, "endif")) {
                    if (ncond > 0)
                        ncond--;
                } else if (active && asmpp_word_is(s + dstart, dlen,
                                                    "define")) {
                    asmpp_define(cc, macros, rest, (int)strlen(rest));
                } else if (active && asmpp_word_is(s + dstart, dlen,
                                                    "undef")) {
                    int j = k;
                    int nstart;
                    while (j < n && (s[j] == ' ' || s[j] == '\t'))
                        j++;
                    nstart = j;
                    while (j < n && asmpp_id_char((unsigned char)s[j]))
                        j++;
                    asmpp_remove(macros, s + nstart, j - nstart);
                } else if (active && asmpp_word_is(s + dstart, dlen,
                                                    "include")) {
                    asmpp_include(cc, macros, path, display, rest, out,
                                  depth);
                } else if (active && asmpp_word_is(s + dstart, dlen,
                                                    "error")) {
                    cc_error(cc, display, lineno, 1, "%s",
                             *rest ? rest : "#error");
                } else if (active && asmpp_word_is(s + dstart, dlen,
                                                    "warning")) {
                    cc_warn(cc, display, lineno, 1, "%s",
                            *rest ? rest : "#warning");
                } else if (active && *rest && dlen > 0 &&
                           !asmpp_word_is(s + dstart, dlen, "line") &&
                           !asmpp_word_is(s + dstart, dlen, "pragma")) {
                    /* Unknown directive: keep it as an assembly comment. */
                    buf_put(out, line.data ? line.data : "", line.len);
                    buf_putc(out, '\n');
                }
            } else if (active) {
                AsmMacro *m = *macros;
                asmpp_expand_text(cc, m, s, n, out, 0);
                buf_putc(out, '\n');
            }
        }
        buf_free(&line);
    }
    if (ncond != 0)
        cc_error(cc, display, lineno, 1, "unterminated conditional directive");
}

int cc_parse_asm_file(CcState *cc, const char *path, const char *display_name,
                      int preprocess)
{
    char *text = NULL;
    int len = 0;
    const char *name;

    if (!cc || !path)
        return -1;
    name = display_name ? display_name : path;
    if (!read_whole_file(cc, path, &text, &len)) {
        cc_error(cc, name, 1, 1, "cannot open assembly file '%s'", path);
        return -1;
    }
    if (!preprocess)
        return cc_add_top_asm(cc, text, name, 1, -1);
    {
        Buf out;
        AsmMacro *macros = NULL;
        int rc;
        buf_init(&out);
        /* The compiler targets 32-bit x86 even when the host running the
         * assembler frontend is x86-64. */
        asmpp_define(cc, &macros, "__i386__ 1", 10);
        asmpp_define(cc, &macros, "__i386 1", 9);
        asmpp_define(cc, &macros, "i386 1", 6);
        asmpp_define(cc, &macros, "__ELF__ 1", 9);
        asmpp_define(cc, &macros, "__MINICC__ 1", 12);
        asmpp_process(cc, &macros, name, name, text, len, &out, 0);
        rc = cc_add_top_asm(cc, out.data ? out.data : "", name, 1, -1);
        buf_free(&out);
        return rc;
    }
}


/* ------------------------------------------------------------------ */
/* Translation-unit isolation (M13a)                                   */
/* ------------------------------------------------------------------ */

void cc_reset_tu(CcState *cc)
{
    Sym *s;

    if (!cc)
        return;

    /* Preprocessor: back to predefined + `-D` only (drops include guards,
     * helper macros, `#undef`s ...). */
    macro_restore_base(cc);

    /* ISO C23 6.10.10.2: __DATE__/__TIME__ are re-snapshotted per unit. */
    cc_init_datetime(cc);

    /* File-scope tags: the whole tag namespace section of this CcState. */
    cc->tags = NULL;

    /* File-scope names: every `static` function/object, typedef and enum
     * constant of the finished unit becomes invisible to lookup but stays on
     * the global list for code generation.  External linkage names stay
     * shared across translation units. */
    for (s = cc->globals; s; s = s->next_global) {
        if (s->kind == SYM_TYPEDEF || s->kind == SYM_ENUM_CONST)
            s->tu_hidden = 1;
        else if (s->is_static)
            s->tu_hidden = 1;
    }

    /* Start a new unit: declarations of shared names made from now on are
     * fresh declarations, not redeclarations of the previous unit's. */
    cc->tu_id++;

    /* Diagnostics stay cumulative; only the file scratch is reset. */
    cc->cur_file = NULL;
    cc->cur_line = 0;
    cc->cur_col = 0;
}

int cc_parse_tu_file(CcState *cc, const char *path, const char *display_name)
{
    if (!cc || !path)
        return -1;
    cc_reset_tu(cc);
    return cc_parse_file(cc, path, display_name);
}
