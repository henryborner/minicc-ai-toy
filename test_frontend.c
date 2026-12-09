/* MiniCC compiler frontend host test suite (Milestone M3).
 *
 * 100% original MIT code.  Build with the host C compiler only:
 *   clang -std=c11 -Wall -Wextra -Werror -Isrc test_frontend.c src files
 *
 * argv[1] is a scratch directory (created by build_minicc.py).
 */

#include "minicc.h"
#include "codegen_x86.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static int g_failures;
static char g_diag[32768];
static void check(int cond, const char *what)
{
    g_checks++;
    if (!cond) {
        g_failures++;
        printf("  FAIL: %s\n", what);
        if (g_diag[0])
            printf("        diagnostics: %s", g_diag);
    }
}
static void diag_collect(void *ud, const char *msg)
{
    int used;
    (void)ud;
    used = (int)strlen(g_diag);
    if (used < (int)sizeof(g_diag) - 2)
        snprintf(g_diag + used, sizeof(g_diag) - (size_t)used, "%s\n", msg);
}
static CcState *make_cc(void)
{
    CcState *cc = cc_new();
    g_diag[0] = '\0';
    if (cc)
        cc_set_diag(cc, diag_collect, NULL);
    return cc;
}
static int parse_ok(CcState *cc, const char *name, const char *src)
{
    int before = cc_error_count(cc);
    int rc = cc_parse_text(cc, name, src);
    return rc == 0 && cc_error_count(cc) == before;
}
static int parse_fails(CcState *cc, const char *name, const char *src)
{
    int before = cc_error_count(cc);
    int rc = cc_parse_text(cc, name, src);
    return rc != 0 || cc_error_count(cc) > before;
}
static Sym *find_local(Sym *fn, const char *name)
{
    Sym *s;
    if (!fn)
        return NULL;
    for (s = fn->locals; s; s = s->next_local) {
        if (s->name && strcmp(s->name, name) == 0)
            return s;
    }
    return NULL;
}
static int init_children(InitItem *it)
{
    int n = 0;
    InitItem *c;
    if (!it)
        return 0;
    for (c = it->children; c; c = c->next)
        n++;
    return n;
} /* M7b helpers: direct children of an INIT_LIST by ordinal / by index. */
static InitItem *init_child_n(InitItem *it, int n)
{
    InitItem *c;
    if (!it)
        return NULL;
    for (c = it->children; c; c = c->next) {
        if (n-- == 0)
            return c;
    }
    return NULL;
}
static InitItem *init_find_child(InitItem *it, int index)
{
    InitItem *c;
    if (!it)
        return NULL;
    for (c = it->children; c; c = c->next) {
        if (c->index == index)
            return c;
    }
    return NULL;
}
static void collect_nodes(Node *n, NodeKind kind, Node **out, int *count,
                          int max)
{
    Node *slots[8];
    int i;
    if (!n || *count >= max)
        return;
    if (n->kind == kind)
        out[(*count)++] = n;
    slots[0] = n->lhs;
    slots[1] = n->rhs;
    slots[2] = n->cond;
    slots[3] = n->then;
    slots[4] = n->els;
    slots[5] = n->body;
    slots[6] = n->next;
    slots[7] = n->args;
    for (i = 0; i < 8; i++)
        collect_nodes(slots[i], kind, out, count, max);
    collect_nodes(n->init, kind, out, count, max);
    collect_nodes(n->inc, kind, out, count, max);
} /* Local declaration initializers live on the symbol, so a plain body walk *
     misses compound literals written in `T x = (T){...};`. */
static void collect_fn_nodes(Sym *fn, NodeKind kind, Node **out, int *count,
                             int max)
{
    Sym *s;
    if (!fn)
        return;
    collect_nodes(fn->body, kind, out, count, max);
    for (s = fn->locals; s; s = s->next_local) {
        if (s->init && s->init->kind == INIT_EXPR && s->init->expr)
            collect_nodes(s->init->expr, kind, out, count, max);
    }
}
static int64_t eval_init(CcState *cc, Sym *s, int *ok)
{
    int64_t v = 0;
    int uns = 0;
    *ok = 0;
    if (!s || !s->init || s->init->kind != INIT_EXPR || !s->init->expr)
        return 0;
    if (cc_eval_const(cc, s->init->expr, &v, &uns)) {
        *ok = 1;
        return v;
    }
    return 0;
}
static int eval_fp(CcState *cc, Sym *s, double *out)
{
    if (!s || !s->init || s->init->kind != INIT_EXPR || !s->init->expr)
        return 0;
    return cc_eval_const_fp(cc, s->init->expr, out);
}
static int fp_close(double a, double b, double rel)
{
    double d = a - b;
    if (d < 0.0)
        d = -d;
    if (b < 0.0)
        b = -b;
    if (b < 1.0)
        b = 1.0;
    return d <= rel * b;
}
static int global_expr_kind(Sym *s)
{
    if (!s || !s->init || s->init->kind != INIT_EXPR || !s->init->expr)
        return -1;
    return (int)s->init->expr->kind;
}
static int global_expr_type_kind(Sym *s)
{
    if (!s || !s->init || s->init->kind != INIT_EXPR || !s->init->expr ||
        !s->init->expr->type)
        return -1;
    return (int)s->init->expr->type->kind;
}
static int64_t init_int(CcState *cc, InitItem *it, int *ok)
{
    int64_t v = 0;
    int uns = 0;
    *ok = 0;
    if (!it || it->kind != INIT_EXPR || !it->expr)
        return 0;
    if (cc_eval_const(cc, it->expr, &v, &uns)) {
        *ok = 1;
        return v;
    }
    return 0;
}
static int init_fp_value(CcState *cc, InitItem *it, double *out)
{
    if (!it || it->kind != INIT_EXPR || !it->expr)
        return 0;
    return cc_eval_const_fp(cc, it->expr, out);
}
static int member_offset(Type *ty, const char *name)
{
    Member *m;
    if (!ty)
        return -1;
    for (m = ty->members; m; m = m->next) {
        if (m->name && strcmp(m->name, name) == 0)
            return m->offset;
    }
    return -1;
} /* Depth-first AST search used by the M7a value-semantics checks. */
static Node *ast_find(Node *n, NodeKind kind)
{
    static const int kMax = 8;
    Node *slots[8];
    Node *r;
    int i;
    if (!n)
        return NULL;
    if (n->kind == kind)
        return n;
    slots[0] = n->lhs;
    slots[1] = n->rhs;
    slots[2] = n->cond;
    slots[3] = n->then;
    slots[4] = n->els;
    slots[5] = n->body;
    slots[6] = n->next;
    slots[7] = n->args;
    for (i = 0; i < kMax; i++) {
        r = ast_find(slots[i], kind);
        if (r)
            return r;
    }
    r = ast_find(n->init, kind);
    if (r)
        return r;
    return ast_find(n->inc, kind);
} /* Collect every call expression whose result is a struct/union. */
static void collect_aggregate_calls(Node *n, Node **out, int *count, int max)
{
    Node *slots[8];
    int i;
    if (!n || *count >= max)
        return;
    if (n->kind == ND_CALL && n->type &&
        (n->type->kind == TY_STRUCT || n->type->kind == TY_UNION))
        out[(*count)++] = n;
    slots[0] = n->lhs;
    slots[1] = n->rhs;
    slots[2] = n->cond;
    slots[3] = n->then;
    slots[4] = n->els;
    slots[5] = n->body;
    slots[6] = n->next;
    slots[7] = n->args;
    for (i = 0; i < 8; i++)
        collect_aggregate_calls(slots[i], out, count, max);
    collect_aggregate_calls(n->init, out, count, max);
    collect_aggregate_calls(n->inc, out, count, max);
} /* Locate `call(...).member` inside a function body (M7a rvalue access). */
static Node *find_member_of_call(Node *n)
{
    Node *slots[8];
    Node *r;
    int i;
    if (!n)
        return NULL;
    if (n->kind == ND_MEMBER && n->lhs && n->lhs->kind == ND_CALL)
        return n;
    slots[0] = n->lhs;
    slots[1] = n->rhs;
    slots[2] = n->cond;
    slots[3] = n->then;
    slots[4] = n->els;
    slots[5] = n->body;
    slots[6] = n->next;
    slots[7] = n->args;
    for (i = 0; i < 8; i++) {
        r = find_member_of_call(slots[i]);
        if (r)
            return r;
    }
    r = find_member_of_call(n->init);
    if (r)
        return r;
    return find_member_of_call(n->inc);
} /* Locate a discarded aggregate call statement `make_pt(9, 9);`. */
static Node *find_discard_call(Node *n)
{
    Node *slots[8];
    Node *r;
    int i;
    if (!n)
        return NULL;
    if (n->kind == ND_EXPR_STMT && n->lhs && n->lhs->kind == ND_CALL)
        return n->lhs;
    slots[0] = n->lhs;
    slots[1] = n->rhs;
    slots[2] = n->cond;
    slots[3] = n->then;
    slots[4] = n->els;
    slots[5] = n->body;
    slots[6] = n->next;
    slots[7] = n->args;
    for (i = 0; i < 8; i++) {
        r = find_discard_call(slots[i]);
        if (r)
            return r;
    }
    r = find_discard_call(n->init);
    if (r)
        return r;
    return find_discard_call(n->inc);
} static int64_t global_int(CcState *cc, const char *name, int *ok)
{
    return eval_init(cc, cc_find_global(cc, name), ok);
}
/* ------------------------------------------------------------------ */
static void test_macros(void)
{
    CcState *cc = make_cc();
    const char *src = "#define A 1\n"
                      "#define B(x) ((x) + A)\n"
                      "#define ADD(a, b) ((a) + (b))\n"
                      "#if defined(A) && A * 2 == 2\n"
                      "int ok = B(2);\n"
                      "#else\n"
                      "int bad1;\n"
                      "#endif\n"
                      "#ifndef NOPE\n"
                      "int ok2 = ADD(3, 4);\n"
                      "#endif\n"
                      "#undef A\n"
                      "#ifdef A\n"
                      "int bad2;\n"
                      "#endif\n"
                      "#define STR(x) #x\n"
                      "#define SX(x) #x\n"
                      "#define CAT(a, b) a ## b\n"
                      "#define INC(x) ((x) + 1)\n"
                      "int nested = INC(INC(1));\n"
                      "char *ss = STR(hello);\n"
                      "char *empty = SX();\n"
                      "int CAT(foo, bar) = 7;\n";
    Sym *ok;
    Sym *ok2;
    Sym *ss;
    Sym *empty;
    Sym *foobar;
    Sym *nested;
    int64_t v;
    int good;
    printf("[test] macros / #if / stringify / paste\n");
    check(parse_ok(cc, "macros.c", src), "macro source parses");
    ok = cc_find_global(cc, "ok");
    ok2 = cc_find_global(cc, "ok2");
    ss = cc_find_global(cc, "ss");
    empty = cc_find_global(cc, "empty");
    foobar = cc_find_global(cc, "foobar");
    nested = cc_find_global(cc, "nested");
    check(ok != NULL && ok2 != NULL, "macro results are declared");
    check(cc_find_global(cc, "bad1") == NULL, "#else branch skipped");
    check(cc_find_global(cc, "bad2") == NULL, "#undef disables macro");
    v = eval_init(cc, ok, &good);
    check(good && v == 3, "B(2) == 3");
    v = eval_init(cc, ok2, &good);
    check(good && v == 7, "ADD(3,4) == 7");
    check(ss && ss->init && ss->init->expr && ss->init->expr->kind == ND_STR &&
              ss->init->expr->strlit &&
              strcmp(ss->init->expr->strlit->data, "hello") == 0,
          "stringification produces \"hello\"");
    check(empty && empty->init && empty->init->expr &&
              empty->init->expr->kind == ND_STR && empty->init->expr->strlit &&
              empty->init->expr->strlit->len == 1 &&
              strcmp(empty->init->expr->strlit->data, "") == 0,
          "SX() supplies an empty macro argument");
    v = eval_init(cc, nested, &good);
    check(good && v == 3, "nested macro argument INC(INC(1)) == 3");
    check(foobar != NULL && foobar->type && foobar->type->kind == TY_INT,
          "token paste produces foobar");
    cc_free(cc);
}
static void test_preprocessor_expressions(void)
{
    CcState *cc = make_cc();
    const char *src = "#define X 3\n"
                      "#if (1 ? 2 : 3) == 2 && !defined(NOPE)\n"
                      "int good1;\n"
                      "#endif\n"
                      "#if 0\n"
                      "int bad1;\n"
                      "#elif X == 3\n"
                      "int good2;\n"
                      "#else\n"
                      "int bad2;\n"
                      "#endif\n"
                      "#if (1 << 4) == 16 && (7 & 3) == 3 && (7 | 8) == 15\n"
                      "int good3;\n"
                      "#endif\n"
                      "#if -1 < 0 && ~0 == -1\n"
                      "int good4;\n"
                      "#endif\n";
    printf("[test] #if constant expressions\n");
    check(parse_ok(cc, "ifexpr.c", src), "#if expressions parse");
    check(cc_find_global(cc, "good1") != NULL, "ternary + defined()");
    check(cc_find_global(cc, "good2") != NULL, "#elif taken");
    check(cc_find_global(cc, "good3") != NULL, "shift/bitwise ops");
    check(cc_find_global(cc, "good4") != NULL, "unary ops");
    check(cc_find_global(cc, "bad1") == NULL &&
              cc_find_global(cc, "bad2") == NULL,
          "inactive branches removed");
    cc_free(cc);
}
static void test_builtin_headers(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n"
        "#include <stdint.h>\n"
        "#include <stdbool.h>\n"
        "#include <stdatomic.h>\n"
        "#include <stddef.h>\n"
        "#include <stdarg.h>\n"
        "#include <ctype.h>\n"
        "#include <limits.h>\n"
        "#include <errno.h>\n"
        "#include <unistd.h>\n"
        "#include <fcntl.h>\n"
        "#include <sys/types.h>\n"
        "#include <assert.h>\n"
        "#include <minios.h>\n"
        "int __attribute__((unused)) attr_var;\n"
        "void die(void) __attribute__((noreturn));\n"
        "int localcall(void) { extern int puts(const char *s); return "
        "puts(\"y\"); }\n"
        "int run(void) {\n"
        "    bool b = true;\n"
        "    size_t n = strlen(\"x\");\n"
        "    uint32_t t = minios_ticks_ms();\n"
        "    errno = 0;\n"
        "    fprintf(stdout, \"%d\", (int)n + (int)b + (int)t + errno);\n"
        "    return (int)sizeof(int32_t) + INT32_MAX % 2;\n"
        "}\n";
    Sym *printf_sym;
    Sym *uint32;
    Sym *run;
    printf("[test] embedded standard headers and rt_exports\n");
    check(parse_ok(cc, "headers.c", src), "builtin headers parse");
    printf_sym = cc_find_global(cc, "printf");
    uint32 = cc_find_global(cc, "uint32_t");
    run = cc_find_global(cc, "run");
    check(printf_sym && printf_sym->is_rt &&
              printf_sym->rt_addr == rt_find_export("printf"),
          "printf linked to rt_exports");
    check(printf_sym && printf_sym->type &&
              printf_sym->type->kind == TY_FUNC &&
              printf_sym->type->is_variadic,
          "printf is variadic");
    check(uint32 && uint32->kind == SYM_TYPEDEF && uint32->type &&
              uint32->type->size == 4 && uint32->type->is_unsigned,
          "uint32_t is a 4-byte unsigned typedef");
    check(run && run->is_defined, "run() function body parsed");
    check(cc_find_global(cc, "attr_var") != NULL &&
              cc_find_global(cc, "die") != NULL,
          "GNU __attribute__ decorations are skipped");
    check(cc_find_global(cc, "localcall") &&
              cc_find_global(cc, "localcall")->is_defined,
          "block-scope extern function declaration");
    cc_free(cc);
    cc = make_cc();
    check(parse_ok(cc, "quoted.c",
                   "#include \"string.h\"\n"
                   "int q = (int)sizeof(size_t);\n"),
          "quoted include falls back to builtin headers");
    check(cc_find_global(cc, "size_t") != NULL,
          "quoted builtin string.h defines size_t");
    cc_free(cc);
    cc = make_cc();
    check(parse_ok(cc, "extern.c",
                   "extern int puts(const char *s);\n"
                   "int f(void) { return puts(\"x\"); }\n"),
          "explicit extern runtime prototype parses");
    check(cc_find_global(cc, "puts") && cc_find_global(cc, "puts")->is_rt &&
              cc_find_global(cc, "puts")->rt_addr == rt_find_export("puts"),
          "explicit extern function links to rt_exports");
    cc_free(cc);
}
static void test_struct_union_enum(void)
{
    CcState *cc = make_cc();
    const char *src = "#include <stddef.h>\n"
                      "typedef struct Point { int x; int y; } Point;\n"
                      "struct Nest { char c; Point p; int arr[3]; };\n"
                      "union U { int i; char c[8]; };\n"
                      "enum Color { RED = 1, GREEN, BLUE = 7 };\n"
                      "struct Nest g;\n"
                      "Point gp = { 1, 2 };\n"
                      "int grid[2][3] = { {1,2,3}, {4,5,6} };\n"
                      "int gsz = sizeof(struct Nest);\n"
                      "int off = offsetof(struct Nest, arr);\n"
                      "int garr2[7];\n"
                      "int garr2sz = sizeof(garr2);\n"
                      "typedef enum { AA, BB } E;\n"
                      "E e = BB;\n";
    Sym *point;
    Sym *nest;
    Sym *u;
    Sym *g;
    Sym *gp;
    Sym *grid;
    Sym *red;
    Sym *green;
    Sym *blue;
    Sym *gsz;
    Sym *off;
    Sym *garr2sz;
    int64_t v;
    int good;
    printf("[test] struct/union/enum/typedef layout\n");
    check(parse_ok(cc, "aggregate.c", src), "aggregate source parses");
    point = cc_find_global(cc, "Point");
    nest = NULL;
    u = NULL;
    {
        Type *nest_ty = cc_find_tag(cc, "Nest");
        Type *u_ty = cc_find_tag(cc, "U");
        check(nest_ty != NULL, "struct tag Nest is registered");
        check(u_ty != NULL, "union tag U is registered");
        if (nest_ty) {
            nest = (Sym *)cc_alloc(cc, (int)sizeof(Sym));
            nest->type = nest_ty;
        }
        if (u_ty) {
            u = (Sym *)cc_alloc(cc, (int)sizeof(Sym));
            u->type = u_ty;
        }
    }
    g = cc_find_global(cc, "g");
    gp = cc_find_global(cc, "gp");
    grid = cc_find_global(cc, "grid");
    red = cc_find_global(cc, "RED");
    green = cc_find_global(cc, "GREEN");
    blue = cc_find_global(cc, "BLUE");
    gsz = cc_find_global(cc, "gsz");
    off = cc_find_global(cc, "off");
    garr2sz = cc_find_global(cc, "garr2sz");
    check(point && point->type && point->type->size == 8 &&
              point->type->align == 4,
          "Point is 8 bytes, align 4");
    check(point && member_offset(point->type, "x") == 0 &&
              member_offset(point->type, "y") == 4,
          "Point member offsets");
    check(nest && nest->type && nest->type->size == 24 &&
              member_offset(nest->type, "c") == 0 &&
              member_offset(nest->type, "p") == 4 &&
              member_offset(nest->type, "arr") == 12,
          "Nest layout");
    check(u && u->type && u->type->size == 8 &&
              member_offset(u->type, "c") == 0,
          "union layout");
    check(g && g->type && g->type->size == 24, "global struct variable size");
    check(gp && gp->init && gp->init->kind == INIT_LIST &&
              init_children(gp->init) == 2,
          "Point brace initializer");
    check(grid && grid->type && grid->type->kind == TY_ARRAY &&
              grid->type->array_len == 2 && grid->type->size == 24,
          "multi-dimensional array size");
    check(red && red->kind == SYM_ENUM_CONST && red->enum_val == 1 && green &&
              green->enum_val == 2 && blue && blue->enum_val == 7,
          "enum constant values");
    v = eval_init(cc, gsz, &good);
    check(good && v == 24, "sizeof(struct Nest) constant folded to 24");
    v = eval_init(cc, off, &good);
    check(good && v == 12, "offsetof(struct Nest, arr) == 12");
    v = eval_init(cc, garr2sz, &good);
    check(good && v == 28, "sizeof(array variable) == 28");
    cc_free(cc);
}
static void test_function_pointers(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stdlib.h>\n"
        "int cmp(const void *a, const void *b);\n"
        "int (*fp)(const void *, const void *);\n"
        "int call(int (*f)(const void *, const void *), const void *a,\n"
        "         const void *b) { return f(a, b); }\n"
        "int arrange(int *arr) { qsort(arr, 4, sizeof(int), cmp); return "
        "fp(arr, arr); }\n"
        "int (*table[3])(int);\n"
        "int oldstyle(int x);\n"
        "int oldstyle(int x) { return x; }\n";
    Sym *fp;
    Sym *call;
    Sym *arrange;
    Sym *qsort_sym;
    Sym *table;
    printf("[test] function pointers and qsort\n");
    check(parse_ok(cc, "fnptr.c", src), "function pointer source parses");
    fp = cc_find_global(cc, "fp");
    call = cc_find_global(cc, "call");
    arrange = cc_find_global(cc, "arrange");
    qsort_sym = cc_find_global(cc, "qsort");
    table = cc_find_global(cc, "table");
    check(fp && fp->type && fp->type->kind == TY_PTR && fp->type->base &&
              fp->type->base->kind == TY_FUNC &&
              fp->type->base->nparams == 2 &&
              fp->type->base->base->kind == TY_INT,
          "function pointer type shape");
    check(call && call->type && call->type->kind == TY_FUNC &&
              call->type->nparams == 3 &&
              call->type->params[0]->kind == TY_PTR &&
              call->type->params[0]->base->kind == TY_FUNC,
          "function pointer parameter");
    check(qsort_sym && qsort_sym->is_rt &&
              qsort_sym->rt_addr == rt_find_export("qsort"),
          "qsort resolves through rt_exports");
    check(arrange && arrange->type && arrange->type->nparams == 1,
          "qsort call type-checked");
    check(table && table->type && table->type->kind == TY_ARRAY &&
              table->type->array_len == 3 &&
              table->type->base->kind == TY_PTR &&
              table->type->base->base->kind == TY_FUNC,
          "array of function pointers");
    check(cc_find_global(cc, "oldstyle") &&
              cc_find_global(cc, "oldstyle")->is_defined,
          "prototype is compatible with its definition");
    cc_free(cc);
}
static void test_initializers_and_frames(void)
{
    CcState *cc = make_cc();
    const char *src =
        "struct S { char c; int i; short s; };\n"
        "int gsz = sizeof(struct S);\n"
        "int garr[5] = { 1, 2 };\n"
        "char msg[] = \"hi\";\n"
        "char msg2[5] = \"hi\";\n"
        "unsigned short int usi;\n"
        "long int li;\n"
        "unsigned long int uli;\n"
        "signed char sc;\n"
        "int f(int a, char b) {\n"
        "    char buf[10];\n"
        "    struct S s;\n"
        "    int x = 3;\n"
        "    long y;\n"
        "    return sizeof(buf) + (int)sizeof(s) + a + b + x + (int)y;\n"
        "}\n"
        "int counter(void) { static int n = 0; n++; return n; }\n"
        "int ext_use(void) { extern int some_extern; return some_extern; }\n";
    Sym *gsz;
    Sym *garr;
    Sym *msg;
    Sym *msg2;
    Sym *f;
    Sym *a;
    Sym *b;
    Sym *buf;
    Sym *s;
    Sym *x;
    Sym *y;
    int64_t v;
    int good;
    printf("[test] initializers, sizeof and stack frame layout\n");
    check(parse_ok(cc, "frame.c", src), "frame source parses");
    gsz = cc_find_global(cc, "gsz");
    garr = cc_find_global(cc, "garr");
    msg = cc_find_global(cc, "msg");
    msg2 = cc_find_global(cc, "msg2");
    f = cc_find_global(cc, "f");
    v = eval_init(cc, gsz, &good);
    check(good && v == 12, "sizeof(struct S) == 12");
    check(garr && garr->init && init_children(garr->init) == 2,
          "partial array initializer keeps two items");
    check(garr && garr->type && garr->type->size == 20,
          "array retains full 5-element size (trailing zero fill)");
    check(msg && msg->type && msg->type->kind == TY_ARRAY &&
              msg->type->array_len == 3 && msg->str_init &&
              msg->str_init->len == 3 &&
              strcmp(msg->str_init->data, "hi") == 0,
          "char[] string initializer length");
    check(msg2 && msg2->type && msg2->type->array_len == 5 && msg2->str_init,
          "char[5] string initializer");
    check(cc_find_global(cc, "usi") &&
              cc_find_global(cc, "usi")->type->size == 2 &&
              cc_find_global(cc, "usi")->type->is_unsigned,
          "unsigned short int combination");
    check(cc_find_global(cc, "li") &&
              cc_find_global(cc, "li")->type->size == 4 &&
              !cc_find_global(cc, "li")->type->is_unsigned,
          "long int combination");
    check(cc_find_global(cc, "uli") &&
              cc_find_global(cc, "uli")->type->size == 4 &&
              cc_find_global(cc, "uli")->type->is_unsigned,
          "unsigned long int combination");
    check(cc_find_global(cc, "sc") &&
              cc_find_global(cc, "sc")->type->size == 1 &&
              !cc_find_global(cc, "sc")->type->is_unsigned,
          "signed char combination");
    check(f && f->type && f->type->kind == TY_FUNC && f->type->nparams == 2 &&
              f->frame_size > 0 && (f->frame_size % 16) == 0,
          "function frame size aligned to 16");
    a = find_local(f, "a");
    b = find_local(f, "b");
    buf = find_local(f, "buf");
    s = find_local(f, "s");
    x = find_local(f, "x");
    y = find_local(f, "y");
    check(a && a->is_param && a->offset == 8, "first parameter at EBP+8");
    check(b && b->is_param && b->offset == 12, "second parameter at EBP+12");
    check(buf && buf->offset < 0 && buf->offset + 10 <= 0,
          "local array has negative EBP offset and room");
    check(s && s->offset < 0 && s->type && s->type->size == 12,
          "local struct layout");
    check(x && x->offset < 0 && y && y->offset < 0 && x->offset != y->offset,
          "distinct local offsets");
    {
        Sym *counter = cc_find_global(cc, "counter");
        Sym *n = find_local(counter, "n");
        Sym *ext = find_local(cc_find_global(cc, "ext_use"), "some_extern");
        check(counter && counter->is_defined && n && n->is_local &&
                  n->is_static && n->asm_label && n->has_init &&
                  n->offset == 0,
              "static local has unique label and compile-time init");
        check(ext && ext->is_extern && ext->offset == 0,
              "extern local alias has no stack slot");
    }
    cc_free(cc);
}
static void test_multi_file(const char *dir)
{
    CcState *cc = make_cc();
    char path_h[1024];
    char path_a[1024];
    char path_b[1024];
    FILE *fp;
    Sym *add;
    Sym *use;
    printf("[test] multi-file translation unit\n");
    snprintf(path_h, sizeof(path_h), "%s/fe_b.h", dir);
    snprintf(path_a, sizeof(path_a), "%s/fe_a.c", dir);
    snprintf(path_b, sizeof(path_b), "%s/fe_b.c", dir);
    fp = fopen(path_h, "wb");
    if (fp) {
        fputs("#ifndef FE_B_H\n"
              "#define FE_B_H\n"
              "typedef int myint;\n"
              "myint add(myint a, myint b);\n"
              "#define BVAL 2\n"
              "#endif\n",
              fp);
        fclose(fp);
    }
    fp = fopen(path_a, "wb");
    if (fp) {
        fputs("#include \"fe_b.h\"\n"
              "myint add(myint a, myint b) { return a + b; }\n",
              fp);
        fclose(fp);
    }
    fp = fopen(path_b, "wb");
    if (fp) {
        fputs("#include \"fe_b.h\"\n"
              "#include <string.h>\n"
              "int use(void) { return add(1, BVAL) + (int)strlen(\"z\"); }\n",
              fp);
        fclose(fp);
    }
    check(cc_parse_file(cc, path_a, path_a) == 0,
          "first file parses with quoted include");
    check(cc_parse_file(cc, path_b, path_b) == 0,
          "second file shares the same translation unit");
    add = cc_find_global(cc, "add");
    use = cc_find_global(cc, "use");
    check(add && add->is_defined && add->type && add->type->nparams == 2,
          "cross-file function declaration merged");
    check(use && use->is_defined, "second file function defined");
    check(cc_error_count(cc) == 0, "multi-file diagnostics are clean");
    cc_free(cc);
}
/* Count the file-scope symbols with this name (all translation units),
 * returning the newest two matches. */
static int count_globals(CcState *cc, const char *name, SymKind kind,
                         Sym **a, Sym **b)
{
    Sym *s;
    int n = 0;

    if (a)
        *a = NULL;
    if (b)
        *b = NULL;
    for (s = cc->globals; s; s = s->next_global) {
        if (!s->name || strcmp(s->name, name) != 0)
            continue;
        if (kind != (SymKind)-1 && s->kind != kind)
            continue;
        if (n == 0 && a)
            *a = s;
        else if (n == 1 && b)
            *b = s;
        n++;
    }
    return n;
}

static void test_multi_tu_isolation(const char *dir)
{
    CcState *cc = make_cc();
    CgOutput out;
    char path_a[1024];
    char path_b[1024];
    char path_c[1024];
    FILE *fp;
    Sym *h_a = NULL;
    Sym *h_b = NULL;
    Sym *c_a = NULL;
    Sym *c_b = NULL;
    Sym *shared;
    Sym *other;
    Sym *t_a = NULL;
    Sym *t_b = NULL;
    Sym *e_a = NULL;
    Sym *e_b = NULL;
    Sym *link_new = NULL;
    Sym *link_ext = NULL;

    printf("[test] multi-TU file-scope isolation (M13a)\n");
    snprintf(path_a, sizeof(path_a), "%s/m13a_a.c", dir);
    snprintf(path_b, sizeof(path_b), "%s/m13a_b.c", dir);
    snprintf(path_c, sizeof(path_c), "%s/m13a_c.c", dir);

    fp = fopen(path_a, "wb");
    if (fp) {
        fputs("#define TU1_ONLY 1\n"
              "struct tu_tag { int a; };\n"
              "typedef int tu_int;\n"
              "enum tu_enum { TU_ONE = 1 };\n"
              "static int counter = 1;\n"
              "static int helper(void) { return 10; }\n"
              "int tu_shared;\n"
              "extern int tu_other;\n"
              "int tu_a_probe(void)\n"
              "{\n"
              "    return helper() + counter + TU_ONE + (int)sizeof(tu_int);\n"
              "}\n",
              fp);
        fclose(fp);
    }
    fp = fopen(path_b, "wb");
    if (fp) {
        fputs("struct tu_tag { long b; };\n"
              "typedef long tu_int;\n"
              "enum tu_enum { TU_ONE = 2 };\n"
              "static int counter = 2;\n"
              "static int helper(void) { return 20; }\n"
              "int tu_shared = 5;\n"
              "int tu_other = 42;\n"
              "#ifndef TU1_ONLY\n"
              "#define TU1_ONLY 0\n"
              "#endif\n"
              "int tu_b_probe(void)\n"
              "{\n"
              "    return helper() + counter + TU_ONE + (int)sizeof(tu_int) +\n"
              "           TU1_ONLY;\n"
              "}\n",
              fp);
        fclose(fp);
    }
    fp = fopen(path_c, "wb");
    if (fp) {
        fputs("#ifndef TU1_ONLY\n"
              "#define TU_C_LEAK 0\n"
              "#else\n"
              "#define TU_C_LEAK 1\n"
              "#endif\n"
              "int tu_c_probe(void) { return TU_C_LEAK; }\n",
              fp);
        fclose(fp);
    }

    check(cc_parse_tu_file(cc, path_a, path_a) == 0,
          "TU 1 parses with its own macros, tags and statics");
    check(cc_parse_tu_file(cc, path_b, path_b) == 0,
          "TU 2 re-declares colliding statics/typedefs/tags without errors");
    check(cc_parse_tu_file(cc, path_c, path_c) == 0,
          "TU 3 does not inherit TU 1's macros");
    check(cc_error_count(cc) == 0, "multi-TU diagnostics are clean");

    /* `static` definitions of both units survive on the global list (so the
     * code generator still emits them) but are detached from lookup. */
    check(count_globals(cc, "helper", SYM_FUNC, &h_a, &h_b) == 2,
          "two independent file-scope static functions named helper");
    check(h_a && h_b && h_a != h_b && h_a->is_static && h_b->is_static &&
              h_a->is_defined && h_b->is_defined,
          "both static helpers are distinct defined symbols");
    check(h_a && h_a->tu_hidden && h_b && h_b->tu_hidden,
          "file-scope statics are hidden from name lookup after a TU reset");
    check(count_globals(cc, "counter", SYM_VAR, &c_a, &c_b) == 2,
          "two independent file-scope static variables named counter");

    /* One link-visible object: TU 1's tentative definition was completed by
     * TU 2's initialized definition. */
    shared = cc_find_global(cc, "tu_shared");
    check(shared && count_globals(cc, "tu_shared", SYM_VAR, NULL, NULL) == 1 &&
              shared->is_defined && shared->has_init && !shared->is_static &&
              !shared->tu_hidden,
          "tentative definition merges with later initialized definition");
    other = cc_find_global(cc, "tu_other");
    check(other && other->is_defined && other->has_init && !other->tu_hidden,
          "extern declaration binds to the other unit's definition");

    /* Typedef/enumerator/tag namespaces are per translation unit. */
    check(count_globals(cc, "tu_int", SYM_TYPEDEF, &t_a, &t_b) == 2 &&
              t_a != t_b && t_a->tu_hidden && t_b->tu_hidden,
          "colliding typedefs from different units stay separate");
    check(count_globals(cc, "TU_ONE", SYM_ENUM_CONST, &e_a, &e_b) == 2 &&
              e_a->enum_val == 2 && e_b->enum_val == 1,
          "colliding enum constants from different units keep their values");
    check(cc_find_tag(cc, "tu_tag") == NULL,
          "file-scope tags are detached at a translation-unit boundary");

    /* Macros do not leak: a fresh unit sees only predefined + -D macros. */
    cc_reset_tu(cc);
    check(parse_ok(cc, "m13a_macro.c",
                   "#ifdef TU1_ONLY\n"
                   "#error TU macro leaked\n"
                   "#endif\n"
                   "int tu_macro_probe(void);\n"),
          "TU 1's #define does not leak into a fresh translation unit");

    /* A later unit's `static` object is a separate object even when an
     * earlier unit declared the same name with external linkage. */
    cc_reset_tu(cc);
    check(parse_ok(cc, "m13a_link.c", "int link_ext = 7;\n"),
          "external-linkage object declared in its own unit");
    cc_reset_tu(cc);
    check(parse_ok(cc, "m13a_static.c",
                   "static int link_ext = 9;\n"
                   "int link_probe(void) { return link_ext; }\n"),
          "a static object may reuse an earlier unit's external name");
    check(count_globals(cc, "link_ext", SYM_VAR, &link_new, &link_ext) == 2 &&
              link_new->is_static && !link_ext->is_static && !link_ext->tu_hidden,
          "static and external objects with one name stay independent");

    /* Code generation still emits both units' statics, at distinct
     * locations, because CgSymLoc is keyed by Sym pointer. */
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0,
          "multi-TU code generation succeeds");
    {
        CgSymLoc *l_a = cg_find_sym(&out, h_a);
        CgSymLoc *l_b = cg_find_sym(&out, h_b);
        CgSymLoc *d_new = cg_find_sym(&out, c_a);   /* TU 2: counter = 2 */
        CgSymLoc *d_old = cg_find_sym(&out, c_b);   /* TU 1: counter = 1 */
        check(l_a && l_b && l_a->sec == CG_SEC_TEXT && l_b->sec == CG_SEC_TEXT &&
                  l_a->off != l_b->off,
              "same-named static functions get distinct .text locations");
        check(d_new && d_old && d_new->sec == CG_SEC_DATA &&
                  d_old->sec == CG_SEC_DATA && d_new->off != d_old->off,
              "same-named static objects get distinct .data locations");
        check(d_new && d_old && d_new->off + 4 <= out.data.len &&
                  d_old->off + 4 <= out.data.len &&
                  memcmp(out.data.data + d_new->off, "\x02\x00\x00\x00", 4) == 0 &&
                  memcmp(out.data.data + d_old->off, "\x01\x00\x00\x00", 4) == 0,
              "each unit's static object keeps its own initializer");
        check(cg_find_sym(&out, shared) != NULL && shared->has_init &&
                  memcmp(out.data.data + cg_find_sym(&out, shared)->off,
                         "\x05\x00\x00\x00", 4) == 0,
              "merged external object is emitted once with TU 2's value");
    }
    cg_output_free(&out);
    cc_free(cc);
}

static void test_error_diagnostics(void)
{
    CcState *cc = make_cc();
    int before;
    printf("[test] error diagnostics and recovery\n");
    before = cc_error_count(cc);
    (void)cc_parse_text(cc, "err1.c", "int f( { return 0; }\n");
    check(cc_error_count(cc) > before, "syntax error is reported");
    check(strstr(g_diag, "err1.c:1:") != NULL, "error includes file:line");
    check(strstr(g_diag, "error:") != NULL, "error includes 'error:' prefix");
    cc_free(cc);
    cc = make_cc();
    (void)cc_parse_text(cc, "err2.c",
                        "int x = nope;\n"
                        "struct S { int a; } s;\n"
                        "int f(void) { return s.b; }\n");
    check(cc_error_count(cc) >= 2, "undefined identifier/member detected");
    check(strstr(g_diag, "err2.c:1:") != NULL &&
              strstr(g_diag, "nope") != NULL,
          "undefined identifier position");
    check(strstr(g_diag, "err2.c:3:") != NULL && strstr(g_diag, "b") != NULL,
          "unknown member position");
    cc_free(cc);
    cc = make_cc();
    (void)cc_parse_text(cc, "comments.c",
                        "/* first\n"
                        "   second */\n"
                        "int ok;\n"
                        "int bad = ;\n");
    check(cc_error_count(cc) > 0, "comment test still reports error");
    check(strstr(g_diag, "comments.c:4:") != NULL,
          "line numbers survive multi-line comments");
    cc_free(cc);
}
static void test_strings_and_declarators(void)
{
    CcState *cc = make_cc();
    const char *src =
        "char *s = \"ab\" \"cd\";\n"
        "char joined[] = \"x\" \"y\";\n"
        "int (*table[3])(int);\n"
        "int (*(*fp2)(void))(int);\n"
        "typedef struct Node { int value; struct Node *next; } Node;\n"
        "Node *head;\n"
        "int arr2[2][2] = { 1, 2, 3, 4 };\n";
    Sym *s;
    Sym *joined;
    Sym *head;
    Sym *arr2;
    Sym *fp2;
    printf("[test] string concatenation and complex declarators\n");
    check(parse_ok(cc, "decl.c", src), "declarator source parses");
    s = cc_find_global(cc, "s");
    joined = cc_find_global(cc, "joined");
    head = cc_find_global(cc, "head");
    arr2 = cc_find_global(cc, "arr2");
    fp2 = cc_find_global(cc, "fp2");
    check(s && s->init && s->init->expr && s->init->expr->kind == ND_STR &&
              s->init->expr->strlit &&
              strcmp(s->init->expr->strlit->data, "abcd") == 0,
          "adjacent string literals concatenate");
    check(joined && joined->type && joined->type->array_len == 3 &&
              strcmp(joined->str_init->data, "xy") == 0,
          "char[] adjacent string initializer");
    check(fp2 && fp2->type && fp2->type->kind == TY_PTR &&
              fp2->type->base->kind == TY_FUNC,
          "pointer to function returning function pointer");
    check(head && head->type && head->type->kind == TY_PTR &&
              head->type->base->kind == TY_STRUCT &&
              head->type->base->size == 8,
          "self-referential struct typedef");
    check(arr2 && arr2->init && init_children(arr2->init) == 2 &&
              arr2->init->children && init_children(arr2->init->children) == 2,
          "multi-dimensional flat initializer");
    cc_free(cc);
}
static void test_statements(void)
{
    CcState *cc = make_cc();
    const char *src =
        "int sw(int x) {\n"
        "    switch (x) {\n"
        "    case 0: return 1;\n"
        "    case 1: case 2: return 2;\n"
        "    default: return 3;\n"
        "    }\n"
        "}\n"
        "int loops(int n) {\n"
        "    int i;\n"
        "    int sum = 0;\n"
        "    for (int j = 0; j < n; j++) { if (j == 3) continue; sum += j; }\n"
        "    i = 0;\n"
        "    while (i < n) { i++; if (i > 10) break; }\n"
        "    do { sum--; } while (sum > 100);\n"
        "    goto done;\n"
        "done:\n"
        "    return sum + i;\n"
        "}\n"
        "int ops(int a, int b) {\n"
        "    int x = a + b * 2 - (a % 3) / 2;\n"
        "    x |= 1; x &= 7; x ^= 2; x <<= 1; x >>= 1;\n"
        "    x += (a > b) ? a : b;\n"
        "    x -= (int)(unsigned char)(a & 0xff);\n"
        "    return !x + (a && b) + (a || b) + ~x;\n"
        "}\n";
    Sym *sw;
    Sym *loops;
    Sym *ops;
    printf("[test] statements, loops, switch, goto\n");
    check(parse_ok(cc, "stmt.c", src), "statement source parses");
    sw = cc_find_global(cc, "sw");
    loops = cc_find_global(cc, "loops");
    ops = cc_find_global(cc, "ops");
    check(sw && sw->is_defined && sw->body, "switch function parsed");
    check(loops && loops->is_defined && loops->body,
          "loop/goto function parsed");
    check(ops && ops->is_defined && ops->body, "operator function parsed");
    cc_free(cc);
    cc = make_cc();
    (void)cc_parse_text(cc, "goto.c",
                        "int glob(void) { goto missing; return 0; }\n");
    check(strstr(g_diag, "missing") != NULL, "undefined goto label diagnosed");
    cc_free(cc);
}
static void test_macro_and_include_api(const char *dir)
{
    CcState *cc = make_cc();
    char path[1024];
    char src[2048];
    FILE *fp;
    Sym *x;
    Sym *v;
    printf("[test] -D macro API and disk include directory\n");
    snprintf(path, sizeof(path), "%s/fe_extra.h", dir);
    fp = fopen(path, "wb");
    if (fp) {
        fputs("#define EXTRA 40\n"
              "int extra_add(int a);\n",
              fp);
        fclose(fp);
    }
    check(cc_add_include_dir(cc, dir) == 0, "include directory added");
    check(cc_define_macro(cc, "FOO", "42") == 0, "command-line macro defined");
    snprintf(src, sizeof(src),
             "#include <fe_extra.h>\n"
             "int x = FOO + EXTRA;\n"
             "int v = sizeof(int) * 3;\n");
    check(parse_ok(cc, "api.c", src), "disk include and -D work");
    x = cc_find_global(cc, "x");
    v = cc_find_global(cc, "v");
    {
        int64_t val = 0;
        int uns = 0;
        int good = 0;
        if (x && x->init && x->init->expr)
            good = cc_eval_const(cc, x->init->expr, &val, &uns);
        check(good && val == 82, "FOO + EXTRA == 82");
        val = 0;
        good = 0;
        if (v && v->init && v->init->expr)
            good = cc_eval_const(cc, v->init->expr, &val, &uns);
        check(good && val == 12, "sizeof(int) * 3 == 12");
    }
    cc_free(cc);
}
static void test_literals(void)
{
    CcState *cc = make_cc();
    const char *src = "int v_nl = '\\n';\n"
                      "int v_cr = '\\r';\n"
                      "int v_tab = '\\t';\n"
                      "int v_nul = '\\0';\n"
                      "int v_bs = '\\\\';\n"
                      "int v_sq = '\\'';\n"
                      "int v_dq = '\\\"';\n"
                      "int v_hex = '\\x41';\n"
                      "int v_oct = '\\101';\n"
                      "int n_dec = 123;\n"
                      "int n_hex = 0x1f;\n"
                      "int n_oct = 017;\n"
                      "unsigned int n_big = 0xffffffffu;\n"
                      "char *esc = \"a\\tb\\x43\\104\\n\";\n";
    Sym *v;
    StrLit *s;
    int64_t val;
    int good;
    printf("[test] literals and escape sequences\n");
    check(parse_ok(cc, "lit.c", src), "literal source parses");
    v = cc_find_global(cc, "v_nl");
    val = eval_init(cc, v, &good);
    check(good && val == '\n', "char '\\n' escape");
    v = cc_find_global(cc, "v_cr");
    val = eval_init(cc, v, &good);
    check(good && val == '\r', "char '\\r' escape");
    v = cc_find_global(cc, "v_tab");
    val = eval_init(cc, v, &good);
    check(good && val == '\t', "char '\\t' escape");
    v = cc_find_global(cc, "v_nul");
    val = eval_init(cc, v, &good);
    check(good && val == 0, "char '\\0' escape");
    v = cc_find_global(cc, "v_bs");
    val = eval_init(cc, v, &good);
    check(good && val == '\\', "char backslash escape");
    v = cc_find_global(cc, "v_sq");
    val = eval_init(cc, v, &good);
    check(good && val == '\'', "char single quote escape");
    v = cc_find_global(cc, "v_dq");
    val = eval_init(cc, v, &good);
    check(good && val == '"', "char double quote escape");
    v = cc_find_global(cc, "v_hex");
    val = eval_init(cc, v, &good);
    check(good && val == 0x41, "char hex escape");
    v = cc_find_global(cc, "v_oct");
    val = eval_init(cc, v, &good);
    check(good && val == 0101, "char octal escape");
    v = cc_find_global(cc, "n_dec");
    val = eval_init(cc, v, &good);
    check(good && val == 123, "decimal literal");
    v = cc_find_global(cc, "n_hex");
    val = eval_init(cc, v, &good);
    check(good && val == 31, "hexadecimal literal");
    v = cc_find_global(cc, "n_oct");
    val = eval_init(cc, v, &good);
    check(good && val == 15, "octal literal");
    v = cc_find_global(cc, "n_big");
    val = eval_init(cc, v, &good);
    check(good && v->init->expr->is_unsigned &&
              (unsigned long)val == 0xffffffffUL,
          "unsigned literal");
    s = cc->strlits;
    check(s != NULL && s->len == 7 && s->data[0] == 'a' &&
              s->data[1] == '\t' && s->data[2] == 'b' && s->data[3] == 'C' &&
              s->data[4] == 'D' && s->data[5] == '\n' && s->data[6] == '\0',
          "string escapes decode correctly");
    cc_free(cc);
}
static void test_long_long_frontend(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stdint.h>\n"
        "#include <limits.h>\n"
        "#include <stddef.h>\n"
        "typedef unsigned long long u64;\n"
        "struct LL { char c; long long x; };\n"
        "long long g_hex = 0x123456789ABCDEF0ULL;\n"
        "long long g_min = INT64_MIN;\n"
        "unsigned long long g_max = UINT64_MAX;\n"
        "long long g_llmax = LLONG_MAX;\n"
        "unsigned long long g_u64c = UINT64_C(18446744073709551615);\n"
        "long long g_c64 = INT64_C(9223372036854775807);\n"
        "int g_min_neg = INT64_MIN < 0;\n"
        "int g_add_ok = (int)(0x123456789ABCDEF0ULL + 0x1111111111111111ULL\n"
        "                     == 0x23456789ABCDF001ULL);\n"
        "long long g_div = 1000000000000LL / 7LL;\n"
        "unsigned long long g_shr = 0x8000000000000000ULL >> 4;\n"
        "long long g_neg = -(0x7fffffffffffffffLL);\n"
        "int g_mul_ok = (int)((1000000LL * 1000000LL) / 1000000LL == "
        "1000000LL);\n"
        "int g_wrap_ok = (int)((0xffffffffffffffffULL + 1ULL) == 0);\n"
        "int g_cmp_ok = (0x8000000000000000ULL > 0x7fffffffffffffffLL);\n"
        "int g_shl64_ok = (int)((1LL << 40) == 1099511627776LL);\n"
        "long long g_llint = 1;\n"
        "signed long long g_sll = 2;\n"
        "unsigned long long int g_ullint = 3;\n"
        "int64_t g_i64 = -1;\n"
        "uint64_t g_u64 = 1;\n"
        "u64 g_typedef = 4;\n"
        "int g_sz_ll = sizeof(long long);\n"
        "int g_sz_ull = sizeof(unsigned long long);\n"
        "int g_align_ll = _Alignof(long long);\n"
        "int g_struct_size = sizeof(struct LL);\n"
        "int g_struct_off = offsetof(struct LL, x);\n"
        "int g_sz_lit_ll = sizeof(0x123456789ABCDEF0ULL);\n"
        "int g_sz_dec_promote = sizeof(2147483648);\n"
        "int g_sz_hex_u32 = sizeof(0xffffffff);\n"
        "int g_sz_hex_64 = sizeof(0x100000000);\n"
        "int g_sz_llmax = sizeof(LLONG_MAX);\n"
        "#if (0x100000000ULL >> 32) == 1\n"
        "int if_u64_shift;\n"
        "#else\n"
        "int if_bad_shift;\n"
        "#endif\n"
        "#if (1LL << 40) == 1099511627776LL\n"
        "int if_ll_shift;\n"
        "#endif\n"
        "#if UINT64_MAX > 0xffffffffULL\n"
        "int if_u64_max;\n"
        "#endif\n"
        "#if defined(INT64_MAX) && INT64_MAX == 0x7fffffffffffffffLL\n"
        "int if_int64_max;\n"
        "#endif\n"
        "#if (0x8000000000000000ULL >> 63) == 1\n"
        "int if_logical_shift;\n"
        "#endif\n"
        "#if ((-9223372036854775807LL - 1LL) >> 63) == -1\n"
        "int if_arith_shift;\n"
        "#endif\n"
        "long long a1 = 1;\n"
        "unsigned int b1 = 1;\n"
        "unsigned long ul1 = 1;\n"
        "unsigned long long c1 = 1;\n"
        "long long conv_si = a1 + b1;\n"
        "long long conv_ul = a1 + ul1;\n"
        "unsigned long long conv_ull = c1 + b1;\n"
        "unsigned long long conv_mix = a1 + c1;\n"
        "long long fn(long long a, int b, long long c) {\n"
        "    char ch;\n"
        "    long long x;\n"
        "    int y;\n"
        "    return a + c + b + x + ch + y;\n"
        "}\n"
        "long long linit(void) {\n"
        "    long long z = 0x123456789ABCDEF0ULL;\n"
        "    return z;\n"
        "}\n";
    Sym *s;
    Sym *fn;
    Sym *a;
    Sym *b;
    Sym *c;
    Sym *ch_local;
    Sym *x;
    Sym *y;
    Sym *linit;
    Sym *z;
    int64_t v;
    int uns;
    int good;
    printf("[test] 64-bit long long frontend (M6b)\n");
    check(parse_ok(cc, "llong.c", src), "64-bit source parses");
    check(cc_error_count(cc) == 0, "no 64-bit diagnostics");
    v = eval_init(cc, cc_find_global(cc, "g_sz_ll"), &good);
    check(good && v == 8, "sizeof(long long) == 8");
    v = eval_init(cc, cc_find_global(cc, "g_sz_ull"), &good);
    check(good && v == 8, "sizeof(unsigned long long) == 8");
    v = eval_init(cc, cc_find_global(cc, "g_align_ll"), &good);
    check(good && v == 4, "alignof(long long) == 4 (i386 SysV)");
    v = eval_init(cc, cc_find_global(cc, "g_struct_size"), &good);
    check(good && v == 12, "struct { char; long long; } is 12 bytes");
    v = eval_init(cc, cc_find_global(cc, "g_struct_off"), &good);
    check(good && v == 4, "long long member at offset 4 after char");
    v = eval_init(cc, cc_find_global(cc, "g_hex"), &good);
    check(good && (uint64_t)v == 0x123456789ABCDEF0ULL,
          "0x123456789ABCDEF0ULL preserves all 64 bits");
    v = eval_init(cc, cc_find_global(cc, "g_min"), &good);
    check(good && v == INT64_MIN, "INT64_MIN is a true 64-bit value");
    v = eval_init(cc, cc_find_global(cc, "g_max"), &good);
    check(good && (uint64_t)v == UINT64_MAX,
          "UINT64_MAX is a true 64-bit value");
    v = eval_init(cc, cc_find_global(cc, "g_llmax"), &good);
    check(good && v == INT64_MAX, "LLONG_MAX is a true 64-bit value");
    v = eval_init(cc, cc_find_global(cc, "g_u64c"), &good);
    check(good && (uint64_t)v == UINT64_MAX, "UINT64_C expands to ULL");
    v = eval_init(cc, cc_find_global(cc, "g_c64"), &good);
    check(good && v == INT64_MAX, "INT64_C expands to LL");
    v = eval_init(cc, cc_find_global(cc, "g_min_neg"), &good);
    check(good && v == 1, "INT64_MIN compares as negative");
    v = eval_init(cc, cc_find_global(cc, "g_add_ok"), &good);
    check(good && v == 1, "64-bit addition folds without truncation");
    v = eval_init(cc, cc_find_global(cc, "g_div"), &good);
    check(good && v == 142857142857LL, "64-bit signed division");
    v = eval_init(cc, cc_find_global(cc, "g_shr"), &good);
    check(good && (uint64_t)v == 0x0800000000000000ULL,
          "64-bit logical right shift");
    v = eval_init(cc, cc_find_global(cc, "g_neg"), &good);
    check(good && v == -9223372036854775807LL, "64-bit unary minus");
    v = eval_init(cc, cc_find_global(cc, "g_mul_ok"), &good);
    check(good && v == 1, "64-bit multiplication");
    v = eval_init(cc, cc_find_global(cc, "g_wrap_ok"), &good);
    check(good && v == 1, "unsigned 64-bit wraparound");
    v = eval_init(cc, cc_find_global(cc, "g_cmp_ok"), &good);
    check(good && v == 1, "64-bit signed/unsigned comparison");
    v = eval_init(cc, cc_find_global(cc, "g_shl64_ok"), &good);
    check(good && v == 1, "1LL << 40 constant folding");
    s = cc_find_global(cc, "g_llint");
    check(s && s->type && s->type->kind == TY_LLONG && !s->type->is_unsigned &&
              s->type->size == 8,
          "'long long int' -> TY_LLONG");
    s = cc_find_global(cc, "g_sll");
    check(s && s->type && s->type->kind == TY_LLONG && !s->type->is_unsigned,
          "'signed long long' -> TY_LLONG");
    s = cc_find_global(cc, "g_ullint");
    check(s && s->type && s->type->kind == TY_LLONG && s->type->is_unsigned &&
              s->type->size == 8,
          "'unsigned long long int' -> TY_LLONG unsigned");
    s = cc_find_global(cc, "g_i64");
    check(s && s->type && s->type->kind == TY_LLONG && !s->type->is_unsigned &&
              s->type->size == 8,
          "int64_t is signed 64-bit long long");
    s = cc_find_global(cc, "g_u64");
    check(s && s->type && s->type->kind == TY_LLONG && s->type->is_unsigned &&
              s->type->size == 8,
          "uint64_t is unsigned 64-bit long long");
    s = cc_find_global(cc, "g_typedef");
    check(s && s->type && s->type->kind == TY_LLONG && s->type->is_unsigned,
          "typedef unsigned long long u64");
    v = eval_init(cc, cc_find_global(cc, "g_sz_lit_ll"), &good);
    check(good && v == 8, "64-bit literal has size 8");
    v = eval_init(cc, cc_find_global(cc, "g_sz_dec_promote"), &good);
    check(good && v == 8, "decimal literal > INT32_MAX promotes to long long");
    v = eval_init(cc, cc_find_global(cc, "g_sz_hex_u32"), &good);
    check(good && v == 4, "0xffffffff stays unsigned int (4 bytes)");
    v = eval_init(cc, cc_find_global(cc, "g_sz_hex_64"), &good);
    check(good && v == 8, "0x100000000 promotes to 64-bit");
    v = eval_init(cc, cc_find_global(cc, "g_sz_llmax"), &good);
    check(good && v == 8, "sizeof(LLONG_MAX) == 8");
    check(cc_find_global(cc, "if_u64_shift") != NULL &&
              cc_find_global(cc, "if_bad_shift") == NULL,
          "#if 64-bit left shift");
    check(cc_find_global(cc, "if_ll_shift") != NULL, "#if 1LL << 40");
    check(cc_find_global(cc, "if_u64_max") != NULL, "#if UINT64_MAX > 32-bit");
    check(cc_find_global(cc, "if_int64_max") != NULL, "#if INT64_MAX value");
    check(cc_find_global(cc, "if_logical_shift") != NULL,
          "#if unsigned 64-bit right shift is logical");
    check(cc_find_global(cc, "if_arith_shift") != NULL,
          "#if signed 64-bit right shift is arithmetic");
    s = cc_find_global(cc, "conv_si");
    check(s && s->init && s->init->expr && s->init->expr->type &&
              s->init->expr->type->kind == TY_LLONG &&
              !s->init->expr->type->is_unsigned,
          "unsigned int + long long -> signed long long");
    s = cc_find_global(cc, "conv_ul");
    check(s && s->init && s->init->expr && s->init->expr->type &&
              s->init->expr->type->kind == TY_LLONG &&
              !s->init->expr->type->is_unsigned,
          "unsigned long + long long -> signed long long (ILP32)");
    s = cc_find_global(cc, "conv_ull");
    check(s && s->init && s->init->expr && s->init->expr->type &&
              s->init->expr->type->kind == TY_LLONG &&
              s->init->expr->type->is_unsigned,
          "unsigned long long + unsigned int -> unsigned long long");
    s = cc_find_global(cc, "conv_mix");
    check(s && s->init && s->init->expr && s->init->expr->type &&
              s->init->expr->type->kind == TY_LLONG &&
              s->init->expr->type->is_unsigned,
          "long long + unsigned long long -> unsigned long long");
    fn = cc_find_global(cc, "fn");
    a = find_local(fn, "a");
    b = find_local(fn, "b");
    c = find_local(fn, "c");
    ch_local = find_local(fn, "ch");
    x = find_local(fn, "x");
    y = find_local(fn, "y");
    check(a && a->is_param && a->offset == 8 && a->type->size == 8,
          "long long parameter at EBP+8");
    check(b && b->is_param && b->offset == 16 && b->type->size == 4,
          "int parameter after 8-byte long long at EBP+16");
    check(c && c->is_param && c->offset == 20 && c->type->size == 8,
          "second long long parameter at EBP+20");
    check(ch_local && ch_local->offset == -1, "char local at EBP-1");
    check(x && x->offset == -12 && x->type->size == 8,
          "long long local occupies an aligned 8-byte slot");
    check(y && y->offset == -16 && y->type->size == 4,
          "int local follows the 8-byte long long slot");
    check(fn && fn->frame_size > 0 && (fn->frame_size % 16) == 0,
          "frame size stays 16-byte aligned");
    linit = cc_find_global(cc, "linit");
    z = find_local(linit, "z");
    v = 0;
    uns = 0;
    good = (z && z->init && z->init->kind == INIT_EXPR && z->init->expr)
               ? cc_eval_const(cc, z->init->expr, &v, &uns)
               : 0;
    check(z && z->type && z->type->size == 8, "64-bit local variable slot");
    check(good && (uint64_t)v == 0x123456789ABCDEF0ULL,
          "64-bit local initializer constant folds");
    cc_free(cc);
}
static void test_floating_point_frontend(void)
{
    CcState *cc = make_cc();
    const char *src = "#include <float.h>\n"
                      "#include <stddef.h>\n"
                      "#include <stdio.h>\n"
                      "struct FD { char c; double d; float f; };\n"
                      "float  g_f     = 3.14f;\n"
                      "double g_d     = 3.14;\n"
                      "double g_hex   = 0x1.8p+1;\n"
                      "double g_hex2  = 0X1.fp2;\n"
                      "double g_hex3  = 0x1p-4;\n"
                      "double g_half  = .5;\n"
                      "double g_dot   = 1.;\n"
                      "double g_e3    = 1e-3;\n"
                      "double g_e5    = 1e5;\n"
                      "float  g_25f   = 2.5f;\n"
                      "double g_e10   = 2.5E+10;\n"
                      "double g_pq    = 405403.5;\n"
                      "double g_pq2   = 4054035e-1;\n"
                      "double g_pq3   = 40.54035e4;\n"
                      "long double g_ld = 1.5L;\n"
                      "double g_ld2   = 2.5e-3l;\n"
                      "int g_sz_f     = sizeof(float);\n"
                      "int g_sz_d     = sizeof(double);\n"
                      "int g_sz_ld    = sizeof(long double);\n"
                      "int g_sz_lit_f = sizeof(1.5f);\n"
                      "int g_sz_lit_d = sizeof(1.5);\n"
                      "int g_align_d  = _Alignof(double);\n"
                      "int g_sz_struct = sizeof(struct FD);\n"
                      "int g_off_d    = offsetof(struct FD, d);\n"
                      "int g_off_f    = offsetof(struct FD, f);\n"
                      "double conv_ii = 1 + 2;\n"
                      "double conv_fi = 1.0f + 2;\n"
                      "double conv_fd = 1.0f + 2.0;\n"
                      "float  conv_ff = 1.0f + 2.0f;\n"
                      "double conv_ll = 1LL + 2.5;\n"
                      "int cmp_lt = 1.5 < 2;\n"
                      "int cmp_eq = 1.5 == 1.5;\n"
                      "int cmp_ne = 1.5 != 2.5;\n"
                      "int logic1 = 1.5 && 2.5;\n"
                      "int logic2 = !0.0;\n"
                      "int cond_i = 1 ? 1.5f : 2.5;\n"
                      "double fold1 = -(1.5 + 2.5) * 2.0;\n"
                      "double fold2 = (double)3 + (double)1 / 2.0;\n"
                      "float  fold3 = (float)1.25;\n"
                      "int    fold4 = (int)3.7;\n"
                      "int    fold5 = (int)-2.9;\n"
                      "int    fold6 = (int)(3.0 * 2.5);\n"
                      "int    fold7 = (int)1.5 + (int)2.5;\n"
                      "int    fold8 = (_Bool)0.5;\n"
                      "int    fold9 = (_Bool)0.0;\n"
                      "int    fold10 = (_Bool)7;\n"
                      "double g_flt_min = FLT_MIN;\n"
                      "double g_flt_max = FLT_MAX;\n"
                      "double g_dbl_min = DBL_MIN;\n"
                      "double g_dbl_max = DBL_MAX;\n"
                      "double g_ldbl_min = LDBL_MIN;\n"
                      "double g_ldbl_max = LDBL_MAX;\n"
                      "double g_flt_eps = FLT_EPSILON;\n"
                      "double g_dbl_eps = DBL_EPSILON;\n"
                      "double g_ldbl_eps = LDBL_EPSILON;\n"
                      "int g_flt_radix = FLT_RADIX;\n"
                      "int g_flt_mant = FLT_MANT_DIG;\n"
                      "int g_dbl_mant = DBL_MANT_DIG;\n"
                      "int g_ldbl_mant = LDBL_MANT_DIG;\n"
                      "int g_flt_dig = FLT_DIG;\n"
                      "int g_dbl_dig = DBL_DIG;\n"
                      "int g_ldbl_dig = LDBL_DIG;\n"
                      "int g_flt_minexp = FLT_MIN_EXP;\n"
                      "int g_flt_maxexp = FLT_MAX_EXP;\n"
                      "int g_dbl_minexp = DBL_MIN_EXP;\n"
                      "int g_dbl_maxexp = DBL_MAX_EXP;\n"
                      "void trace(const char *fmt, ...);\n"
                      "int old(double);\n"
                      "int use_var(float f, double d) {\n"
                      "    trace(\"%f\", f);\n"
                      "    float lf = f;\n"
                      "    double ld = d;\n"
                      "    return (int)(lf + ld);\n"
                      "}\n"
                      "int call_old(float f) { return old(f); }\n"
                      "float params(float a, double b, float c) { return a + "
                      "(float)b + c; }\n"
                      "int local_fp(void) {\n"
                      "    float f = 1.5f;\n"
                      "    double d = 2.5;\n"
                      "    float arr[2];\n"
                      "    arr[0] = f;\n"
                      "    arr[1] = (float)d;\n"
                      "    return (int)(arr[0] + arr[1]);\n"
                      "}\n"
                      "struct FD g_fd = { 'x', 1.5, 2.5f };\n"
                      "double g_arr[2] = { 1.5, 2 };\n";
    Sym *s;
    Sym *use_var;
    Sym *call_old;
    Sym *params;
    Sym *local_fp;
    Sym *g_fd;
    Node *st;
    Node *call;
    Node *arg;
    int64_t v;
    int good;
    double dv;
    printf("[test] floating-point frontend (M6d)\n");
    check(parse_ok(cc, "float.c", src), "floating-point source parses");
    check(cc_error_count(cc) == 0,
          "no floating-point diagnostics"); /* ---- sizes, alignment and
                                               aggregate layout ---- */
    v = eval_init(cc, cc_find_global(cc, "g_sz_f"), &good);
    check(good && v == 4, "sizeof(float) == 4");
    v = eval_init(cc, cc_find_global(cc, "g_sz_d"), &good);
    check(good && v == 8, "sizeof(double) == 8");
    v = eval_init(cc, cc_find_global(cc, "g_sz_ld"), &good);
    check(good && v == 8, "sizeof(long double) == 8 (x87 53-bit mode)");
    v = eval_init(cc, cc_find_global(cc, "g_sz_lit_f"), &good);
    check(good && v == 4, "sizeof(1.5f) == 4");
    v = eval_init(cc, cc_find_global(cc, "g_sz_lit_d"), &good);
    check(good && v == 8, "sizeof(1.5) == 8");
    v = eval_init(cc, cc_find_global(cc, "g_align_d"), &good);
    check(good && v == 4, "alignof(double) == 4 (i386 SysV ABI)");
    v = eval_init(cc, cc_find_global(cc, "g_sz_struct"), &good);
    check(good && v == 16, "struct { char; double; float; } is 16 bytes");
    v = eval_init(cc, cc_find_global(cc, "g_off_d"), &good);
    check(good && v == 4, "double member sits at offset 4 after char");
    v = eval_init(cc, cc_find_global(cc, "g_off_f"), &good);
    check(good && v == 12,
          "float member follows the 8-byte double at offset 12");
    s = cc_find_global(cc, "g_f");
    check(s && s->type && s->type->kind == TY_FLOAT && s->type->size == 4,
          "float global has TY_FLOAT type");
    s = cc_find_global(cc, "g_d");
    check(s && s->type && s->type->kind == TY_DOUBLE && s->type->size == 8,
          "double global has TY_DOUBLE type");
    check(global_expr_kind(cc_find_global(cc, "g_f")) == ND_FNUM,
          "3.14f lexes as an ND_FNUM");
    check(global_expr_type_kind(cc_find_global(cc, "g_f")) == TY_FLOAT,
          "'f' suffix selects float type");
    check(global_expr_type_kind(cc_find_global(cc, "g_d")) == TY_DOUBLE,
          "unsuffixed literal is double");
    check(cc_find_global(cc, "g_ld") &&
              cc_find_global(cc, "g_ld")->type->kind == TY_DOUBLE,
          "long double maps to TY_DOUBLE"); /* ---- literal conversion ---- */
    check(eval_fp(cc, cc_find_global(cc, "g_f"), &dv) &&
              fp_close(dv, 3.14f, 1e-6),
          "3.14f converts to float");
    check(eval_fp(cc, cc_find_global(cc, "g_d"), &dv) &&
              fp_close(dv, 3.14, 1e-15),
          "3.14 decimal literal");
    check(eval_fp(cc, cc_find_global(cc, "g_hex"), &dv) && dv == 3.0,
          "0x1.8p+1 == 3.0");
    check(eval_fp(cc, cc_find_global(cc, "g_hex2"), &dv) && dv == 7.75,
          "0X1.fp2 == 7.75");
    check(eval_fp(cc, cc_find_global(cc, "g_hex3"), &dv) && dv == 0.0625,
          "0x1p-4 == 0.0625");
    check(eval_fp(cc, cc_find_global(cc, "g_half"), &dv) && dv == 0.5,
          ".5 lexes as a floating literal");
    check(eval_fp(cc, cc_find_global(cc, "g_dot"), &dv) && dv == 1.0,
          "1. lexes as a floating literal");
    check(eval_fp(cc, cc_find_global(cc, "g_e3"), &dv) &&
              fp_close(dv, 1e-3, 1e-14),
          "1e-3 decimal exponent");
    check(eval_fp(cc, cc_find_global(cc, "g_e5"), &dv) && dv == 100000.0,
          "1e5 decimal exponent");
    check(eval_fp(cc, cc_find_global(cc, "g_25f"), &dv) && dv == 2.5,
          "2.5f float suffix");
    check(eval_fp(cc, cc_find_global(cc, "g_e10"), &dv) && dv == 2.5e10,
          "2.5E+10 decimal exponent");
    check(eval_fp(cc, cc_find_global(cc, "g_pq"), &dv) && dv == 405403.5,
          "405403.5 converts to the exact IEEE-754 double");
    check(eval_fp(cc, cc_find_global(cc, "g_pq2"), &dv) && dv == 405403.5,
          "4054035e-1 converts to the exact IEEE-754 double");
    check(eval_fp(cc, cc_find_global(cc, "g_pq3"), &dv) && dv == 405403.5,
          "40.54035e4 converts to the exact IEEE-754 double");
    check(eval_fp(cc, cc_find_global(cc, "g_ld"), &dv) && dv == 1.5,
          "1.5L long double suffix");
    check(eval_fp(cc, cc_find_global(cc, "g_ld2"), &dv) &&
              fp_close(dv, 2.5e-3, 1e-14),
          "2.5e-3l suffix and exponent"); /* ---- usual arithmetic conversions
                                             ---- */
    check(global_expr_type_kind(cc_find_global(cc, "conv_ii")) == TY_INT,
          "int + int stays int");
    check(global_expr_type_kind(cc_find_global(cc, "conv_fi")) == TY_FLOAT,
          "float + int -> float");
    check(global_expr_type_kind(cc_find_global(cc, "conv_fd")) == TY_DOUBLE,
          "float + double -> double");
    check(global_expr_type_kind(cc_find_global(cc, "conv_ff")) == TY_FLOAT,
          "float + float -> float");
    check(global_expr_type_kind(cc_find_global(cc, "conv_ll")) == TY_DOUBLE,
          "double dominates long long");
    check(global_expr_type_kind(cc_find_global(cc, "cmp_lt")) == TY_INT,
          "floating comparison yields int");
    check(global_expr_type_kind(cc_find_global(cc, "cond_i")) == TY_DOUBLE,
          "?: float/double yields double"); /* ---- constant folding ---- */
    check(eval_fp(cc, cc_find_global(cc, "fold1"), &dv) && dv == -8.0,
          "-(1.5 + 2.5) * 2.0 folds to -8.0");
    check(eval_fp(cc, cc_find_global(cc, "fold2"), &dv) && dv == 3.5,
          "(double)3 + (double)1 / 2.0 folds to 3.5");
    check(eval_fp(cc, cc_find_global(cc, "fold3"), &dv) && dv == 1.25,
          "(float)1.25 folds exactly");
    v = eval_init(cc, cc_find_global(cc, "fold4"), &good);
    check(good && v == 3, "(int)3.7 folds to 3");
    v = eval_init(cc, cc_find_global(cc, "fold5"), &good);
    check(good && v == -2, "(int)-2.9 truncates toward zero");
    v = eval_init(cc, cc_find_global(cc, "fold6"), &good);
    check(good && v == 7, "(int)(3.0 * 2.5) folds to 7");
    v = eval_init(cc, cc_find_global(cc, "fold7"), &good);
    check(good && v == 3, "(int)1.5 + (int)2.5 folds to 3");
    v = eval_init(cc, cc_find_global(cc, "fold8"), &good);
    check(good && v == 1, "(_Bool)0.5 folds to 1");
    v = eval_init(cc, cc_find_global(cc, "fold9"), &good);
    check(good && v == 0, "(_Bool)0.0 folds to 0");
    v = eval_init(cc, cc_find_global(cc, "fold10"), &good);
    check(good && v == 1, "(_Bool)7 folds to 1"); /* ---- <float.h> ---- */
    v = eval_init(cc, cc_find_global(cc, "g_flt_radix"), &good);
    check(good && v == 2, "FLT_RADIX == 2");
    v = eval_init(cc, cc_find_global(cc, "g_flt_mant"), &good);
    check(good && v == 24, "FLT_MANT_DIG == 24");
    v = eval_init(cc, cc_find_global(cc, "g_dbl_mant"), &good);
    check(good && v == 53, "DBL_MANT_DIG == 53");
    v = eval_init(cc, cc_find_global(cc, "g_ldbl_mant"), &good);
    check(good && v == 53, "LDBL_MANT_DIG == 53");
    v = eval_init(cc, cc_find_global(cc, "g_flt_dig"), &good);
    check(good && v == 6, "FLT_DIG == 6");
    v = eval_init(cc, cc_find_global(cc, "g_dbl_dig"), &good);
    check(good && v == 15, "DBL_DIG == 15");
    v = eval_init(cc, cc_find_global(cc, "g_ldbl_dig"), &good);
    check(good && v == 15, "LDBL_DIG == 15");
    v = eval_init(cc, cc_find_global(cc, "g_flt_minexp"), &good);
    check(good && v == -125, "FLT_MIN_EXP == -125");
    v = eval_init(cc, cc_find_global(cc, "g_flt_maxexp"), &good);
    check(good && v == 128, "FLT_MAX_EXP == 128");
    v = eval_init(cc, cc_find_global(cc, "g_dbl_minexp"), &good);
    check(good && v == -1021, "DBL_MIN_EXP == -1021");
    v = eval_init(cc, cc_find_global(cc, "g_dbl_maxexp"), &good);
    check(good && v == 1024, "DBL_MAX_EXP == 1024");
    check(eval_fp(cc, cc_find_global(cc, "g_flt_min"), &dv) &&
              fp_close(dv, 1.17549435e-38, 1e-6),
          "FLT_MIN value");
    check(eval_fp(cc, cc_find_global(cc, "g_flt_max"), &dv) &&
              fp_close(dv, 3.40282347e+38, 1e-6),
          "FLT_MAX value");
    check(eval_fp(cc, cc_find_global(cc, "g_dbl_min"), &dv) &&
              fp_close(dv, 2.2250738585072014e-308, 1e-12),
          "DBL_MIN value");
    check(eval_fp(cc, cc_find_global(cc, "g_dbl_max"), &dv) &&
              fp_close(dv, 1.7976931348623157e+308, 1e-12),
          "DBL_MAX value");
    check(eval_fp(cc, cc_find_global(cc, "g_ldbl_min"), &dv) &&
              fp_close(dv, 2.2250738585072014e-308, 1e-12),
          "LDBL_MIN value");
    check(eval_fp(cc, cc_find_global(cc, "g_ldbl_max"), &dv) &&
              fp_close(dv, 1.7976931348623157e+308, 1e-12),
          "LDBL_MAX value");
    check(eval_fp(cc, cc_find_global(cc, "g_flt_eps"), &dv) &&
              fp_close(dv, 1.19209290e-7f, 1e-6),
          "FLT_EPSILON value");
    check(eval_fp(cc, cc_find_global(cc, "g_dbl_eps"), &dv) &&
              fp_close(dv, 2.2204460492503131e-16, 1e-12),
          "DBL_EPSILON value");
    check(eval_fp(cc, cc_find_global(cc, "g_ldbl_eps"), &dv) &&
              fp_close(dv, 2.2204460492503131e-16, 1e-12),
          "LDBL_EPSILON value"); /* ---- variadic default argument promotion:
                                    float -> double ---- */
    use_var = cc_find_global(cc, "use_var");
    st = use_var && use_var->body ? use_var->body->body : NULL;
    call = (st && st->kind == ND_EXPR_STMT) ? st->lhs : NULL;
    arg = (call && call->kind == ND_CALL) ? call->args : NULL;
    check(call && call->kind == ND_CALL && arg && arg->next,
          "variadic call has two arguments");
    check(arg && arg->next && arg->next->kind == ND_CAST &&
              arg->next->cast_ty && arg->next->cast_ty->kind == TY_DOUBLE,
          "variadic float argument is implicitly cast to double");
    check(arg && arg->next && arg->next->lhs && arg->next->lhs->type &&
              arg->next->lhs->type->kind == TY_FLOAT,
          "the promoted argument was originally float");
    call_old = cc_find_global(cc, "call_old");
    st = call_old && call_old->body ? call_old->body->body : NULL;
    call = (st && st->kind == ND_RETURN) ? st->lhs : NULL;
    check(
        call && call->kind == ND_CALL && call->args &&
            cc_find_global(cc, "old") && cc_find_global(cc, "old")->type &&
            cc_find_global(cc, "old")->type->nparams == 1 &&
            cc_find_global(cc, "old")->type->params[0]->kind == TY_DOUBLE,
        "prototype declares double; codegen converts the float argument");
    /* ---- parameter
                                                               and local stack
                                                               slots ---- */
    params = cc_find_global(cc, "params");
    check(params && find_local(params, "a") &&
              find_local(params, "a")->offset == 8 &&
              find_local(params, "a")->type->kind == TY_FLOAT,
          "float parameter at EBP+8");
    check(params && find_local(params, "b") &&
              find_local(params, "b")->offset == 12 &&
              find_local(params, "b")->type->kind == TY_DOUBLE,
          "double parameter at EBP+12");
    check(params && find_local(params, "c") &&
              find_local(params, "c")->offset == 20,
          "float parameter after double at EBP+20");
    local_fp = cc_find_global(cc, "local_fp");
    check(local_fp && find_local(local_fp, "f") &&
              find_local(local_fp, "f")->offset == -4,
          "float local occupies 4 bytes");
    check(local_fp && find_local(local_fp, "d") &&
              find_local(local_fp, "d")->offset == -12,
          "double local occupies an aligned 8-byte slot");
    check(local_fp && find_local(local_fp, "arr") &&
              find_local(local_fp, "arr")->offset == -20,
          "float[2] local follows the double slot"); /* ---- struct/array
                                                        initializers ---- */
    g_fd = cc_find_global(cc, "g_fd");
    check(g_fd && g_fd->init && g_fd->init->kind == INIT_LIST &&
              init_children(g_fd->init) == 3,
          "struct with float/double initializer");
    s = cc_find_global(cc, "g_arr");
    check(s && s->type && s->type->kind == TY_ARRAY &&
              s->type->array_len == 2 && s->type->size == 16,
          "double[2] global array is 16 bytes");
    cc_free(
        cc); /* ---- diagnostics for invalid floating-point operations ---- */
    cc = make_cc();
    (void)cc_parse_text(
        cc, "fperr.c",
        "int arr[2];\n"
        "int a = 1.5 % 2;\n"
        "int b = 1.5 & 1;\n"
        "int c = 1.5 | 1;\n"
        "int d = 1.5 ^ 1;\n"
        "int e = ~1.5;\n"
        "int f = 1.5 << 1;\n"
        "int g = 1.5 >> 1;\n"
        "int h = arr[1.5];\n"
        "int sw(double d) {\n"
        "    switch (d) { case 1: return 1; }\n"
        "    return 0;\n"
        "}\n"
        "int cs(void) { switch (1) { case 1.5: return 1; } return 0; }\n");
    check(cc_error_count(cc) >= 9,
          "invalid float operators/index/switch/case diagnosed");
    check(strstr(g_diag, "fperr.c:2:") != NULL &&
              strstr(g_diag, "float") != NULL,
          "%%-on-float diagnostic names floating-point");
    cc_free(cc);
    cc = make_cc();
    (void)cc_parse_text(cc, "fpdecl.c",
                        "unsigned float uf;\n"
                        "short double sd;\n"
                        "long long double lld;\n");
    check(cc_error_count(cc) >= 3,
          "invalid float/double type combinations rejected");
    check(strstr(g_diag, "float") != NULL && strstr(g_diag, "double") != NULL,
          "type-specifier diagnostics mention float/double");
    cc_free(cc);
}
static void test_struct_value_semantics(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stddef.h>\n"
        "#include <stdarg.h>\n"
        "typedef struct Point { int x; int y; } Point;\n"
        "struct P3 { char a; char b; char c; };\n"
        "struct Mix { int i; long long q; double d; int arr[3]; char c; };\n"
        "union U { int i; char c[8]; };\n"
        "int g_sz_pt = sizeof(Point);\n"
        "int g_sz_p3 = sizeof(struct P3);\n"
        "int g_sz_mix = sizeof(struct Mix);\n"
        "int g_sz_u = sizeof(union U);\n"
        "int g_off_mix_q = offsetof(struct Mix, q);\n"
        "int g_off_mix_arr = offsetof(struct Mix, arr);\n"
        "Point make_pt(int x, int y) {\n"
        "    Point p;\n"
        "    p.x = x;\n"
        "    p.y = y;\n"
        "    return p;\n"
        "}\n"
        "Point add_pt(Point a, Point b) {\n"
        "    Point r;\n"
        "    r.x = a.x + b.x;\n"
        "    r.y = a.y + b.y;\n"
        "    return r;\n"
        "}\n"
        "Point bump_pt(Point p) {\n"
        "    p.x += 1;\n"
        "    return p;\n"
        "}\n"
        "int take_pt(Point p) { return p.x * 10 + p.y; }\n"
        "int take_p3(struct P3 p) { return p.a + p.b + p.c; }\n"
        "struct Mix make_mix(int i) {\n"
        "    struct Mix m;\n"
        "    m.i = i;\n"
        "    m.q = 7;\n"
        "    m.d = 1.5;\n"
        "    m.arr[0] = i;\n"
        "    m.arr[1] = 2;\n"
        "    m.arr[2] = 3;\n"
        "    m.c = 'z';\n"
        "    return m;\n"
        "}\n"
        "struct Mix bump_mix(struct Mix m) {\n"
        "    m.i += 1;\n"
        "    return m;\n"
        "}\n"
        "union U make_u(int v) {\n"
        "    union U u;\n"
        "    u.i = v;\n"
        "    return u;\n"
        "}\n"
        "int take_u(union U u) { return u.i; }\n"
        "Point (*g_fp)(Point, Point);\n"
        "Point call_fp(Point (*fn)(Point, Point), Point a, Point b) {\n"
        "    return fn(a, b);\n"
        "}\n"
        "Point va_first(int n, ...) {\n"
        "    va_list ap;\n"
        "    Point p;\n"
        "    va_start(ap, n);\n"
        "    p = va_arg(ap, Point);\n"
        "    va_end(ap);\n"
        "    return p;\n"
        "}\n"
        "int use_p3(void) {\n"
        "    struct P3 q;\n"
        "    q.a = 1;\n"
        "    q.b = 2;\n"
        "    q.c = 3;\n"
        "    return take_p3(q);\n"
        "}\n"
        "int use_chain(void) {\n"
        "    Point a;\n"
        "    Point b;\n"
        "    a = make_pt(1, 2);\n"
        "    b = make_pt(3, 4);\n"
        "    make_pt(9, 9);\n"
        "    return make_pt(7, 8).x + add_pt(a, b).y\n"
        "         + take_pt(make_pt(5, 6)) + take_pt(bump_pt(a));\n"
        "}\n";
    Sym *make_pt;
    Sym *add_pt;
    Sym *bump_pt;
    Sym *take_pt;
    Sym *take_p3;
    Sym *make_mix;
    Sym *make_u;
    Sym *take_u;
    Sym *g_fp;
    Sym *call_fp;
    Sym *va_first;
    Sym *use_chain;
    Sym *s;
    Node *calls[16];
    Node *m;
    Node *d;
    int ncalls = 0;
    int i;
    int j;
    int64_t v;
    int good;
    printf("[test] struct/union pass-by-value and return-by-value (M7a)\n");
    check(parse_ok(cc, "sval.c", src), "M7a source parses");
    check(cc_error_count(cc) == 0,
          "M7a source has no diagnostics"); /* ---- layout / sizeof ---- */
    v = eval_init(cc, cc_find_global(cc, "g_sz_pt"), &good);
    check(good && v == 8, "sizeof(Point) == 8");
    v = eval_init(cc, cc_find_global(cc, "g_sz_p3"), &good);
    check(good && v == 3,
          "sizeof(struct P3) == 3 (rounded to 4 on the stack)");
    v = eval_init(cc, cc_find_global(cc, "g_sz_mix"), &good);
    check(good && v == 36, "sizeof(struct Mix) == 36");
    v = eval_init(cc, cc_find_global(cc, "g_sz_u"), &good);
    check(good && v == 8, "sizeof(union U) == 8");
    v = eval_init(cc, cc_find_global(cc, "g_off_mix_q"), &good);
    check(good && v == 4, "Mix.q sits at offset 4");
    v = eval_init(cc, cc_find_global(cc, "g_off_mix_arr"), &good);
    check(good && v == 20,
          "Mix.arr sits at offset 20"); /* ---- hidden sret shifts every
                                           declared parameter by 4 ---- */
    make_pt = cc_find_global(cc, "make_pt");
    add_pt = cc_find_global(cc, "add_pt");
    bump_pt = cc_find_global(cc, "bump_pt");
    take_pt = cc_find_global(cc, "take_pt");
    take_p3 = cc_find_global(cc, "take_p3");
    make_mix = cc_find_global(cc, "make_mix");
    make_u = cc_find_global(cc, "make_u");
    take_u = cc_find_global(cc, "take_u");
    g_fp = cc_find_global(cc, "g_fp");
    call_fp = cc_find_global(cc, "call_fp");
    va_first = cc_find_global(cc, "va_first");
    use_chain = cc_find_global(cc, "use_chain");
    s = find_local(make_pt, "x");
    check(s && s->offset == 12, "make_pt x at [ebp+12] (sret at +8)");
    s = find_local(make_pt, "y");
    check(s && s->offset == 16, "make_pt y at [ebp+16]");
    s = find_local(add_pt, "a");
    check(s && s->offset == 12, "add_pt a at [ebp+12]");
    s = find_local(add_pt, "b");
    check(s && s->offset == 20, "add_pt b at [ebp+20] (8-byte value)");
    s = find_local(bump_pt, "p");
    check(s && s->offset == 12, "bump_pt p at [ebp+12]");
    s = find_local(take_pt, "p");
    check(s && s->offset == 8, "take_pt p at [ebp+8] (no sret)");
    s = find_local(take_p3, "p");
    check(s && s->offset == 8, "take_p3 p at [ebp+8]");
    s = find_local(make_mix, "i");
    check(s && s->offset == 12, "make_mix i at [ebp+12]");
    s = find_local(make_u, "v");
    check(s && s->offset == 12, "make_u v at [ebp+12]");
    s = find_local(take_u, "u");
    check(s && s->offset == 8, "take_u u at [ebp+8]");
    s = find_local(call_fp, "fn");
    check(s && s->offset == 12, "call_fp fn at [ebp+12] after hidden sret");
    s = find_local(call_fp, "a");
    check(s && s->offset == 16, "call_fp a at [ebp+16]");
    s = find_local(call_fp, "b");
    check(s && s->offset == 24, "call_fp b at [ebp+24]");
    s = find_local(va_first, "n");
    check(s && s->offset == 12,
          "variadic va_first n shifted to [ebp+12]"); /* ---- function pointer
                                                         types ---- */
    check(g_fp && g_fp->type && g_fp->type->kind == TY_PTR &&
              g_fp->type->base && g_fp->type->base->kind == TY_FUNC &&
              g_fp->type->base->base->kind == TY_STRUCT &&
              g_fp->type->base->nparams == 2 &&
              g_fp->type->base->params[0]->kind == TY_STRUCT,
          "Point (*)(Point, Point) type shape");
    check(
        call_fp && call_fp->type && call_fp->type->base &&
            call_fp->type->base->kind == TY_STRUCT &&
            call_fp->type->params[0]->kind == TY_PTR &&
            call_fp->type->params[0]->base->kind == TY_FUNC,
        "call_fp takes a struct-returning function pointer"); /* ---- call-site
                                                                 temporaries
                                                                 ---- */
    check(use_chain != NULL, "use_chain is defined");
    collect_aggregate_calls(use_chain->body, calls, &ncalls, 16);
    check(ncalls >= 6, "use_chain allocates a slot for every struct call");
    for (i = 0; i < ncalls; i++)
        check(calls[i]->sret_off < 0, "aggregate call has an EBP temp slot");
    for (i = 0; i < ncalls; i++) {
        for (j = i + 1; j < ncalls; j++)
            check(calls[i]->sret_off != calls[j]->sret_off,
                  "aggregate call slots are distinct");
    }
    m = find_member_of_call(use_chain->body);
    check(m && m->type && m->type->kind == TY_INT && m->lhs &&
              m->lhs->kind == ND_CALL && m->lhs->type &&
              m->lhs->type->kind == TY_STRUCT,
          "make_pt(...).x member access on a struct rvalue");
    d = find_discard_call(use_chain->body);
    check(
        d && d->type && d->type->kind == TY_STRUCT && d->sret_off < 0,
        "discarded struct-returning call still gets a temp slot"); /* ----
                                                                      return
                                                                      statements
                                                                      copy
                                                                      through
                                                                      the
                                                                      hidden
                                                                      pointer
                                                                      ---- */
    {
        Node *ret = ast_find(make_pt->body, ND_RETURN);
        check(ret && ret->lhs && ret->lhs->type &&
                  ret->lhs->type->kind == TY_STRUCT,
              "make_pt returns a struct expression");
        ret = ast_find(make_mix->body, ND_RETURN);
        check(ret && ret->lhs && ret->lhs->type &&
                  ret->lhs->type->kind == TY_STRUCT,
              "make_mix returns a large struct");
        ret = ast_find(make_u->body, ND_RETURN);
        check(ret && ret->lhs && ret->lhs->type &&
                  ret->lhs->type->kind == TY_UNION,
              "make_u returns a union");
        ret = ast_find(call_fp->body, ND_RETURN);
        check(ret && ret->lhs && ret->lhs->kind == ND_CALL && ret->lhs->type &&
                  ret->lhs->type->kind == TY_STRUCT && ret->lhs->sret_off < 0,
              "call_fp returns a struct-returning indirection call");
    }
    cc_free(cc);
}
static void test_c99_designated_and_compound(void)
{
    CcState *cc = make_cc();
    const char *src =
        "struct B { int y; int z; };\n"
        "struct A { struct B arr[3]; int tail; };\n"
        "struct Trip { int x; int y; int z; };\n"
        "struct E { int a; struct { int x; int y; } inner; };\n"
        "union U { int i; double d; };\n"
        "struct S { char name[8]; int vals[4]; long long q; double d; };\n"
        "struct Pt { int x; int y; };\n"
        "struct A ga = { .arr[2].y = 7 };\n"
        "struct A gac = { .arr[0].y = 1, 2 };\n"
        "struct E ge[3] = { [1].inner.x = 9 };\n"
        "struct Trip gt = { .y = 20, 30 };\n"
        "struct Trip gx = { .x = 1, .x = 2 };\n"
        "int garr[] = { [5] = 42 };\n"
        "int garr2[5] = { [2] = 10, 20 };\n"
        "int gover[] = { 1, 2, [0] = 99 };\n"
        "int gord[] = { [3] = 1, [1] = 2 };\n"
        "union U gu = { .d = 3.5 };\n"
        "struct S gs = { .name = \"ok\", .vals[1] = 5, .q = 7, .d = 2.5 };\n"
        "int gsz1 = sizeof((int[]){ 1, 2, 3 });\n"
        "int gsz2 = sizeof((int[]){ [4] = 9 });\n"
        "static struct Trip *gp = &(struct Trip){ .x = 7, .y = 8 };\n"
        "static int *ga2 = (int[]){ 4, 5, 6 };\n"
        "struct Pt add_pt(struct Pt a, struct Pt b) {\n"
        "  struct Pt r; r.x = a.x + b.x; r.y = a.y + b.y; return r;\n"
        "}\n"
        "struct Pt mk(void) { return (struct Pt){ .x = 11, .y = 12 }; }\n"
        "int f(void) {\n"
        "  struct Trip lt = { .y = 20, 30 };\n"
        "  int larr[5] = { [2] = 10, 20 };\n"
        "  int luns[] = { [5] = 42 };\n"
        "  int lov[] = { 1, 2, [0] = 99 };\n"
        "  struct S ls = { .name = \"hi\", .vals[3] = 7 };\n"
        "  struct Trip v = (struct Trip){ .y = 4, .x = 3 };\n"
        "  int c = (int[]){ 10, 20, 30 }[2];\n"
        "  int m = (struct Pt){ .x = 3, .y = 4 }.y;\n"
        "  struct Pt *p = &(struct Pt){ 5, 6 };\n"
        "  struct Pt s = add_pt((struct Pt){ 1, 2 },\n"
        "                       (struct Pt){ .y = 4, .x = 3 });\n"
        "  struct Pt r = mk();\n"
        "  p->x = 9;\n"
        "  return lt.y + larr[3] + luns[5] + lov[0] + v.x + c + p->x + s.x\n"
        "         + m + r.x;\n"
        "}\n";
    Sym *s;
    Sym *f;
    Sym *mk;
    InitItem *it;
    InitItem *sub;
    InitItem *leaf;
    Node *cl;
    Node *nodes[32];
    int nnodes;
    int64_t v;
    int good;
    int i;
    int found;
    double dv;
    printf("[test] C99 designated initializers and compound literals (M7b)\n");
    check(parse_ok(cc, "c99init.c", src), "M7b source parses");
    check(cc_error_count(cc) == 0,
          "M7b source has no diagnostics"); /* ---- chained designators:
                                               .arr[2].y = 7 ---- */
    s = cc_find_global(cc, "ga");
    check(s && s->init && init_children(s->init) == 1,
          "chained designator creates one root item");
    sub = init_find_child(s->init, 0);
    check(sub && sub->kind == INIT_LIST && sub->index == 0,
          ".arr path is a nested container");
    sub = init_find_child(sub, 2);
    leaf = init_find_child(sub, 0);
    v = init_int(cc, leaf, &good);
    check(good && v == 7 && leaf->offset == 16,
          ".arr[2].y = 7 lands at byte offset 16"); /* ---- positional
                                                       continuation after
                                                       .arr[0].y ---- */
    s = cc_find_global(cc, "gac");
    sub = init_find_child(s->init, 0);
    sub = init_find_child(sub, 0);
    check(sub && init_children(sub) == 2,
          ".arr[0].y = 1, 2 fills two subobjects");
    it = init_child_n(sub, 0);
    v = init_int(cc, it, &good);
    check(good && v == 1 && it->offset == 0, ".arr[0].y == 1");
    it = init_child_n(sub, 1);
    v = init_int(cc, it, &good);
    check(good && v == 2 && it->offset == 4,
          "positional 2 continues with .arr[0].z"); /* ---- chained [1].inner.x
                                                       ---- */
    s = cc_find_global(cc, "ge");
    sub = init_find_child(s->init, 1);
    sub = init_find_child(sub, 1);
    leaf = init_find_child(sub, 0);
    v = init_int(cc, leaf, &good);
    check(good && v == 9 && leaf->offset == 16,
          "[1].inner.x = 9 lands at byte offset 16"); /* ---- positional
                                                         continuation and
                                                         overrides ---- */
    s = cc_find_global(cc, "gt");
    check(s && init_children(s->init) == 2,
          "gt keeps the designator plus one continuation item");
    it = init_child_n(s->init, 0);
    v = init_int(cc, it, &good);
    check(good && v == 20 && it->index == 1 && it->offset == 4, "gt.y == 20");
    it = init_child_n(s->init, 1);
    v = init_int(cc, it, &good);
    check(good && v == 30 && it->index == 2 && it->offset == 8,
          "positional 30 continues with gt.z");
    s = cc_find_global(cc, "gx");
    check(s && init_children(s->init) == 2, "override keeps both items");
    it = init_child_n(s->init, 1);
    v = init_int(cc, it, &good);
    check(good && v == 2 && it->index == 0,
          "later .x = 2 overrides .x = 1"); /* ---- unsized array completion
                                               ---- */
    s = cc_find_global(cc, "garr");
    check(s && s->type && s->type->array_len == 6 && s->type->size == 24,
          "int garr[] = { [5] = 42 } completes to six elements");
    leaf = init_find_child(s->init, 5);
    v = init_int(cc, leaf, &good);
    check(good && v == 42 && leaf->offset == 20, "garr[5] sits at offset 20");
    s = cc_find_global(cc, "garr2");
    check(init_children(s->init) == 2, "[2] = 10, 20 emits two items");
    it = init_find_child(s->init, 2);
    v = init_int(cc, it, &good);
    check(good && v == 10 && it->offset == 8, "garr2[2] == 10");
    it = init_find_child(s->init, 3);
    v = init_int(cc, it, &good);
    check(good && v == 20 && it->offset == 12, "garr2[3] == 20");
    s = cc_find_global(cc, "gover");
    check(s && s->type && s->type->array_len == 2,
          "{ 1, 2, [0] = 99 } completes to the largest index plus one");
    check(init_children(s->init) == 3, "override keeps three items");
    it = init_child_n(s->init, 2);
    v = init_int(cc, it, &good);
    check(good && v == 99 && it->index == 0, "[0] = 99 overrides a[0]");
    s = cc_find_global(cc, "gord");
    check(s && s->type && s->type->array_len == 4 && s->type->size == 16,
          "{ [3] = 1, [1] = 2 } completes to four elements");
    s = cc_find_global(cc, "gu");
    it = init_find_child(s->init, 1);
    check(it && it->offset == 0 && init_fp_value(cc, it, &dv) &&
              fp_close(dv, 3.5, 1e-9),
          "union U gu = { .d = 3.5 }");
    s = cc_find_global(cc, "gs");
    it = init_find_child(s->init, 0);
    check(it && it->kind == INIT_STR && it->str &&
              strcmp(it->str->data, "ok") == 0 && it->offset == 0,
          "string member .name = \"ok\"");
    sub = init_find_child(s->init, 1);
    leaf = init_find_child(sub, 1);
    v = init_int(cc, leaf, &good);
    check(good && v == 5 && leaf->offset == 12, ".vals[1] = 5 at offset 12");
    leaf = init_find_child(s->init, 2);
    v = init_int(cc, leaf, &good);
    check(good && v == 7 && leaf->offset == 24,
          "long long field .q lands at offset 24");
    leaf = init_find_child(s->init, 3);
    check(init_fp_value(cc, leaf, &dv) && fp_close(dv, 2.5, 1e-9) &&
              leaf->offset == 32,
          "double field .d lands at offset 32"); /* ---- compound literal
                                                    sizeof ---- */
    v = eval_init(cc, cc_find_global(cc, "gsz1"), &good);
    check(good && v == 12, "sizeof((int[]){1,2,3}) == 12");
    v = eval_init(cc, cc_find_global(cc, "gsz2"), &good);
    check(good && v == 20,
          "sizeof((int[]){[4] = 9}) == 20"); /* ---- file-scope compound
                                                literals ---- */
    s = cc_find_global(cc, "gp");
    cl = (s && s->init && s->init->kind == INIT_EXPR) ? s->init->expr : NULL;
    check(cl && cl->kind == ND_UN && cl->op == OP_ADDR && cl->lhs &&
              cl->lhs->kind == ND_COMPOUND,
          "global pointer to a compound literal");
    if (cl && cl->lhs && cl->lhs->kind == ND_COMPOUND) {
        Node *lit = cl->lhs;
        check(lit->sym && !lit->sym->is_local && lit->sym->is_defined,
              "file-scope compound literal becomes a static object");
        leaf = init_find_child(lit->sym->init, 0);
        v = init_int(cc, leaf, &good);
        check(good && v == 7 && leaf->offset == 0, "gp literal .x = 7");
        leaf = init_find_child(lit->sym->init, 1);
        v = init_int(cc, leaf, &good);
        check(good && v == 8 && leaf->offset == 4, "gp literal .y = 8");
    }
    s = cc_find_global(cc, "ga2");
    cl = (s && s->init && s->init->kind == INIT_EXPR) ? s->init->expr : NULL;
    check(cl && cl->kind == ND_COMPOUND && cl->sym && !cl->sym->is_local &&
              cl->type && cl->type->kind == TY_ARRAY &&
              cl->type->array_len == 3 && cl->type->size == 12,
          "file-scope (int[]){4,5,6} completes to 12 bytes"); /* ---- local
                                                                 designated
                                                                 initializers
                                                                 ---- */
    f = cc_find_global(cc, "f");
    check(f != NULL, "f is defined");
    s = find_local(f, "lt");
    check(s && s->init && init_children(s->init) == 2,
          "local .y designator plus continuation");
    it = init_child_n(s->init, 1);
    v = init_int(cc, it, &good);
    check(good && v == 30 && it->index == 2,
          "local positional continuation hits z");
    s = find_local(f, "larr");
    check(s && init_children(s->init) == 2,
          "local [2] = 10, 20 emits two items");
    it = init_find_child(s->init, 3);
    v = init_int(cc, it, &good);
    check(good && v == 20 && it->offset == 12, "local larr[3] == 20");
    s = find_local(f, "luns");
    check(s && s->type && s->type->array_len == 6 && s->type->size == 24,
          "local unsized [5] completes to six elements");
    s = find_local(f, "lov");
    check(s && init_children(s->init) == 3,
          "local override keeps three items");
    it = init_child_n(s->init, 2);
    v = init_int(cc, it, &good);
    check(good && v == 99 && it->index == 0, "local [0] = 99 overrides");
    s = find_local(f, "ls");
    it = s ? init_find_child(s->init, 0) : NULL;
    check(it && it->kind == INIT_STR && it->str &&
              strcmp(it->str->data, "hi") == 0,
          "local string member .name = \"hi\""); /* ---- local compound
                                                    literals ---- */
    s = find_local(f, "v");
    check(s && s->init && s->init->kind == INIT_EXPR && s->init->expr &&
              s->init->expr->kind == ND_COMPOUND && s->init->expr->sym &&
              s->init->expr->sym->is_local && s->init->expr->sym->offset < 0,
          "struct copy from a local compound literal");
    if (s && s->init && s->init->expr && s->init->expr->kind == ND_COMPOUND) {
        it = init_find_child(s->init->expr->init_items, 1);
        v = init_int(cc, it, &good);
        check(good && v == 4, "compound literal .y = 4");
        it = init_find_child(s->init->expr->init_items, 0);
        v = init_int(cc, it, &good);
        check(good && v == 3, "compound literal .x = 3");
    }
    nnodes = 0;
    collect_fn_nodes(f, ND_COMPOUND, nodes, &nnodes, 32);
    check(nnodes >= 5, "local compound literals produce anonymous objects");
    for (i = 0; i < nnodes; i++) {
        check(nodes[i]->sym && nodes[i]->sym->is_local &&
                  nodes[i]->sym->offset < 0,
              "compound literal is a mutable EBP-relative lvalue");
    }
    nnodes = 0;
    collect_fn_nodes(f, ND_INDEX, nodes, &nnodes, 32);
    found = 0;
    for (i = 0; i < nnodes; i++)
        if (nodes[i]->lhs && nodes[i]->lhs->kind == ND_COMPOUND)
            found = 1;
    check(found, "postfix subscript applies to an array compound literal");
    nnodes = 0;
    collect_fn_nodes(f, ND_MEMBER, nodes, &nnodes, 32);
    found = 0;
    for (i = 0; i < nnodes; i++)
        if (nodes[i]->lhs && nodes[i]->lhs->kind == ND_COMPOUND)
            found = 1;
    check(found, "member access applies to a struct compound literal");
    nnodes = 0;
    collect_fn_nodes(f, ND_UN, nodes, &nnodes, 32);
    found = 0;
    for (i = 0; i < nnodes; i++)
        if (nodes[i]->op == OP_ADDR && nodes[i]->lhs &&
            nodes[i]->lhs->kind == ND_COMPOUND)
            found = 1;
    check(found, "address-of a compound literal is allowed");
    mk = cc_find_global(cc, "mk");
    nnodes = 0;
    collect_nodes(mk ? mk->body : NULL, ND_COMPOUND, nodes, &nnodes, 32);
    check(nnodes == 1, "compound literal returned by value");
    if (nnodes == 1) {
        Node *ret = ast_find(mk->body, ND_RETURN);
        check(ret && ret->lhs == nodes[0], "return value is the literal");
    }
    cc_free(cc);
}
static void test_c99_designator_errors(void)
{
    CcState *cc;
    printf("[test] C99 designator diagnostics (M7b)\n");
    cc = make_cc();
    check(!parse_ok(cc, "badmember.c",
                    "struct S { int x; };\n"
                    "struct S s = { .nope = 1 };\n"),
          "unknown member designator is rejected");
    check(strstr(g_diag, "no member named") != NULL,
          "unknown member diagnostic mentions the member");
    cc_free(cc);
    cc = make_cc();
    check(!parse_ok(cc, "negindex.c", "int a[2] = { [-1] = 3 };\n"),
          "negative array designator is rejected");
    check(strstr(g_diag, "negative") != NULL, "negative index diagnostic");
    cc_free(cc);
    cc = make_cc();
    check(!parse_ok(cc, "fieldonarray.c", "int b[2] = { .field = 4 };\n"),
          "member designator on an array is rejected");
    check(strstr(g_diag, "non-struct") != NULL, "member-on-array diagnostic");
    cc_free(cc);
    cc = make_cc();
    check(!parse_ok(cc, "indexonstruct.c",
                    "struct S { int x; };\n"
                    "struct S s = { [0] = 1 };\n"),
          "array designator on a struct is rejected");
    check(strstr(g_diag, "non-array") != NULL, "array-on-struct diagnostic");
    cc_free(cc);
}
static Member *find_member(Type *ty, const char *name)
{
    Member *m;
    if (!ty)
        return NULL;
    for (m = ty->members; m; m = m->next) {
        if (m->name && strcmp(m->name, name) == 0)
            return m;
    }
    return NULL;
}

/* Milestone M7c: C99 bit-field layout, initializer plumbing and
 * diagnostics. */
static void test_c99_bitfields(void)
{
    CcState *cc = make_cc();
    const char *src =
        "struct BF {\n"
        "    unsigned a : 1;\n"
        "    unsigned b : 3;\n"
        "    unsigned c : 5;\n"
        "    unsigned d : 12;\n"
        "    unsigned e : 11;\n"
        "};\n"
        "struct SBF { int a : 1; int b : 3; int c : 5; };\n"
        "struct MixBF {\n"
        "    char x;\n"
        "    unsigned a : 4;\n"
        "    unsigned : 4;\n"
        "    unsigned b : 4;\n"
        "    int y;\n"
        "};\n"
        "struct ZeroBF { unsigned char a : 4; int : 0; unsigned int b : 4; };\n"
        "struct B64 { unsigned long long a : 40;"
        " unsigned long long b : 24; };\n"
        "struct SB64 { long long c : 40; unsigned long long pad : 24; };\n"
        "union UBF { unsigned all : 32; int s : 32; };\n"
        "struct Def { int a; unsigned : 0; int b; };\n"
        "struct BF gm = { 1, 3, 5, 0x123, 0x456 };\n"
        "struct BF gd = { .c = 9 };\n"
        "struct MixBF gmx = { 1, 5, 6 };\n"
        "struct ZeroBF gz = { 5, 9 };\n"
        "union UBF gu = { 7 };\n"
        "int f(void) {\n"
        "    struct BF s = { 1, 2, 3, 4, 5 };\n"
        "    struct BF d = { .b = 6, .d = 7 };\n"
        "    return s.c + d.b;\n"
        "}\n";
    Type *bf;
    Type *mix;
    Type *zero;
    Type *b64;
    Type *ubf;
    Type *def;
    Member *m;
    Sym *gm;
    Sym *gd;
    Sym *gmx;
    Sym *gz;
    Sym *gu;
    Sym *fn;
    Sym *s;
    InitItem *it;

    printf("[test] C99 bit-fields: layout, packing and initializers (M7c)\n");
    check(parse_ok(cc, "bitfield.c", src), "M7c source parses");
    check(cc_error_count(cc) == 0, "M7c source has no diagnostics");

    bf = cc_find_tag(cc, "BF");
    check(bf && bf->kind == TY_STRUCT && bf->size == 4 && bf->align == 4,
          "struct BF packs 32 bits into one 4-byte unit");
    check(bf && bf->n_members == 5, "struct BF has five members");
    m = find_member(bf, "a");
    check(m && m->is_bitfield && m->offset == 0 && m->bit_offset == 0 &&
              m->bit_width == 1 && m->bf_unit_size == 4,
          "BF.a at byte 0, bit 0, width 1, unit 4");
    m = find_member(bf, "b");
    check(m && m->offset == 0 && m->bit_offset == 1 && m->bit_width == 3,
          "BF.b packed at bit 1");
    m = find_member(bf, "c");
    check(m && m->offset == 0 && m->bit_offset == 4 && m->bit_width == 5,
          "BF.c packed at bit 4");
    m = find_member(bf, "d");
    check(m && m->offset == 0 && m->bit_offset == 9 && m->bit_width == 12,
          "BF.d packed at bit 9");
    m = find_member(bf, "e");
    check(m && m->offset == 0 && m->bit_offset == 21 && m->bit_width == 11,
          "BF.e packed at bit 21");

    mix = cc_find_tag(cc, "MixBF");
    check(mix && mix->size == 12 && mix->align == 4,
          "sizeof(struct MixBF) == 12");
    m = find_member(mix, "x");
    check(m && m->offset == 0 && !m->is_bitfield, "MixBF.x at byte 0");
    m = find_member(mix, "a");
    check(m && m->offset == 4 && m->bit_offset == 0 && m->bf_unit_size == 4,
          "MixBF.a starts an aligned unit after char");
    m = find_member(mix, "b");
    check(m && m->offset == 4 && m->bit_offset == 8,
          "MixBF.b skips the unnamed :4 padding");
    m = find_member(mix, "y");
    check(m && m->offset == 8, "MixBF.y follows the bit-field unit");

    zero = cc_find_tag(cc, "ZeroBF");
    check(zero && zero->size == 8, "zero-width bit-field forces 4-byte align");
    m = find_member(zero, "a");
    check(m && m->offset == 0 && m->bit_offset == 0 &&
              m->bf_unit_size == 1,
          "ZeroBF.a uses a 1-byte unit");
    m = find_member(zero, "b");
    check(m && m->offset == 4 && m->bit_offset == 0,
          "ZeroBF.b starts at byte 4 after `int : 0`");

    b64 = cc_find_tag(cc, "B64");
    check(b64 && b64->size == 8 && b64->align == 4,
          "sizeof(struct B64) == 8");
    m = find_member(b64, "a");
    check(m && m->is_bitfield && m->bit_offset == 0 && m->bit_width == 40 &&
              m->bf_unit_size == 8,
          "B64.a is a 40-bit field in an 8-byte unit");
    m = find_member(b64, "b");
    check(m && m->offset == 0 && m->bit_offset == 40 && m->bit_width == 24 &&
              m->bf_unit_size == 8,
          "B64.b occupies the remaining 24 bits of the unit");

    ubf = cc_find_tag(cc, "UBF");
    check(ubf && ubf->kind == TY_UNION && ubf->size == 4,
          "union UBF is 4 bytes");
    m = find_member(ubf, "all");
    check(m && m->offset == 0 && m->bit_offset == 0 && m->bit_width == 32,
          "union bit-field all at offset 0/bit 0");
    m = find_member(ubf, "s");
    check(m && m->offset == 0 && m->bit_offset == 0,
          "union bit-field s also at offset 0/bit 0");

    def = cc_find_tag(cc, "Def");
    m = find_member(def, "b");
    check(def && m && m->offset == 4,
          "`unsigned : 0` moves the next int to offset 4");

    gm = cc_find_global(cc, "gm");
    check(gm && gm->init && gm->init->kind == INIT_LIST &&
              init_children(gm->init) == 5,
          "global positional bit-field initializer has five items");
    it = gm ? init_child_n(gm->init, 2) : NULL;
    check(it && it->bf_member && it->bf_member->bit_width == 5 && it->offset == 0,
          "positional item 3 targets BF.c with its bit-field metadata");
    gd = cc_find_global(cc, "gd");
    it = gd ? init_child_n(gd->init, 0) : NULL;
    check(it && it->bf_member && it->bf_member->bit_offset == 4 &&
              it->index == 2,
          "designated .c attachment carries bit-field metadata");
    gmx = cc_find_global(cc, "gmx");
    check(gmx && init_children(gmx->init) == 3,
          "positional init skips the unnamed :4 bit-field");
    it = gmx ? init_child_n(gmx->init, 1) : NULL;
    check(it && it->index == 1 && it->bf_member &&
              it->bf_member->bit_offset == 0,
          "MixBF positional item 2 lands on a (index 1)");
    it = gmx ? init_child_n(gmx->init, 2) : NULL;
    check(it && it->index == 3 && it->bf_member &&
              it->bf_member->bit_offset == 8,
          "MixBF positional item 3 lands on b (index 3)");
    gz = cc_find_global(cc, "gz");
    check(gz && init_children(gz->init) == 2,
          "zero-width bit-field is skipped by positional init");
    it = gz ? init_child_n(gz->init, 1) : NULL;
    check(it && it->index == 2 && it->bf_member &&
              it->bf_member->offset == 4,
          "ZeroBF positional item 2 lands on b after the :0 boundary");
    gu = cc_find_global(cc, "gu");
    it = gu ? init_child_n(gu->init, 0) : NULL;
    check(it && it->bf_member && it->bf_member->name &&
              strcmp(it->bf_member->name, "all") == 0,
          "union positional init targets the first named bit-field");

    fn = cc_find_global(cc, "f");
    s = find_local(fn, "s");
    check(s && s->type && s->type->size == 4 && init_children(s->init) == 5,
          "local positional bit-field initializer has five items");
    it = s ? init_child_n(s->init, 4) : NULL;
    check(it && it->bf_member && it->bf_member->bit_offset == 21,
          "local positional item 5 targets BF.e metadata");
    s = find_local(fn, "d");
    it = s ? init_child_n(s->init, 0) : NULL;
    check(it && it->bf_member && it->bf_member->bit_offset == 1,
          "local designated initializer records the bit-field member");

    cc_free(cc);
}

static void test_c99_bitfield_errors(void)
{
    CcState *cc;

    printf("[test] C99 bit-field diagnostics (M7c)\n");
    cc = make_cc();
    check(!parse_ok(cc, "bfaddr.c",
                    "struct S { int a : 3; };\n"
                    "struct S s;\n"
                    "int f(void) { return (int)&s.a; }\n"),
          "address of a bit-field is rejected");
    check(strstr(g_diag, "address of a bit-field") != NULL,
          "address-of diagnostic names the bit-field");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "bfsize.c",
                    "struct S { int a : 3; };\n"
                    "struct S s;\n"
                    "int f(void) { return (int)sizeof(s.a); }\n"),
          "sizeof(bit-field) is rejected");
    check(strstr(g_diag, "sizeof to a bit-field") != NULL,
          "sizeof diagnostic names the bit-field");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "bfzero.c", "struct S { int a : 0; };\n"),
          "named zero-width bit-field is rejected");
    check(strstr(g_diag, "nonzero width") != NULL,
          "named zero-width diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "bfwide.c", "struct S { int a : 33; };\n"),
          "oversized bit-field is rejected");
    check(strstr(g_diag, "exceeds the width") != NULL,
          "oversized width diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "bffloat.c", "struct S { float a : 3; };\n"),
          "floating-point bit-field is rejected");
    check(strstr(g_diag, "non-integer type") != NULL,
          "non-integer bit-field diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "bfneg.c", "struct S { int a : -1; };\n"),
          "negative bit-field width is rejected");
    check(strstr(g_diag, "negative") != NULL,
          "negative width diagnostic");
    cc_free(cc);
}

/* ------------------------------------------------------------------ */
/* Milestone M7d: C99 VLAs, flexible array members, inline/restrict,   */
/* __func__                                                            */
/* ------------------------------------------------------------------ */

static void test_c99_vla_and_c99_keywords(void)
{
    CcState *cc = make_cc();
    const char *src =
        "static inline int addi(int a, int b) { return a + b; }\n"
        "inline int muli(int a, int b) { return a * b; }\n"
        "int rcopy(int *restrict dst, const int *restrict src, int n) {\n"
        "    int i;\n"
        "    for (i = 0; i < n; i++)\n"
        "        dst[i] = src[i];\n"
        "    return dst[0];\n"
        "}\n"
        "int ra(int a[restrict]) { return a[0]; }\n"
        "int rs(int a[static 4]) { return a[3]; }\n"
        "int rq(int a[const restrict 4]) { return a[1]; }\n"
        "int ru(int a[*]);\n"
        "int fname(void) { return (int)sizeof(__func__) + __func__[0]; }\n"
        "struct Packet { int len; char data[]; };\n"
        "struct Tail2 { char c[3]; short s[]; };\n"
        "struct Packet2 { int a; char b; int data[]; };\n"
        "int sum2d(int r, int c, int a[r][c]) {\n"
        "    return a[0][0] + a[r - 1][c - 1];\n"
        "}\n"
        "int use_vla(int r, int c) {\n"
        "    int m[r][c];\n"
        "    int (*row)[c] = m;\n"
        "    int n = r * c;\n"
        "    int a[n];\n"
        "    int i;\n"
        "    for (i = 0; i < n; i++)\n"
        "        a[i] = i;\n"
        "    m[0][0] = a[0];\n"
        "    row[0][1] = (int)sizeof(m) + (int)sizeof(m[0]) +\n"
        "                 (int)sizeof(*row);\n"
        "    return a[n - 1] + m[0][0];\n"
        "}\n";
    Sym *addi;
    Sym *muli;
    Sym *rcopy;
    Sym *ra;
    Sym *rs;
    Sym *rq;
    Sym *ru;
    Sym *fname;
    Sym *sum2d;
    Sym *use_vla;
    Sym *m;
    Sym *row;
    Sym *a;
    Type *packet;
    Type *tail2;
    Type *packet2;
    Member *mem;
    Node *strs[4];
    Node *szs[8];
    int nstr = 0;
    int nsz = 0;

    printf("[test] C99 VLAs, flexible arrays, inline/restrict/__func__ (M7d)\n");
    check(parse_ok(cc, "m7d.c", src), "M7d source parses");
    check(cc_error_count(cc) == 0, "M7d source has no diagnostics");

    addi = cc_find_global(cc, "addi");
    muli = cc_find_global(cc, "muli");
    check(addi && addi->is_inline && addi->is_static,
          "static inline function records both specifiers");
    check(muli && muli->is_inline, "plain inline function records inline");

    rcopy = cc_find_global(cc, "rcopy");
    check(rcopy && rcopy->type && rcopy->type->nparams == 3 &&
              rcopy->type->params[0]->kind == TY_PTR &&
              rcopy->type->params[0]->base->kind == TY_INT,
          "restrict pointer parameters stay plain pointers");

    ra = cc_find_global(cc, "ra");
    rs = cc_find_global(cc, "rs");
    rq = cc_find_global(cc, "rq");
    ru = cc_find_global(cc, "ru");
    check(ra && ra->type->params[0]->kind == TY_PTR &&
              ra->type->params[0]->base->kind == TY_INT,
          "int a[restrict] decays to int *");
    check(rs && rs->type->params[0]->kind == TY_PTR &&
              rs->type->params[0]->base->kind == TY_INT,
          "int a[static 4] decays to int *");
    check(rq && rq->type->params[0]->kind == TY_PTR &&
              rq->type->params[0]->base->kind == TY_INT,
          "int a[const restrict 4] decays to int *");
    check(ru && ru->type->params[0]->kind == TY_PTR &&
              ru->type->params[0]->base->kind == TY_INT,
          "int a[*] decays to int *");

    fname = cc_find_global(cc, "fname");
    collect_fn_nodes(fname, ND_STR, strs, &nstr, 4);
    check(fname && nstr == 1, "__func__ synthesizes one string literal");
    check(nstr == 1 && strs[0]->strlit &&
              strcmp(strs[0]->strlit->data, "fname") == 0 &&
              strs[0]->strlit->len == 6,
          "__func__ text is the enclosing function name");
    check(nstr == 1 && strs[0]->type && strs[0]->type->kind == TY_ARRAY &&
              strs[0]->type->size == 6,
          "sizeof(__func__) == strlen(name) + 1");

    packet = cc_find_tag(cc, "Packet");
    check(packet && packet->kind == TY_STRUCT && packet->size == 4 &&
              packet->align == 4,
          "flexible array member contributes 0 bytes to sizeof");
    mem = find_member(packet, "data");
    check(mem && mem->offset == 4 && mem->type->kind == TY_ARRAY &&
              mem->type->array_len < 0 && !mem->type->is_complete,
          "flexible array member sits at the aligned tail offset");

    tail2 = cc_find_tag(cc, "Tail2");
    mem = find_member(tail2, "s");
    check(tail2 && tail2->size == 4 && tail2->align == 2 && mem &&
              mem->offset == 4 && mem->type->base->kind == TY_SHORT,
          "short s[] aligns to 2 and adds its alignment to the struct");

    packet2 = cc_find_tag(cc, "Packet2");
    mem = find_member(packet2, "data");
    check(packet2 && packet2->size == 8 && packet2->align == 4 && mem &&
              mem->offset == 8,
          "flexible array member offset respects member alignment");

    sum2d = cc_find_global(cc, "sum2d");
    check(sum2d && sum2d->type && sum2d->type->nparams == 3,
          "sum2d(int r, int c, int a[r][c]) parses earlier parameters");
    check(sum2d && sum2d->type->params[2]->kind == TY_PTR &&
              sum2d->type->params[2]->base->is_vla &&
              sum2d->type->params[2]->base->vla_len != NULL,
          "VLA parameter decays to pointer-to-VLA");

    use_vla = cc_find_global(cc, "use_vla");
    m = find_local(use_vla, "m");
    row = find_local(use_vla, "row");
    a = find_local(use_vla, "a");
    check(m && m->type->is_vla && m->type->vla_len != NULL &&
              m->type->vla_size_off != 0 && m->type->vla_dim_off != 0,
          "int m[r][c] carries run-time dimension metadata");
    check(m && m->type->base && m->type->base->is_vla &&
              m->type->base->vla_len != NULL &&
              m->type->base->vla_size_off != 0,
          "multi-dimensional VLA tracks the inner dimension");
    check(row && row->type->kind == TY_PTR && row->type->base->is_vla,
          "int (*row)[c] is a pointer-to-VLA");
    check(a && a->type->is_vla && a->type->vla_size_off != 0,
          "int a[n] carries a run-time size slot");
    check(use_vla && use_vla->body && use_vla->body->has_vla &&
              use_vla->body->saved_esp_off != 0,
          "a block that declares a VLA records a stack-save slot");

    collect_fn_nodes(use_vla, ND_SIZEOF, szs, &nsz, 8);
    check(nsz == 3, "sizeof on a VLA, an element and *row are run-time nodes");
    check(nsz == 3 &&
              (szs[0]->cast_ty == NULL || szs[0]->cast_ty->is_vla) &&
              (szs[1]->cast_ty == NULL || szs[1]->cast_ty->is_vla) &&
              (szs[2]->cast_ty == NULL || szs[2]->cast_ty->is_vla),
          "every VLA sizeof node keeps the queried VLA type");
    check(nsz == 3 && szs[0]->type && szs[0]->type->kind == TY_INT,
          "VLA sizeof evaluates to an integer");

    cc_free(cc);
}

static void test_c99_vla_errors(void)
{
    CcState *cc;

    printf("[test] C99 VLA and flexible-array diagnostics (M7d)\n");

    cc = make_cc();
    check(!parse_ok(cc, "vlaglobal.c", "int n;\nint g[n];\n"),
          "file-scope VLA is rejected");
    check(strstr(g_diag, "file scope") != NULL,
          "file-scope VLA diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "vlastatic.c",
                    "void f(int n) { static int a[n]; }\n"),
          "static VLA is rejected");
    check(strstr(g_diag, "cannot be static") != NULL,
          "static VLA diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "vlainit.c",
                    "void f(int n) { int a[n] = { 1 }; }\n"),
          "initialized VLA is rejected");
    check(strstr(g_diag, "cannot be initialized") != NULL,
          "initialized VLA diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "vlamember.c",
                    "void f(int n) { struct S { int a[n]; }; }\n"),
          "VLA struct member is rejected");
    check(strstr(g_diag, "struct or union member") != NULL,
          "VLA member diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "famlast.c",
                    "struct S { int n; char d[]; int x; };\n"),
          "flexible array member not last is rejected");
    check(strstr(g_diag, "must be the last member") != NULL,
          "flexible-array last-member diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "famsole.c", "struct S { char d[]; };\n"),
          "sole flexible array member is rejected");
    check(strstr(g_diag, "preceding member") != NULL,
          "flexible-array preceding-member diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "famunion.c", "union U { int n; char d[]; };\n"),
          "flexible array member in a union is rejected");
    check(strstr(g_diag, "not allowed in a union") != NULL,
          "flexible-array union diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "funcglob.c", "int x = __func__[0];\n"),
          "__func__ outside a function is rejected");
    check(strstr(g_diag, "inside a function") != NULL,
          "__func__ scope diagnostic");
    cc_free(cc);
}

/* Milestone M8a: C11 anonymous struct/union members, _Static_assert,
 * _Noreturn and _Thread_local. */
static void test_c11_anonymous_members(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stddef.h>\n"
        "struct A {\n"
        "    int a;\n"
        "    struct { int x; int y; };\n"
        "    int b;\n"
        "};\n"
        "struct N {\n"
        "    char c;\n"
        "    struct { short s; union { int i; struct { char p; char q; }; }; };\n"
        "    int tail;\n"
        "};\n"
        "struct B {\n"
        "    int pre;\n"
        "    struct { unsigned lo : 4; unsigned hi : 4; };\n"
        "    int post;\n"
        "};\n"
        "union UB { int all; struct { unsigned lo : 4; unsigned hi : 8; }; };\n"
        "struct TagOnly { struct Inner { int t; }; int x; struct Inner in; };\n"
        "int o_x = (int)offsetof(struct A, x);\n"
        "int o_y = (int)offsetof(struct A, y);\n"
        "int o_p = (int)offsetof(struct N, p);\n"
        "int o_q = (int)offsetof(struct N, q);\n"
        "int o_i = (int)offsetof(struct N, i);\n"
        "int o_hi = (int)offsetof(struct B, hi);\n"
        "int o_ulo = (int)offsetof(union UB, lo);\n"
        "int o_uhi = (int)offsetof(union UB, hi);\n"
        "struct A ga = { 1, 2, 3, 4 };\n"
        "struct A gd = { .y = 20, .a = 1 };\n"
        "struct A gd2 = { .x = 5, .y = 6, 7 };\n"
        "struct N gn = { 1, { 2, { 3 } }, 4 };\n"
        "struct N gn2 = { .q = 9, .tail = 3 };\n"
        "struct B gb = { 1, 2, 3 };\n"
        "struct B gbd = { .hi = 9 };\n"
        "union UB gub = { .hi = 5 };\n"
        "static struct A *gp = &(struct A){ .y = 8, .b = 2 };\n"
        "int f(void) {\n"
        "    struct A s = { 1, 2, 3, 4 };\n"
        "    struct A d = { .y = 7, .a = 8 };\n"
        "    struct A e = { 1, { 2, 3 }, 4 };\n"
        "    struct B b = { 1, { .hi = 3 }, 4 };\n"
        "    struct N n = { .q = 2, .tail = 1 };\n"
        "    struct A *p = &s;\n"
        "    return p->x + p->y + d.y + b.hi + n.q + (int)sizeof(e);\n"
        "}\n";
    Type *a;
    Type *n;
    Type *b;
    Type *tag;
    Type *anon;
    Member *m;
    Sym *fn;
    Sym *s;
    InitItem *it;
    InitItem *sub;
    Node *members[64];
    int nmembers = 0;
    int i;
    int ok;

    printf("[test] C11 anonymous struct/union members (M8a)\n");
    check(parse_ok(cc, "m8a_anon.c", src), "M8a anonymous source parses");
    check(cc_error_count(cc) == 0, "M8a anonymous source has no diagnostics");

    a = cc_find_tag(cc, "A");
    check(a && a->kind == TY_STRUCT && a->size == 16 && a->align == 4 &&
              a->n_members == 3,
          "struct A has an anonymous member and size 16");
    m = find_member(a, "a");
    check(m && m->offset == 0, "A.a at offset 0");
    m = find_member(a, "x");
    check(m == NULL, "promoted A.x is not a direct member");
    anon = NULL;
    for (m = a ? a->members : NULL; m; m = m->next)
        if (!m->name)
            anon = m->type;
    check(anon && anon->kind == TY_STRUCT && anon->size == 8,
          "A contains an unnamed 8-byte struct member");
    check(anon && cc_type_member(anon, "x") && cc_type_member(a, "x") &&
              cc_type_member(a, "x")->kind == TY_INT,
          "cc_type_member resolves promoted A.x");
    m = find_member(a, "b");
    check(m && m->offset == 12, "A.b follows the anonymous member");

    n = cc_find_tag(cc, "N");
    check(n && n->size == 16 && n->align == 4,
          "nested anonymous struct/union gives sizeof(struct N) == 16");
    check(cc_type_member(n, "p") && cc_type_member(n, "q") &&
              cc_type_member(n, "i") && cc_type_member(n, "s"),
          "cc_type_member finds deeply promoted N members");

    b = cc_find_tag(cc, "B");
    check(b && b->size == 12, "struct B with anonymous bit-fields is 12 bytes");

    {
        Type *ub = cc_find_tag(cc, "UB");
        check(ub && ub->kind == TY_UNION && ub->size == 4,
              "union UB promotes bit-fields from an anonymous struct");
        check(cc_type_member(ub, "lo") && cc_type_member(ub, "hi"),
              "anonymous union bit-fields are visible through the union");
        ok = 0;
        s = cc_find_global(cc, "o_ulo");
        check(eval_init(cc, s, &ok) == 0 && ok, "offsetof(union UB, lo) == 0");
        ok = 0;
        s = cc_find_global(cc, "o_uhi");
        check(eval_init(cc, s, &ok) == 0 && ok, "offsetof(union UB, hi) == 0");
        s = cc_find_global(cc, "gub");
        it = s ? init_find_child(s->init, 1) : NULL;
        sub = it ? init_find_child(it, 1) : NULL;
        ok = 0;
        check(it && it->offset == 0 && sub && sub->offset == 0 &&
                  sub->bf_member && sub->bf_member->bit_offset == 4 &&
                  init_int(cc, sub, &ok) == 5 && ok,
              "designated .hi resolves inside the anonymous union member");
    }

    tag = cc_find_tag(cc, "TagOnly");
    check(tag && tag->size == 8 && tag->n_members == 2,
          "tag-only declaration inside a struct is not a member");
    check(find_member(tag, "x") && find_member(tag, "in") &&
              !find_member(tag, "t") && !cc_type_member(tag, "t"),
          "Inner tag members are not promoted");

    ok = 0;
    s = cc_find_global(cc, "o_x");
    check(eval_init(cc, s, &ok) == 4 && ok, "offsetof(A, x) == 4");
    ok = 0;
    s = cc_find_global(cc, "o_y");
    check(eval_init(cc, s, &ok) == 8 && ok, "offsetof(A, y) == 8");
    ok = 0;
    s = cc_find_global(cc, "o_p");
    check(eval_init(cc, s, &ok) == 8 && ok, "offsetof(N, p) == 8");
    ok = 0;
    s = cc_find_global(cc, "o_q");
    check(eval_init(cc, s, &ok) == 9 && ok, "offsetof(N, q) == 9");
    ok = 0;
    s = cc_find_global(cc, "o_i");
    check(eval_init(cc, s, &ok) == 8 && ok, "offsetof(N, i) == 8");
    ok = 0;
    s = cc_find_global(cc, "o_hi");
    check(eval_init(cc, s, &ok) == 4 && ok,
          "offsetof(B, hi) is the cumulative anonymous offset");

    s = cc_find_global(cc, "ga");
    check(s && init_children(s->init) == 3, "positional A initializer has 3 items");
    it = s ? init_find_child(s->init, 1) : NULL;
    check(it && it->kind == INIT_LIST && it->index == 1 && it->offset == 4 &&
              init_children(it) == 2,
          "flat initializer fills the anonymous struct in place");
    sub = it ? init_find_child(it, 1) : NULL;
    ok = 0;
    check(sub && sub->offset == 8 && init_int(cc, sub, &ok) == 3 && ok,
          "anonymous child keeps its cumulative base offset");

    s = cc_find_global(cc, "gd");
    it = s ? init_find_child(s->init, 1) : NULL;
    check(it && it->kind == INIT_LIST && it->offset == 4,
          "designated .y creates the anonymous container");
    sub = it ? init_find_child(it, 1) : NULL;
    ok = 0;
    check(sub && sub->offset == 8 && init_int(cc, sub, &ok) == 20 && ok,
          "designated .y resolves to cumulative offset 8");
    it = s ? init_find_child(s->init, 0) : NULL;
    ok = 0;
    check(it && it->offset == 0 && init_int(cc, it, &ok) == 1 && ok,
          "designated .a stays at offset 0");

    s = cc_find_global(cc, "gd2");
    it = s ? init_find_child(s->init, 2) : NULL;
    ok = 0;
    check(it && it->offset == 12 && init_int(cc, it, &ok) == 7 && ok,
          "positional cursor advances to A.b after a promoted .y");

    s = cc_find_global(cc, "gn");
    it = s ? init_find_child(s->init, 1) : NULL;
    sub = it ? init_find_child(it, 1) : NULL;
    check(it && sub && sub->kind == INIT_LIST && it->offset == 4 &&
              sub->offset == 8,
          "nested anonymous initializer keeps cumulative offsets");

    s = cc_find_global(cc, "gn2");
    it = s ? init_find_child(s->init, 1) : NULL;
    sub = it ? init_find_child(it, 1) : NULL;
    sub = sub ? init_find_child(sub, 1) : NULL;
    sub = sub ? init_find_child(sub, 1) : NULL;
    ok = 0;
    check(it && sub && sub->offset == 9 && init_int(cc, sub, &ok) == 9 && ok,
          "depth-3 designator .q resolves to offset 9");
    it = s ? init_find_child(s->init, 2) : NULL;
    ok = 0;
    check(it && it->offset == 12 && init_int(cc, it, &ok) == 3 && ok,
          "designated .tail resolves to offset 12");

    s = cc_find_global(cc, "gb");
    it = s ? init_find_child(s->init, 1) : NULL;
    sub = it ? init_find_child(it, 1) : NULL;
    check(it && it->offset == 4 && sub && sub->offset == 4 && sub->bf_member &&
              sub->bf_member->bit_offset == 4 && sub->bf_member->bit_width == 4 &&
              sub->bf_member->bf_unit_size == 4,
          "bit-field inside an anonymous struct keeps cumulative metadata");

    s = cc_find_global(cc, "gbd");
    it = s ? init_find_child(s->init, 1) : NULL;
    sub = it ? init_find_child(it, 1) : NULL;
    ok = 0;
    check(sub && sub->offset == 4 && sub->bf_member &&
              sub->bf_member->bit_offset == 4 &&
              init_int(cc, sub, &ok) == 9 && ok,
          "designated promoted bit-field initializes .hi");

    s = cc_find_global(cc, "gp");
    check(s && s->init && s->init->kind == INIT_EXPR,
          "file-scope compound literal with anonymous designators parses");

    fn = cc_find_global(cc, "f");
    check(fn && fn->is_defined, "member-access function parses");
    s = find_local(fn, "s");
    check(s && s->type && s->type->size == 16 && init_children(s->init) == 3,
          "local flat initializer fills the anonymous member");
    s = find_local(fn, "e");
    check(s && init_children(s->init) == 3, "explicitly braced local initializer");
    s = find_local(fn, "d");
    it = s ? init_find_child(s->init, 1) : NULL;
    sub = it ? init_find_child(it, 1) : NULL;
    ok = 0;
    check(sub && sub->offset == 8 && init_int(cc, sub, &ok) == 7 && ok,
          "local designated promoted member offset");
    s = find_local(fn, "b");
    it = s ? init_find_child(s->init, 1) : NULL;
    sub = it ? init_find_child(it, 1) : NULL;
    check(sub && sub->bf_member && sub->bf_member->bit_offset == 4,
          "local designated anonymous bit-field metadata");

    nmembers = 0;
    collect_fn_nodes(fn, ND_MEMBER, members, &nmembers, 64);
    m = NULL;
    for (i = 0; i < nmembers; i++) {
        if (members[i]->name && strcmp(members[i]->name, "x") == 0)
            m = members[i]->member;
    }
    check(m && m->offset == 4 && m->type && m->type->kind == TY_INT,
          "p->x resolves to a Member with cumulative offset 4");
    m = NULL;
    for (i = 0; i < nmembers; i++) {
        if (members[i]->name && strcmp(members[i]->name, "hi") == 0)
            m = members[i]->member;
    }
    check(m && m->offset == 4 && m->is_bitfield && m->bit_offset == 4 &&
              m->bit_width == 4 && m->bf_unit_size == 4,
          "b.hi resolves to a promoted bit-field Member");

    cc_free(cc);
}

static void test_c11_anonymous_member_errors(void)
{
    CcState *cc;

    printf("[test] C11 anonymous member diagnostics (M8a)\n");

    cc = make_cc();
    check(!parse_ok(cc, "dupdirect.c",
                    "struct S { int x; struct { int x; }; };\n"),
          "direct/promoted member collision is rejected");
    check(strstr(g_diag, "duplicate member name 'x'") != NULL,
          "duplicate promoted-member diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "dupanon.c",
                    "struct S { struct { int v; }; union { int v; }; };\n"),
          "two anonymous members with the same promoted name are rejected");
    check(strstr(g_diag, "duplicate member name 'v'") != NULL,
          "duplicate anonymous-member diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "dupdeep.c",
                    "struct S { struct { struct { int v; }; };"
                    " struct { int v; }; };\n"),
          "deeply promoted name collisions are rejected");
    check(strstr(g_diag, "duplicate member name 'v'") != NULL,
          "deep duplicate-member diagnostic");
    cc_free(cc);
}

static void test_c11_static_assert(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stddef.h>\n"
        "_Static_assert(sizeof(int) == 4, \"int width\");\n"
        "_Static_assert(1);\n"
        "struct SA {\n"
        "    int x;\n"
        "    _Static_assert(sizeof(int) == 4, \"member scope\");\n"
        "    union { int u; _Static_assert(1, \"nested\" \" concat\"); };\n"
        "};\n"
        "int f(void) {\n"
        "    _Static_assert(2 + 2 == 4, \"block scope\");\n"
        "    _Static_assert(1);\n"
        "    struct SA s;\n"
        "    s.x = 1;\n"
        "    return s.x;\n"
        "}\n";

    printf("[test] C11 _Static_assert at all scopes (M8a)\n");
    check(parse_ok(cc, "m8a_sa.c", src), "_Static_assert parses at all scopes");
    check(cc_error_count(cc) == 0, "passing assertions emit no diagnostics");
    check(cc_find_tag(cc, "SA") && cc_find_tag(cc, "SA")->n_members == 2,
          "struct-scope assertions do not become members");
    check(cc_find_global(cc, "f") && cc_find_global(cc, "f")->is_defined,
          "block-scope assertions leave the function intact");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "safail.c", "_Static_assert(0, \"boom\");\n"),
          "failing file-scope assertion is rejected");
    check(strstr(g_diag, "static assertion failed") != NULL &&
              strstr(g_diag, "boom") != NULL,
          "failing assertion includes its message");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "safail1.c", "_Static_assert(0);\n"),
          "failing one-argument assertion is rejected");
    check(strstr(g_diag, "static assertion failed") != NULL,
          "one-argument failure diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "safail2.c", "_Static_assert(0, \"a\" \"b\");\n"),
          "adjacent string assertion message is rejected");
    check(strstr(g_diag, "ab") != NULL,
          "adjacent string literals are concatenated in the message");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "safailblock.c",
                    "int f(void) { _Static_assert(0, \"blockboom\"); return 0; }\n"),
          "failing block-scope assertion is rejected");
    check(strstr(g_diag, "blockboom") != NULL,
          "block-scope failure diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "safailstruct.c",
                    "struct S { _Static_assert(0, \"structboom\"); int x; };\n"),
          "failing struct-scope assertion is rejected");
    check(strstr(g_diag, "structboom") != NULL,
          "struct-scope failure diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "sanonint.c", "_Static_assert(1.5, \"float\");\n"),
          "non-integer assertion expression is rejected");
    check(strstr(g_diag, "not an integer constant expression") != NULL,
          "non-integer constant diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "sanotconst.c",
                    "int n;\n_Static_assert(n, \"variable\");\n"),
          "non-constant assertion expression is rejected");
    check(strstr(g_diag, "not an integer constant expression") != NULL,
          "non-constant assertion diagnostic");
    cc_free(cc);
}

static void test_c11_noreturn_thread_local(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stdnoreturn.h>\n"
        "noreturn void die(void);\n"
        "_Noreturn void stop(void);\n"
        "_Thread_local int gt = 5;\n"
        "static _Thread_local int st;\n"
        "extern _Thread_local int et;\n"
        "int use(void) {\n"
        "    static _Thread_local int counter = 1;\n"
        "    _Thread_local int bare = 2;\n"
        "    extern _Thread_local int et;\n"
        "    counter++;\n"
        "    return counter + gt + et + bare;\n"
        "}\n"
        "noreturn void die(void) { for (;;) { } }\n"
        "_Noreturn void stop(void) { for (;;) { } }\n";
    Sym *die;
    Sym *stop;
    Sym *gt;
    Sym *st;
    Sym *et;
    Sym *use;
    Sym *s;

    printf("[test] C11 _Noreturn, <stdnoreturn.h> and _Thread_local (M8a)\n");
    check(parse_ok(cc, "m8a_nt.c", src), "M8a _Noreturn/_Thread_local parses");
    check(cc_error_count(cc) == 0, "M8a _Noreturn/_Thread_local has no diagnostics");

    die = cc_find_global(cc, "die");
    stop = cc_find_global(cc, "stop");
    check(die && die->is_noreturn && die->is_defined,
          "noreturn declaration+definition records is_noreturn");
    check(stop && stop->is_noreturn && stop->is_defined,
          "_Noreturn declaration+definition records is_noreturn");

    gt = cc_find_global(cc, "gt");
    st = cc_find_global(cc, "st");
    et = cc_find_global(cc, "et");
    check(gt && gt->is_thread_local && gt->is_defined && !gt->is_extern,
          "file-scope _Thread_local object is a definition");
    check(st && st->is_thread_local && st->is_static,
          "static _Thread_local file-scope object");
    check(et && et->is_thread_local && et->is_extern,
          "extern _Thread_local file-scope object");

    use = cc_find_global(cc, "use");
    s = find_local(use, "counter");
    check(s && s->is_static && s->is_thread_local,
          "block-scope static _Thread_local keeps static storage duration");
    s = find_local(use, "bare");
    check(s && s->is_static && s->is_thread_local,
          "bare block-scope _Thread_local becomes a static object");
    s = find_local(use, "et");
    check(s && s->is_extern && s->is_thread_local,
          "block-scope extern _Thread_local declaration");
    check(cc_find_global(cc, "noreturn") == NULL,
          "<stdnoreturn.h> does not leave a stray symbol");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "ntbad.c", "_Noreturn int x;\n"),
          "_Noreturn on a non-function is rejected");
    check(strstr(g_diag, "can only be applied to a function") != NULL,
          "_Noreturn non-function diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "ntbad2.c", "void f(void) { _Noreturn int y; }\n"),
          "block-scope _Noreturn on an object is rejected");
    check(strstr(g_diag, "can only be applied to a function") != NULL,
          "block-scope _Noreturn diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "tlfunc.c", "_Thread_local void f(void);\n"),
          "_Thread_local on a function is rejected");
    check(strstr(g_diag, "cannot be applied to a function") != NULL,
          "_Thread_local function diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "tlauto.c",
                    "void f(void) { _Thread_local auto int x; }\n"),
          "_Thread_local with auto is rejected");
    check(strstr(g_diag, "cannot be combined with auto") != NULL,
          "_Thread_local auto diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "tlreg.c",
                    "void f(void) { _Thread_local register int x; }\n"),
          "_Thread_local with register is rejected");
    check(strstr(g_diag, "cannot be combined with register") != NULL,
          "_Thread_local register diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "tltypedef.c", "_Thread_local typedef int T;\n"),
          "_Thread_local with typedef is rejected");
    check(strstr(g_diag, "cannot be combined with typedef") != NULL,
          "_Thread_local typedef diagnostic");
    cc_free(cc);
}

static void test_c11_alignof_alignas(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stddef.h>\n"
        "#include <stdalign.h>\n"
        "struct S { char c; int i; };\n"
        "struct OA { char c; _Alignas(16) int x; };\n"
        "struct A { char c; _Alignas(16) int x; };\n"
        "struct B { char c; _Alignas(8) _Alignas(32) int x; char y; };\n"
        "struct C { char c; _Alignas(0) int x; };\n"
        "struct F { char c; _Alignas(double) double d; };\n"
        "union U { char c; _Alignas(16) int i; };\n"
        "_Static_assert(offsetof(struct A, x) == 16, \"A.x\");\n"
        "_Static_assert(sizeof(struct A) == 32, \"A size\");\n"
        "_Static_assert(_Alignof(struct A) == 16, \"A align\");\n"
        "_Static_assert(offsetof(struct B, x) == 32, \"B.x\");\n"
        "_Static_assert(sizeof(struct B) == 64, \"B size\");\n"
        "_Static_assert(_Alignof(struct B) == 32, \"B align\");\n"
        "_Static_assert(offsetof(struct C, x) == 4, \"C.x\");\n"
        "_Static_assert(sizeof(struct C) == 8, \"C size\");\n"
        "_Static_assert(offsetof(struct F, d) == 4, \"F.d\");\n"
        "_Static_assert(sizeof(union U) == 16, \"U size\");\n"
        "_Static_assert(_Alignof(union U) == 16, \"U align\");\n"
        "unsigned int a1 = _Alignof(char);\n"
        "unsigned int a2 = _Alignof(int);\n"
        "unsigned int a3 = _Alignof(double);\n"
        "unsigned int a4 = _Alignof(void *);\n"
        "unsigned int a5 = _Alignof(struct S);\n"
        "unsigned int a6 = _Alignof(struct OA);\n"
        "unsigned int a7 = _Alignof(int[4]);\n"
        "int arr[_Alignof(double) == 4 ? 3 : 1];\n"
        "enum AE { AE_ALIGN = _Alignof(long long) };\n"
        "_Static_assert(_Alignof(int) == 4, \"int align\");\n"
        "_Static_assert(_Alignof(struct OA) == 16, \"oa align\");\n"
        "_Alignas(16) int g16;\n"
        "_Alignas(32) int g32 = 5;\n"
        "_Alignas(_Alignof(double) * 8) int g32b = 1;\n"
        "_Alignas(8) _Alignas(64) char gmulti;\n"
        "static _Alignas(64) char gbuf[3];\n"
        "struct A ga;\n"
        "alignas(alignof(double) * 8) int sa4;\n"
        "int sa_defined = __alignas_is_defined;\n"
        "int sa_defined2 = __alignof_is_defined;\n"
        "_Static_assert(alignof(int) == 4, \"alignof macro\");\n"
        "int use_locals(void) {\n"
        "    static _Alignas(16) int s = 1;\n"
        "    _Alignas(16) int x = 3;\n"
        "    _Alignas(64) char b[5] = \"abc\";\n"
        "    struct A la;\n"
        "    la.c = 1;\n"
        "    return s + x + b[0] + la.c;\n"
        "}\n";
    Sym *s;
    Sym *fn;
    int ok = 0;
    int64_t v = 0;

    printf("[test] C11 _Alignof and _Alignas + <stdalign.h> (M8b)\n");
    check(parse_ok(cc, "m8b_align.c", src), "M8b alignment source parses");
    check(cc_error_count(cc) == 0, "M8b alignment source has no diagnostics");

    s = cc_find_global(cc, "a1");
    v = global_int(cc, "a1", &ok);
    check(ok && v == 1, "_Alignof(char) == 1");
    v = global_int(cc, "a2", &ok);
    check(ok && v == 4, "_Alignof(int) == 4");
    v = global_int(cc, "a3", &ok);
    check(ok && v == 4, "_Alignof(double) == 4");
    v = global_int(cc, "a4", &ok);
    check(ok && v == 4, "_Alignof(void *) == 4");
    v = global_int(cc, "a5", &ok);
    check(ok && v == 4, "_Alignof(struct S) == 4");
    v = global_int(cc, "a6", &ok);
    check(ok && v == 16, "_Alignof(over-aligned struct) == 16");
    v = global_int(cc, "a7", &ok);
    check(ok && v == 4, "_Alignof(int[4]) == 4");
    check(s && s->init && s->init->expr && s->init->expr->kind == ND_NUM &&
              s->init->expr->type && s->init->expr->type->kind == TY_INT &&
              s->init->expr->type->is_unsigned,
          "_Alignof yields an unsigned int ND_NUM constant");

    check(cc_find_global(cc, "AE_ALIGN") &&
              cc_find_global(cc, "AE_ALIGN")->enum_val == 4,
          "_Alignof works in an enum value");
    check(cc_find_global(cc, "arr") && cc_find_global(cc, "arr")->type &&
              cc_find_global(cc, "arr")->type->array_len == 3,
          "_Alignof works in an array bound");

    s = cc_find_global(cc, "g16");
    check(s && s->explicit_align == 16 && s->is_defined,
          "_Alignas(16) records the global alignment");
    s = cc_find_global(cc, "g32");
    check(s && s->explicit_align == 32 && s->is_defined,
          "_Alignas(32) on an initialized global");
    s = cc_find_global(cc, "g32b");
    check(s && s->explicit_align == 32,
          "_Alignas(_Alignof(double) * 8) folds to 32");
    s = cc_find_global(cc, "gmulti");
    check(s && s->explicit_align == 64,
          "multiple _Alignas specifiers take the maximum");
    s = cc_find_global(cc, "gbuf");
    check(s && s->explicit_align == 64 && s->is_static,
          "static _Alignas(64) array");
    s = cc_find_global(cc, "ga");
    check(s && s->explicit_align == 0 && cc_type_align(s->type) == 16,
          "over-aligned struct type carries its own alignment");
    v = global_int(cc, "sa_defined", &ok);
    check(ok && v == 1, "__alignas_is_defined is 1");
    v = global_int(cc, "sa_defined2", &ok);
    check(ok && v == 1, "__alignof_is_defined is 1");

    fn = cc_find_global(cc, "use_locals");
    s = find_local(fn, "s");
    check(s && s->is_static && s->explicit_align == 16,
          "static local _Alignas(16)");
    s = find_local(fn, "x");
    check(s && s->is_overaligned && s->explicit_align == 16 &&
              s->raw_offset != 0 && s->offset != 0,
          "_Alignas(16) automatic local uses an aligned pointer slot");
    s = find_local(fn, "b");
    check(s && s->is_overaligned && s->explicit_align == 64,
          "_Alignas(64) stack array is over-aligned");
    s = find_local(fn, "la");
    check(s && s->is_overaligned,
          "local over-aligned struct type uses a pointer slot");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "alof_void.c",
                    "unsigned int x = _Alignof(void);\n"),
          "_Alignof(void) is rejected");
    check(strstr(g_diag, "_Alignof") != NULL, "_Alignof void diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "alof_inc.c",
                    "struct Never;\nunsigned int x = _Alignof(struct Never);\n"),
          "_Alignof(incomplete) is rejected");
    check(strstr(g_diag, "incomplete") != NULL,
          "_Alignof incomplete diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "alof_func.c",
                    "unsigned int x = _Alignof(int(int));\n"),
          "_Alignof(function type) is rejected");
    check(strstr(g_diag, "function type") != NULL,
          "_Alignof function diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_pow2.c", "_Alignas(3) int x;\n"),
          "non-power-of-2 _Alignas is rejected");
    check(strstr(g_diag, "power of 2") != NULL,
          "_Alignas power-of-2 diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_big.c", "_Alignas(8192) int x;\n"),
          "oversized _Alignas is rejected");
    check(strstr(g_diag, "4096") != NULL, "_Alignas size diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_small.c", "_Alignas(2) double d;\n"),
          "_Alignas below the natural alignment is rejected");
    check(strstr(g_diag, "natural alignment") != NULL,
          "_Alignas too-small diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_typedef.c", "_Alignas(16) typedef int T;\n"),
          "_Alignas on a typedef is rejected");
    check(strstr(g_diag, "typedef") != NULL, "_Alignas typedef diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_param.c", "void f(_Alignas(16) int x);\n"),
          "_Alignas on a function parameter is rejected");
    check(strstr(g_diag, "parameter") != NULL,
          "_Alignas parameter diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_func.c", "_Alignas(16) int f(void);\n"),
          "_Alignas on a function declaration is rejected");
    check(strstr(g_diag, "function") != NULL, "_Alignas function diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_bitf.c",
                    "struct SB { _Alignas(16) int b : 3; };\n"),
          "_Alignas on a bit-field is rejected");
    check(strstr(g_diag, "bit-field") != NULL,
          "_Alignas bit-field diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "al_reg.c",
                    "void f(void) { register _Alignas(16) int x; x = 1; }\n"),
          "_Alignas on a register variable is rejected");
    check(strstr(g_diag, "register") != NULL,
          "_Alignas register diagnostic");
    cc_free(cc);
}

static void test_m17a_gnu_attributes(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stddef.h>\n"
        "struct __attribute__((packed)) Gdt {\n"
        "    unsigned short limit;\n"
        "    unsigned int base;\n"
        "};\n"
        "typedef struct {\n"
        "    unsigned char type;\n"
        "    unsigned int handler;\n"
        "    unsigned short sel;\n"
        "} __attribute__((packed)) Idt;\n"
        "struct Vbe {\n"
        "    unsigned char flags;\n"
        "    unsigned int mode __attribute__((aligned(16)));\n"
        "} __attribute__((packed));\n"
        "struct PackedBits {\n"
        "    unsigned a : 1;\n"
        "    unsigned b : 31;\n"
        "    unsigned c : 1;\n"
        "} __attribute__((packed));\n"
        "struct PlainBits {\n"
        "    unsigned a : 1;\n"
        "    unsigned b : 31;\n"
        "    unsigned c : 1;\n"
        "};\n"
        "struct FieldPack {\n"
        "    unsigned char c;\n"
        "    unsigned int x __attribute__((packed));\n"
        "    unsigned int y;\n"
        "};\n"
        "static unsigned int page_directory[1024] "
        "__attribute__((aligned(4096)));\n"
        "static unsigned char smallbuf[3] __attribute__((aligned(16)));\n"
        "static unsigned char midbuf __attribute__((aligned(32)));\n"
        "int __attribute__((unused)) attr_var;\n"
        "static __attribute__((unused)) int attr_mid;\n"
        "void die(void) __attribute__((noreturn));\n"
        "static void __attribute__((unused)) helper(void) {}\n"
        "typedef int __attribute__((aligned(16))) AlignedInt;\n"
        "int f(int x __attribute__((unused)), "
        "int y __attribute__((aligned(8)))) { return x + y; }\n"
        "_Static_assert(sizeof(struct Gdt) == 6, \"Gdt size\");\n"
        "_Static_assert(offsetof(struct Gdt, base) == 2, \"Gdt base\");\n"
        "_Static_assert(_Alignof(struct Gdt) == 1, \"Gdt align\");\n"
        "_Static_assert(sizeof(Idt) == 7, \"Idt size\");\n"
        "_Static_assert(offsetof(Idt, handler) == 1, \"Idt handler\");\n"
        "_Static_assert(sizeof(struct Vbe) == 32, \"Vbe size\");\n"
        "_Static_assert(offsetof(struct Vbe, mode) == 16, \"Vbe mode\");\n"
        "_Static_assert(_Alignof(struct Vbe) == 16, \"Vbe align\");\n"
        "_Static_assert(sizeof(struct PackedBits) == 5, \"packed bits\");\n"
        "_Static_assert(sizeof(struct PlainBits) == 8, \"plain bits\");\n"
        "_Static_assert(offsetof(struct FieldPack, x) == 1, \"field packed\");\n"
        "_Static_assert(offsetof(struct FieldPack, y) == 8, \"after field packed\");\n";
    Type *gdt;
    Type *idt;
    Type *vbe;
    Type *pbits;
    Sym *page;
    Sym *small;
    Sym *mid;
    CgOutput out;
    int ok;

    printf("[test] M17a GNU __attribute__ packed/aligned\n");
    check(parse_ok(cc, "m17a_attr.c", src), "M17a attribute source parses");
    check(cc_error_count(cc) == 0, "M17a attribute source has no diagnostics");

    gdt = cc_find_tag(cc, "Gdt");
    idt = cc_find_global(cc, "Idt") ? cc_find_global(cc, "Idt")->type : NULL;
    vbe = cc_find_tag(cc, "Vbe");
    pbits = cc_find_tag(cc, "PackedBits");
    check(gdt && gdt->is_packed && gdt->size == 6 && gdt->align == 1,
          "packed struct Gdt is size 6 align 1");
    check(gdt && member_offset(gdt, "limit") == 0 &&
              member_offset(gdt, "base") == 2,
          "packed struct Gdt has no padding");
    check(idt && idt->is_packed && idt->size == 7 &&
              member_offset(idt, "handler") == 1,
          "packed typedef struct Idt is size 7");
    check(vbe && vbe->is_packed && vbe->size == 32 && vbe->align == 16 &&
              member_offset(vbe, "mode") == 16,
          "packed struct honours field aligned(16)");
    check(pbits && pbits->is_packed && pbits->size == 5,
          "packed bit-fields pack across storage units");
    check(cc_find_global(cc, "attr_var") != NULL &&
              cc_find_global(cc, "attr_mid") != NULL &&
              cc_find_global(cc, "die") != NULL &&
              cc_find_global(cc, "helper") != NULL,
          "ignored GNU attributes still parse");

    page = cc_find_global(cc, "page_directory");
    small = cc_find_global(cc, "smallbuf");
    mid = cc_find_global(cc, "midbuf");
    check(page && page->explicit_align == 4096,
          "aligned(4096) global is recorded like _Alignas");
    check(small && small->explicit_align == 16, "aligned(16) array");
    check(mid && mid->explicit_align == 32, "aligned(32) scalar");

    cg_output_init(&out, cc);
    ok = cg_generate(cc, &out) == 0;
    check(ok, "M17a attribute source code-generates");
    check(out.bss_align == 4096, ".bss maximum alignment tracks aligned(4096)");
    check(out.data_align < 4096, ".data alignment ignores .bss-only requests");
    cg_output_free(&out);
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m17a_badalign.c",
                    "int x __attribute__((aligned(3)));\n"),
          "aligned(3) is rejected");
    check(strstr(g_diag, "power of 2") != NULL,
          "aligned(3) power-of-2 diagnostic");
    cc_free(cc);
}

static int buf_has(const Buf *b, const unsigned char *pat, int n)
{
    int i;
    if (!b || !b->data || n <= 0)
        return 0;
    for (i = 0; i + n <= b->len; i++) {
        if (memcmp(b->data + i, pat, (size_t)n) == 0)
            return 1;
    }
    return 0;
}

static int buf_has_alu_mem_zero(const Buf *b, unsigned char modrm)
{
    int i;
    if (!b || !b->data || b->len < 4)
        return 0;
    /* `83 /r ib` with mod=01, rm=101 (ebp+disp8) and a zero immediate: the
     * folded RMW form `op DWORD PTR [ebp+off], 0`.  `modrm` selects the ALU
     * operation (0x45 = add, 0x75 = xor, ...). */
    for (i = 0; i + 4 <= b->len; i++) {
        if ((unsigned char)b->data[i] == 0x83 && (unsigned char)b->data[i + 1] == modrm &&
            (unsigned char)b->data[i + 3] == 0x00)
            return 1;
    }
    return 0;
}

static void test_m17b_inline_asm(void)
{
    CcState *cc = make_cc();
    const char *src =
        "typedef unsigned char u8;\n"
        "typedef unsigned short u16;\n"
        "typedef unsigned int u32;\n"
        "struct GD { u16 limit; u32 base; } __attribute__((packed));\n"
        "struct ID { u16 limit; u32 base; } __attribute__((packed));\n"
        "static struct GD gd;\n"
        "static struct ID id;\n"
        "static u32 fpu[27];\n"
        "static u16 port;\n"
        "static u8 v;\n"
        "static u32 flags, a, b, c, d, lo, hi, cr0, cr3;\n"
        "void t(void) {\n"
        "  __asm__ __volatile__(\"pushf; pop %0; cli\" : \"=r\"(flags));\n"
        "  __asm__ __volatile__(\"inb %1, %0\" : \"=a\"(v) : \"Nd\"(port));\n"
        "  __asm__ __volatile__(\"outb %0, %1\" : : \"a\"(v), \"Nd\"(port));\n"
        "  __asm__ __volatile__(\"rdtsc\" : \"=a\"(lo), \"=d\"(hi));\n"
        "  __asm__ __volatile__(\"cpuid\" : \"+a\"(a), \"=b\"(b), "
        "\"=c\"(c), \"=d\"(d));\n"
        "  __asm__ __volatile__(\"rdmsr\" : \"=a\"(lo), \"=d\"(hi) : "
        "\"c\"(a));\n"
        "  __asm__ __volatile__(\"wrmsr\" : : \"c\"(a), \"a\"(lo), "
        "\"d\"(hi));\n"
        "  __asm__ __volatile__(\"mov %%cr0, %0\" : \"=r\"(cr0));\n"
        "  __asm__ __volatile__(\"mov %0, %%cr3\" : : \"r\"(cr3));\n"
        "  __asm__ __volatile__(\"lidt %0\" : : \"m\"(id));\n"
        "  __asm__ __volatile__(\"lgdt %0\" : : \"m\"(gd));\n"
        "  __asm__ __volatile__(\"fsave %0\" : \"=m\"(fpu));\n"
        "  __asm__ __volatile__(\"frstor %0\" : : \"m\"(fpu));\n"
        "  __asm__ __volatile__(\"invlpg (%0)\" : : \"r\"(cr3) : "
        "\"memory\");\n"
        "  __asm__ __volatile__(\"ltr %0\" : : \"rm\"(port));\n"
        "  __asm__ __volatile__(\"cld; rep movsl\" : \"+D\"(a), \"+S\"(b), "
        "\"+c\"(c) : : \"memory\");\n"
        "  __asm__ __volatile__(\"lgdt %0\\n\\t\" "
        "\"movw $0x10, %%ax\\n\\t\" \"movw %%ax, %%ds\\n\\t\" "
        "\"ljmp $0x08, $1f\\n\\t\" \"1:\\n\\t\" : : \"m\"(gd) : "
        "\"eax\", \"memory\");\n"
        "  __asm__(\"fnstcw %0\" : \"=m\"(fpu));\n"
        "  asm volatile(\"fldcw %0\" : : \"m\"(fpu));\n"
        "  asm volatile(\"sti\");\n"
        "}\n";
    CgOutput out;
    static const unsigned char p_lgdt[] = { 0x0F, 0x01, 0x10 };
    static const unsigned char p_movw[] = { 0x66, 0xB8, 0x10, 0x00 };
    static const unsigned char p_movds[] = { 0x8E, 0xD8 };
    static const unsigned char p_ljmp[] = { 0xEA };
    static const unsigned char p_rep[] = { 0xF3, 0xA5 };
    static const unsigned char p_cr0r[] = { 0x0F, 0x20, 0xC0 };
    static const unsigned char p_cr3w[] = { 0x0F, 0x22, 0xD8 };
    static const unsigned char p_fsave[] = { 0x9B, 0xDD, 0x30 };
    static const unsigned char p_frstor[] = { 0xDD, 0x20 };
    static const unsigned char p_invlpg[] = { 0x0F, 0x01, 0x38 };
    static const unsigned char p_ltr[] = { 0x0F, 0x00, 0xD8 };
    static const unsigned char p_rdtsc[] = { 0x0F, 0x31 };
    static const unsigned char p_cpuid[] = { 0x0F, 0xA2 };
    static const unsigned char p_rdmsr[] = { 0x0F, 0x32 };
    static const unsigned char p_wrmsr[] = { 0x0F, 0x30 };
    static const unsigned char p_inb[] = { 0xEC };
    static const unsigned char p_outb[] = { 0xEE };
    static const unsigned char p_pushf[] = { 0x9C };
    static const unsigned char p_cli[] = { 0xFA };
    static const unsigned char p_sti[] = { 0xFB };
    static const unsigned char p_fnstcw[] = { 0xD9, 0x38 };
    static const unsigned char p_fldcw[] = { 0xD9, 0x28 };
    static const unsigned char p_save[] = { 0x53, 0x56, 0x57 };
    static const unsigned char p_restore[] = { 0x5F, 0x5E, 0x5B };
    int ok;

    printf("[test] M17b GNU extended inline assembly\n");
    check(parse_ok(cc, "m17b_asm.c", src), "M17b inline asm source parses");
    check(cc_error_count(cc) == 0, "M17b inline asm has no diagnostics");
    cg_output_init(&out, cc);
    ok = cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0;
    check(ok, "M17b inline asm code-generates");
    check(ok && buf_has(&out.text, p_lgdt, 3), "M17b lgdt (%reg)");
    check(ok && buf_has(&out.text, p_movw, 4), "M17b movw $imm, %ax");
    check(ok && buf_has(&out.text, p_movds, 2), "M17b movw %ax, %ds");
    check(ok && buf_has(&out.text, p_ljmp, 1), "M17b ljmp 32-bit offset");
    check(ok && buf_has(&out.text, p_rep, 2), "M17b cld; rep movsl");
    check(ok && buf_has(&out.text, p_cr0r, 3), "M17b mov %%cr0, %r");
    check(ok && buf_has(&out.text, p_cr3w, 3), "M17b mov %r, %%cr3");
    check(ok && buf_has(&out.text, p_fsave, 3), "M17b fsave memory");
    check(ok && buf_has(&out.text, p_frstor, 2), "M17b frstor memory");
    check(ok && buf_has(&out.text, p_invlpg, 3), "M17b invlpg (%r)");
    check(ok && buf_has(&out.text, p_ltr, 3), "M17b ltr %r16");
    check(ok && buf_has(&out.text, p_rdtsc, 2), "M17b rdtsc");
    check(ok && buf_has(&out.text, p_cpuid, 2), "M17b cpuid");
    check(ok && buf_has(&out.text, p_rdmsr, 2), "M17b rdmsr");
    check(ok && buf_has(&out.text, p_wrmsr, 2), "M17b wrmsr");
    check(ok && buf_has(&out.text, p_inb, 1), "M17b inb");
    check(ok && buf_has(&out.text, p_outb, 1), "M17b outb");
    check(ok && buf_has(&out.text, p_pushf, 1), "M17b pushf");
    check(ok && buf_has(&out.text, p_cli, 1), "M17b cli");
    check(ok && buf_has(&out.text, p_sti, 1), "M17b sti");
    check(ok && buf_has(&out.text, p_fnstcw, 2), "M17b fnstcw memory");
    check(ok && buf_has(&out.text, p_fldcw, 2), "M17b fldcw memory");
    check(ok && buf_has(&out.text, p_save, 3) &&
              buf_has(&out.text, p_restore, 3),
          "M17b callee-saved registers are pushed and popped");
    cg_output_free(&out);
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m17b_bad.c",
                   "static unsigned int x;\n"
                   "void f(void) { __asm__ __volatile__(\"frobnicate %0\" : :"
                   " \"r\"(x)); }\n"),
          "unknown inline asm instruction parses");
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) != 0 &&
              strstr(g_diag, "unsupported inline assembly instruction") != NULL,
          "unknown inline asm instruction is diagnosed");
    cg_output_free(&out);
    cc_free(cc);
}

static void test_m19_asm(void)
{
    CcState *cc;
    CgOutput out;
    static const unsigned char p_add[] = { 0x01 };
    static const unsigned char p_push_ebx[] = { 0x53 };
    static const unsigned char p_pop_ebx[] = { 0x5B };
    static const unsigned char p_push_esi[] = { 0x56 };
    static const unsigned char p_push_edi[] = { 0x57 };
    static const unsigned char p_pop_edi[] = { 0x5F };
    static const unsigned char p_pop_esi[] = { 0x5E };
    static const unsigned char p_top_mov[] = { 0xB8, 7, 0, 0, 0 };
    static const unsigned char p_top_ret[] = { 0xC3 };
    static const unsigned char p_int80[] = { 0xCD, 0x80 };
    static const unsigned char p_fsqrt[] = { 0xD9, 0xFA };
    static const unsigned char p_fstp[] = { 0xDD, 0x9D };
    static const unsigned char p_sib[] = { 0x04, 0x8B };
    static const unsigned char p_mov_imm[] = { 0xB8, 7, 0, 0, 0 };
    int ok;

    printf("[test] M19 extended assembler features\n");
    cc = make_cc();
    ok = parse_ok(cc, "m19_asm.c",
                  "static int g;\n"
                  "void f(int a, int b) {\n"
                  "  int r = 0;\n"
                  "  asm volatile(\"addl %[a], %[b]\" : [b]\"+r\"(b) : "
                  "[a]\"r\"(a));\n"
                  "  asm inline(\"movb %b1, %b0\" : \"=r\"(r) : \"r\"(a));\n"
                  "  asm(\"movw %w1, %w0\" : \"=r\"(r) : \"r\"(b));\n"
                  "  asm(\"movl %k1, %k0\" : \"=r\"(r) : \"r\"(a));\n"
                  "  asm(\"movl $%c1, %0\" : \"=r\"(r) : \"i\"(7));\n"
                  "  asm(\"jmp .L%=\\n\\t.L%=:\" : : : \"memory\");\n"
                  "  asm(\"1:\\n\\tjnz 1b\");\n"
                  "  asm goto(\"jmp %l[lab]\" : : : : lab);\n"
                  "lab:\n"
                  "  g = r + b;\n"
                  "}\n"
                  "void sib(int *p, int i) {\n"
                  "  int r;\n"
                  "  asm(\"movl (%1,%2,4), %0\" : \"=r\"(r) : \"b\"(p), "
                  "\"c\"(i));\n"
                  "  g = r;\n"
                  "}\n");
    check(ok, "M19 named operands/modifiers/asm goto parse");
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0,
          "M19 extended asm code-generates");
    check(buf_has(&out.text, p_add, 1), "M19 named add operand");
    check(buf_has(&out.text, p_sib, 2), "M19 SIB byte in generated code");
    cg_output_free(&out);
    cc_free(cc);

    cc = make_cc();
    ok = parse_ok(cc, "m19_clobber.c",
                  "void f(void) {\n"
                  "  __asm__ __volatile__(\"nop\" : : : "
                  "\"ebx\", \"esi\", \"edi\", \"cc\", \"memory\");\n"
                  "}\n");
    cg_output_init(&out, cc);
    check(ok && cg_generate(cc, &out) == 0, "M19 clobber list code-generates");
    check(buf_has(&out.text, p_push_ebx, 1) &&
              buf_has(&out.text, p_push_esi, 1) &&
              buf_has(&out.text, p_push_edi, 1),
          "M19 clobber mask pushes ebx/esi/edi");
    check(buf_has(&out.text, p_pop_ebx, 1) &&
              buf_has(&out.text, p_pop_esi, 1) &&
              buf_has(&out.text, p_pop_edi, 1),
          "M19 clobber mask pops edi/esi/ebx");
    cg_output_free(&out);
    cc_free(cc);

    cc = make_cc();
    check(parse_fails(cc, "m19_goto_bad.c",
                      "void f(int x) { asm goto(\"jmp %l[missing]\" : : "
                      "\"r\"(x) : : missing); }\n") &&
              strstr(g_diag, "not defined") != NULL,
          "M19 asm goto undeclared label is diagnosed");
    cc_free(cc);

    cc = make_cc();
    check(cc_add_top_asm(cc,
                         ".text\n.globl top_fn\ntop_fn:\n"
                         "  movl $7, %eax\n  ret\n", "top.s", 1, 0) == 0,
          "M19 top-level asm(...) is accepted");
    check(parse_ok(cc, "m19_top.c",
                   "int top_fn(void);\nint f(void) { return top_fn(); }\n"),
          "M19 C caller of top-level asm parses");
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) == 0, "M19 top-level asm code-generates");
    check(buf_has(&out.text, p_top_mov, 5) &&
              buf_has(&out.text, p_top_ret, 1),
          "M19 top-level asm bytes are emitted");
    cg_output_free(&out);
    cc_free(cc);

    cc = make_cc();
    cc->asm_intel = 1;
    check(parse_ok(cc, "m19_intel.c",
                   "void f(void) { int r; asm(\"mov %0, 7\" : \"=r\"(r)); "
                   "(void)r; }\n"),
          "M19 -masm=intel inline asm parses");
    cg_output_init(&out, cc);
    out.asm_intel = 1;
    check(cg_generate(cc, &out) == 0, "M19 -masm=intel code-generates");
    check(buf_has(&out.text, p_mov_imm, 5),
          "M19 Intel `mov %0, 7` emits B8 07 00 00 00");
    cg_output_free(&out);
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m19_switch.c",
                   "void f(void) { int r; asm(\".intel_syntax noprefix\\n\\t"
                   "mov %0, 7\\n\\t.att_syntax prefix\" : \"=r\"(r)); "
                   "(void)r; }\n"),
          "M19 .intel_syntax/.att_syntax switch parses");
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) == 0, "M19 syntax-switch code-generates");
    check(buf_has(&out.text, p_mov_imm, 5),
          "M19 syntax switch still emits Intel mov");
    cg_output_free(&out);
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m19_sys.c",
                   "void f(void) { asm volatile(\"int $0x80\" : : : "
                   "\"memory\"); double d = 2.0; asm(\"fsqrt\" : \"=t\"(d) : "
                   "\"t\"(d)); }\n"),
          "M19 int $0x80 and x87 t operand parse");
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) == 0, "M19 int80/x87 code-generates");
    check(buf_has(&out.text, p_int80, 2), "M19 int $0x80 emits CD 80");
    check(buf_has(&out.text, p_fsqrt, 2), "M19 x87 fsqrt emits D9 FA");
    check(buf_has(&out.text, p_fstp, 2), "M19 x87 t output stores st(0)");
    cg_output_free(&out);
    cc_free(cc);
}

static void test_m18_opt(void)
{
    CcState *cc = make_cc();
    const char *src =
        "int gv;\n"
        "int f(int n) {\n"
        "    int x = 1;\n"
        "    x = n;\n"
        "    x += 3;\n"
        "    x++;\n"
        "    return x;\n"
        "}\n"
        "int folded(void) { return (2 + 3) * 4 - 1; }\n"
        "int cmp1(int a) { if (a < 5) return 1; return 0; }\n"
        "int keep(int a) { if (0) { a = 7; } return a; }\n"
        "int idx(int *p, int i) { return p[i] + 2; }\n"
        "int ld(signed char *p) { return *p; }\n"
        "void addc(char *p, int n) { *p += n; }\n"
        "void st1(int v) { _Bool b; char c; short s; b = v; c = v; s = v; "
        "gv = b + c + s; }\n";
    static const unsigned char p_store[] = { 0x89, 0x45, 0xFC };
    static const unsigned char p_rmw[] = { 0x83, 0x45, 0xFC, 0x03 };
    static const unsigned char p_inc[] = { 0x83, 0x45, 0xFC, 0x01 };
    static const unsigned char p_lea32[] = { 0x8D, 0x85 };
    static const unsigned char p_fold[] = { 0xB8, 0x13, 0x00, 0x00, 0x00 };
    static const unsigned char p_cmp[] = { 0x83, 0xF8, 0x05 };
    static const unsigned char p_store7[] = { 0xB8, 0x07, 0x00, 0x00, 0x00 };
    static const unsigned char p_byte_load[] = { 0x0F, 0xBE, 0x00 };
    static const unsigned char p_byte_store[] = { 0x88, 0x45 };
    static const unsigned char p_word_store[] = { 0x66, 0x89, 0x45 };
    CgOutput out0;
    CgOutput out1;
    int ok0, ok1;

    printf("[test] M18 -O1 optimizations\n");
    check(parse_ok(cc, "m18_opt.c", src), "M18 source parses");
    check(cc_error_count(cc) == 0, "M18 source has no diagnostics");

    cg_output_init(&out0, cc);
    out0.opt_level = 0;
    ok0 = cg_generate(cc, &out0) == 0;
    check(ok0, "M18 -O0 code-generates");

    cg_output_init(&out1, cc);
    out1.opt_level = 1;
    ok1 = cg_generate(cc, &out1) == 0;
    check(ok1, "M18 -O1 code-generates");

    check(ok0 && buf_has(&out0.text, p_lea32, 2),
          "M18 -O0 keeps lea-based lvalue addresses");
    check(ok1 && !buf_has(&out1.text, p_lea32, 2),
          "M18 -O1 drops the disp32 lea encoding");
    check(ok1 && buf_has(&out1.text, p_store, 3),
          "M18 -O1 stores straight to [ebp+off]");
    check(ok1 && buf_has(&out1.text, p_rmw, 4),
          "M18 -O1 folds `x += 3` into a memory immediate");
    check(ok1 && buf_has(&out1.text, p_inc, 4),
          "M18 -O1 folds discarded `x++` into a memory increment");
    check(ok1 && buf_has(&out1.text, p_fold, 5),
          "M18 -O1 folds pure 32-bit constant expressions");
    check(ok1 && buf_has(&out1.text, p_cmp, 3),
          "M18 -O1 fuses a comparison with an immediate");
    check(ok1 && buf_has(&out1.text, p_store7, 5),
          "M18 -O1 still emits the body of `if (0)`");
    check(ok0 && buf_has(&out0.text, p_byte_load, 3),
          "M18 byte load keeps its ModRM byte (EAX base)");
    check(ok1 && buf_has(&out1.text, p_byte_load, 3),
          "M18 -O1 byte load keeps its ModRM byte");
    check(ok1 && buf_has(&out1.text, p_byte_store, 2),
          "M18 -O1 1-byte local store uses the byte opcode");
    check(ok1 && buf_has(&out1.text, p_word_store, 3),
          "M18 -O1 2-byte local store uses the word opcode");
    check(ok1 && out1.text.len < out0.text.len,
          "M18 -O1 output is smaller than -O0");

    cg_output_free(&out0);
    cg_output_free(&out1);
    cc_free(cc);
}

static void test_m18_addc_byte_load(void)
{
    CcState *cc = make_cc();
    CgOutput out;
    static const unsigned char p_eax[] = { 0x0F, 0xBE, 0x00 };
    static const unsigned char p_ecx[] = { 0x0F, 0xBE, 0x01 };
    int ok;

    printf("[test] M18 isolated addc byte load\n");
    check(parse_ok(cc, "m18_addc.c",
                   "void addc(char *p, int n) { *p += n; }\n"),
          "M18 addc source parses");
    check(cc_error_count(cc) == 0, "M18 addc has no diagnostics");
    cg_output_init(&out, cc);
    out.opt_level = 0;
    ok = cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0;
    check(ok, "M18 addc code-generates");
    check(ok && buf_has(&out.text, p_eax, 3),
          "M18 addc byte load uses EAX base");
    check(ok && !buf_has(&out.text, p_ecx, 3),
          "M18 addc byte load no longer uses ECX base");
    cg_output_free(&out);
    cc_free(cc);
}

/* XF-ASSIGN-004: a volatile compound assignment must still touch memory at
 * -O1, even when the folded immediate is zero.  A value-only canary cannot
 * see this: `v += 0` folded away leaves the value unchanged. */
static void test_xf004_volatile_rmw(void)
{
    CcState *cc = make_cc();
    CgOutput out;
    int ok;

    printf("[test] XF-ASSIGN-004 volatile RMW at -O1\n");
    check(parse_ok(cc, "xf004_rmw.c",
                   "void f(void) { volatile int v = 5; v += 0; v ^= 0; }\n"),
          "XF004 source parses");
    check(cc_error_count(cc) == 0, "XF004 source has no diagnostics");
    cg_output_init(&out, cc);
    out.opt_level = 1;
    ok = cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0;
    check(ok, "XF004 -O1 code-generates");
    check(ok && buf_has_alu_mem_zero(&out.text, 0x45),
          "XF004 -O1 emits `add [ebp+off], 0` for v += 0");
    check(ok && buf_has_alu_mem_zero(&out.text, 0x75),
          "XF004 -O1 emits `xor [ebp+off], 0` for v ^= 0");
    cg_output_free(&out);
    cc_free(cc);
}

static void test_c11_generic(void)
{
    CcState *cc = make_cc();
    const char *src =
        "struct GS { int a; };\n"
        "struct GT { int a; };\n"
        "struct GS gs_obj;\n"
        "struct GT gt_obj;\n"
        "char gchars[4];\n"
        "int f_int(int x) { return x + 1; }\n"
        "double f_dbl(double x) { return x + 0.5; }\n"
        "int gen_bool = _Generic((_Bool)0, _Bool: 1, char: 2, "
        "unsigned char: 3, short: 4, int: 5, default: 6);\n"
        "int gen_char = _Generic((char)0, _Bool: 1, char: 2, "
        "unsigned char: 3, short: 4, int: 5, default: 6);\n"
        "int gen_schar = _Generic((signed char)0, char: 2, signed char: 9, "
        "default: 6);\n"
        "int gen_uchar = _Generic((unsigned char)0, char: 2, "
        "unsigned char: 3, default: 6);\n"
        "int gen_short = _Generic((short)0, short: 4, unsigned short: 5, "
        "int: 6, default: 7);\n"
        "int gen_ushort = _Generic((unsigned short)0, short: 4, "
        "unsigned short: 5, default: 7);\n"
        "int gen_int = _Generic(1, int: 10, unsigned int: 11, long: 12, "
        "long long: 13, default: 0);\n"
        "int gen_uint = _Generic(1u, int: 10, unsigned int: 11, default: 0);\n"
        "int gen_long = _Generic((long)1, int: 10, long: 12, default: 0);\n"
        "int gen_llong = _Generic(1LL, long: 12, long long: 13, "
        "default: 0);\n"
        "int gen_float = _Generic(1.0f, float: 20, double: 21, default: 0);\n"
        "int gen_double = _Generic(1.0, float: 20, double: 21, default: 0);\n"
        "int gen_ptr = _Generic((int *)0, int *: 30, const int *: 31, "
        "default: 0);\n"
        "int gen_cptr = _Generic((const int *)0, int *: 30, "
        "const int *: 31, default: 0);\n"
        "int gen_arr = _Generic(gchars, char *: 40, const char *: 41, "
        "default: 0);\n"
        "int gen_func = _Generic(f_int, int (*)(int): 50, "
        "int (*)(double): 51, default: 0);\n"
        "int gen_struct = _Generic(gs_obj, struct GS: 60, struct GT: 61, "
        "default: 0);\n"
        "int gen_default = _Generic(gs_obj, struct GT: 61, default: 70);\n"
        "int gen_nested = _Generic(1, int: _Generic(2.0, double: 5, "
        "default: 6), default: 7);\n"
        "_Static_assert(_Generic(1, int: 1, default: 0) == 1, "
        "\"generic constant\");\n"
        "int gen_lv(void) {\n"
        "    int a = 0;\n"
        "    int b = 0;\n"
        "    _Generic(1, int: a, default: b) = 42;\n"
        "    return a + b;\n"
        "}\n"
        "int gen_call(void) {\n"
        "    return _Generic(1, int: f_int, double: f_dbl)(3);\n"
        "}\n"
        "int gen_side(void) {\n"
        "    int k = 0;\n"
        "    int r = _Generic(k++, int: 1, default: 0);\n"
        "    return k + r;\n"
        "}\n"
        "int gen_unsel(void) {\n"
        "    int m = 0;\n"
        "    int r = _Generic(1, int: 5, default: (m = 9));\n"
        "    return m + r;\n"
        "}\n";
    Sym *fn;
    Node *n;
    int ok = 0;
    int64_t v = 0;

    printf("[test] C11 _Generic type selection (M8b)\n");
    check(parse_ok(cc, "m8b_generic.c", src), "_Generic source parses");
    check(cc_error_count(cc) == 0, "_Generic source has no diagnostics");

    v = global_int(cc, "gen_bool", &ok);
    check(ok && v == 1, "_Generic matches _Bool");
    v = global_int(cc, "gen_char", &ok);
    check(ok && v == 2, "_Generic keeps char distinct");
    v = global_int(cc, "gen_schar", &ok);
    check(ok && v == 9, "_Generic distinguishes char from signed char");
    v = global_int(cc, "gen_uchar", &ok);
    check(ok && v == 3, "_Generic matches unsigned char");
    v = global_int(cc, "gen_short", &ok);
    check(ok && v == 4, "_Generic matches short (no promotion)");
    v = global_int(cc, "gen_ushort", &ok);
    check(ok && v == 5, "_Generic matches unsigned short");
    v = global_int(cc, "gen_int", &ok);
    check(ok && v == 10, "_Generic matches int");
    v = global_int(cc, "gen_uint", &ok);
    check(ok && v == 11, "_Generic distinguishes unsigned int");
    v = global_int(cc, "gen_long", &ok);
    check(ok && v == 12, "_Generic matches long");
    v = global_int(cc, "gen_llong", &ok);
    check(ok && v == 13, "_Generic matches long long");
    v = global_int(cc, "gen_float", &ok);
    check(ok && v == 20, "_Generic matches float");
    v = global_int(cc, "gen_double", &ok);
    check(ok && v == 21, "_Generic matches double");
    v = global_int(cc, "gen_ptr", &ok);
    check(ok && v == 30, "_Generic matches int *");
    v = global_int(cc, "gen_cptr", &ok);
    check(ok && v == 31, "_Generic distinguishes const int *");
    v = global_int(cc, "gen_arr", &ok);
    check(ok && v == 40, "_Generic decays arrays to pointers");
    v = global_int(cc, "gen_func", &ok);
    check(ok && v == 50, "_Generic decays functions and compares signatures");
    v = global_int(cc, "gen_struct", &ok);
    check(ok && v == 60, "_Generic matches the exact struct tag");
    v = global_int(cc, "gen_default", &ok);
    check(ok && v == 70, "_Generic default association");
    v = global_int(cc, "gen_nested", &ok);
    check(ok && v == 5, "nested _Generic selection");

    fn = cc_find_global(cc, "gen_lv");
    n = fn ? ast_find(fn->body, ND_ASSIGN) : NULL;
    check(n && n->lhs && n->lhs->kind == ND_VAR && n->lhs->sym &&
              n->lhs->sym->name && strcmp(n->lhs->sym->name, "a") == 0,
          "_Generic result preserves lvalue-ness");
    check(cc_find_global(cc, "gen_call") && cc_find_global(cc, "gen_call")->body,
          "_Generic function designator can be called");
    fn = cc_find_global(cc, "gen_side");
    check(fn && ast_find(fn->body, ND_UN) == NULL,
          "controlling expression is never evaluated");
    fn = cc_find_global(cc, "gen_unsel");
    check(fn && ast_find(fn->body, ND_ASSIGN) == NULL,
          "unselected association contributes no code");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_dup.c",
                    "struct S { int a; };\n"
                    "int x = _Generic(1, int: 1, int: 2);\n"),
          "duplicate compatible _Generic types are rejected");
    check(strstr(g_diag, "duplicate compatible type") != NULL,
          "_Generic duplicate diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_dup2.c",
                    "int x = _Generic(1, long: 1, long int: 2, default: 0);\n"),
          "duplicate spelling of the same type is rejected");
    check(strstr(g_diag, "duplicate compatible type") != NULL,
          "_Generic duplicate spelling diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_def.c",
                    "int x = _Generic(1, int: 1, default: 2, default: 3);\n"),
          "multiple defaults are rejected");
    check(strstr(g_diag, "multiple 'default'") != NULL,
          "_Generic multiple-default diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_nomatch.c",
                    "int x = _Generic((char)0, int: 1);\n"),
          "unmatched _Generic without default is rejected");
    check(strstr(g_diag, "no matching association") != NULL,
          "_Generic no-match diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_void.c",
                    "int x = _Generic(1, void: 1, default: 0);\n"),
          "void _Generic association is rejected");
    check(strstr(g_diag, "invalid type") != NULL,
          "_Generic void association diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_inc.c",
                    "struct Inc;\n"
                    "int x = _Generic(1, struct Inc: 1, default: 0);\n"),
          "incomplete _Generic association is rejected");
    check(strstr(g_diag, "invalid type") != NULL,
          "_Generic incomplete association diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_func.c",
                    "int x = _Generic(1, int(int): 1, default: 0);\n"),
          "function-type _Generic association is rejected");
    check(strstr(g_diag, "invalid type") != NULL,
          "_Generic function association diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_vla.c",
                    "void f(void) {\n"
                    "    int n = 3;\n"
                    "    int x = _Generic(1, int[n]: 1, default: 0);\n"
                    "}\n"),
          "VLA _Generic association is rejected");
    check(strstr(g_diag, "variably modified") != NULL,
          "_Generic VLA association diagnostic");
    cc_free(cc);

    /* ISO C23 6.7.2.2: enum compatibility with its underlying integer type
     * in _Generic (and pointer-to-enum compatibility). */
    cc = make_cc();
    check(parse_ok(cc, "gen_enum_c23.c",
                   "#include <stdint.h>\n"
                   "enum GE1 : uint16_t { GE1_A = 1, GE1_B = 500 };\n"
                   "enum GE2 : uint16_t { GE2_A = 2 };\n"
                   "enum GEI8 : int8_t { GEI8_A = -5 };\n"
                   "enum GEP { GEP_A = 1 };\n"
                   "enum GEPN { GEPN_A = -1 };\n"
                   "enum GE1 ge1 = GE1_B;\n"
                   "enum GEI8 gei8 = GEI8_A;\n"
                   "enum GEP gep = GEP_A;\n"
                   "enum GEPN gepn = GEPN_A;\n"
                   "static_assert(_Generic(ge1, uint16_t: 61, int: 62, "
                   "default: 69) == 61);\n"
                   "static_assert(_Generic(ge1, enum GE2: 1, enum GE1: 2, "
                   "default: 0) == 2);\n"
                   "static_assert(_Generic(&ge1, uint16_t *: 1, "
                   "default: 0) == 1);\n"
                   "static_assert(_Generic(&ge1, enum GE2 *: 1, "
                   "default: 0) == 0);\n"
                   "static_assert(_Generic(gei8, char: 1, signed char: 2, "
                   "default: 0) == 2);\n"
                   "static_assert(_Generic(gep, unsigned int: 1, int: 2, "
                   "default: 0) == 1);\n"
                   "static_assert(_Generic(gepn, unsigned int: 1, int: 2, "
                   "default: 0) == 2);\n"),
          "C23 fixed-underlying and ordinary enum _Generic compatibility");
    check(cc_error_count(cc) == 0, "C23 enum _Generic source is clean");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "gen_enum_dup.c",
                    "#include <stdint.h>\n"
                    "enum GE1 : uint16_t { GE1_A = 1 };\n"
                    "int x = _Generic((uint16_t)0, enum GE1: 1, "
                    "uint16_t: 2, default: 0);\n"),
          "duplicate _Generic associations enum E:T and T are rejected");
    check(strstr(g_diag, "duplicate compatible type") != NULL,
          "_Generic enum/underlying duplicate diagnostic");
    cc_free(cc);

    /* ISO C23 6.7.2.2 / 6.2.5: a fixed underlying plain `char` is compatible
     * with `char` only, while `signed char` and `unsigned char` name distinct
     * types.  Function redeclarations must apply the same rule as _Generic. */
    cc = make_cc();
    check(parse_ok(cc, "enum_char_compat_ok.c",
                   "enum CE : char { CE_A };\n"
                   "enum CU : unsigned char { CU_A };\n"
                   "enum CS : signed char { CS_A };\n"
                   "void ce_plain(enum CE);\n"
                   "void ce_plain(char);\n"
                   "void cu_uchar(enum CU);\n"
                   "void cu_uchar(unsigned char);\n"
                   "void cs_schar(enum CS);\n"
                   "void cs_schar(signed char);\n"
                   "void cep_charp(enum CE *);\n"
                   "void cep_charp(char *);\n"
                   "static_assert(sizeof(enum CE) == 1);\n"
                   "static_assert(_Generic((enum CE)0, char: 1, "
                   "signed char: 2, default: 0) == 1);\n"),
          "C23 enum:char merges with plain char and _Generic selects char");
    check(cc_error_count(cc) == 0, "C23 enum:char positive source is clean");
    cc_free(cc);

    cc = make_cc();
    check(parse_fails(cc, "enum_char_bad_schar.c",
                      "enum CE : char { CE_A };\n"
                      "void f(enum CE);\n"
                      "void f(signed char);\n"),
          "enum:char redeclaration as signed char is rejected");
    check(strstr(g_diag, "conflicting types for 'f'") != NULL,
          "enum:char/signed char conflict diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(parse_fails(cc, "enum_char_bad_schar_rev.c",
                      "enum CE : char { CE_A };\n"
                      "void f(signed char);\n"
                      "void f(enum CE);\n"),
          "reversed enum:char/signed char redeclaration is rejected");
    check(strstr(g_diag, "conflicting types for 'f'") != NULL,
          "reversed enum:char/signed char conflict diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(parse_fails(cc, "enum_char_bad_uchar.c",
                      "enum CE : char { CE_A };\n"
                      "void f(enum CE);\n"
                      "void f(unsigned char);\n"),
          "enum:char redeclaration as unsigned char is rejected");
    check(strstr(g_diag, "conflicting types for 'f'") != NULL,
          "enum:char/unsigned char conflict diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(parse_fails(cc, "enum_char_bad_scharp.c",
                      "enum CE : char { CE_A };\n"
                      "void f(enum CE *);\n"
                      "void f(signed char *);\n"),
          "enum:char pointer redeclaration as signed char * is rejected");
    check(strstr(g_diag, "conflicting types for 'f'") != NULL,
          "enum:char */signed char * conflict diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(parse_fails(cc, "enum_schar_bad_plain.c",
                      "enum CS : signed char { CS_A };\n"
                      "void f(enum CS);\n"
                      "void f(char);\n"),
          "enum:signed char redeclaration as plain char is rejected");
    check(strstr(g_diag, "conflicting types for 'f'") != NULL,
          "enum:signed char/char conflict diagnostic");
    cc_free(cc);
}

static void test_full_program(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n"
        "#include <stdint.h>\n"
        "#include <stdbool.h>\n"
        "#include <minios.h>\n"
        "typedef struct Node { int value; struct Node *next; } Node;\n"
        "typedef int (*cmp_fn)(const void *, const void *);\n"
        "static int counter = 0;\n"
        "enum Flags { F_A = 1 << 0, F_B = 1 << 1, F_C = F_A | F_B };\n"
        "struct Box { int a; struct { int b; } inner;\n"
        "             union { int i; char c; } u; };\n"
        "int cmp_int(const void *a, const void *b) {\n"
        "    const int *x = (const int *)a;\n"
        "    const int *y = (const int *)b;\n"
        "    return (*x > *y) - (*x < *y);\n"
        "}\n"
        "int sum(int *arr, int n) {\n"
        "    int s = 0, i;\n"
        "    for (i = 0; i < n; i++) s += arr[i];\n"
        "    return s;\n"
        "}\n"
        "int main(int argc, char *argv[]) {\n"
        "    int arr[5] = { 5, 3, 1, 4, 2 };\n"
        "    Node *head = NULL;\n"
        "    Node *p = (Node *)malloc(sizeof(Node));\n"
        "    char *buf = (char *)malloc(64);\n"
        "    cmp_fn f = cmp_int;\n"
        "    struct Box box;\n"
        "    unsigned long ul = 0;\n"
        "    bool ok = true;\n"
        "    int flags = F_A | F_C;\n"
        "    FILE *fp = NULL;\n"
        "    if (!p || !buf) return 1;\n"
        "    p->value = argc;\n"
        "    p->next = head;\n"
        "    head = p;\n"
        "    box.inner.b = 3;\n"
        "    box.u.i = 7;\n"
        "    box.a = box.inner.b + box.u.i;\n"
        "    qsort(arr, 5, sizeof(arr[0]), f);\n"
        "    snprintf(buf, 64, \"%d %s %lu\", sum(arr, 5), argv[0], ul);\n"
        "    if (argc > 1) fp = fopen(argv[1], \"r\");\n"
        "    if (fp) { fgets(buf, 8, fp); fclose(fp); }\n"
        "    switch (flags & 3) {\n"
        "    case 0: flags += 1; break;\n"
        "    case 1: case 3: flags--; break;\n"
        "    default: flags = 0;\n"
        "    }\n"
        "    while (head) { Node *q = head; head = head->next; free(q); }\n"
        "    printf(\"%d %s %d\\n\", box.a, buf, ok);\n"
        "    free(buf);\n"
        "    return 0;\n"
        "}\n";
    Sym *main_sym;
    Sym *node;
    Sym *cmp_fn;
    printf("[test] realistic full MiniOS program\n");
    check(parse_ok(cc, "full.c", src), "full program parses");
    main_sym = cc_find_global(cc, "main");
    node = cc_find_global(cc, "Node");
    cmp_fn = cc_find_global(cc, "cmp_fn");
    check(main_sym && main_sym->is_defined && main_sym->body &&
              main_sym->type && main_sym->type->nparams == 2,
          "main(argc, argv) parsed");
    check(main_sym && main_sym->type->params[1] &&
              main_sym->type->params[1]->kind == TY_PTR &&
              main_sym->type->params[1]->base->kind == TY_PTR,
          "char *argv[] decays to char **");
    check(node && node->type && node->type->size == 8,
          "linked-list Node layout");
    check(cmp_fn && cmp_fn->type && cmp_fn->type->kind == TY_PTR &&
              cmp_fn->type->base->kind == TY_FUNC &&
              cmp_fn->type->base->nparams == 2,
          "comparator typedef");
    check(cc_error_count(cc) == 0, "full program has no diagnostics");
    cc_free(cc);
}
static void test_c11_utf_literals(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stddef.h>\n"
        "#include <uchar.h>\n"
        "_Static_assert(sizeof(char16_t) == 2, \"char16_t\");\n"
        "_Static_assert(sizeof(char32_t) == 4, \"char32_t\");\n"
        "_Static_assert(sizeof(wchar_t) == 4, \"wchar_t\");\n"
        "int utf16_macro = __STDC_UTF_16__;\n"
        "int utf32_macro = __STDC_UTF_32__;\n"
        "char g8[] = u8\"hi\\u00E9\";\n"
        "char16_t g16[] = u\"A\\u4E2D\\U0001F600\";\n"
        "char32_t g32[] = U\"A\\u4E2D\\U0001F600\";\n"
        "wchar_t gw[] = L\"OK\\u03A9\";\n"
        "char16_t g16x[] = u\"\\x1234\";\n"
        "char16_t g16p[] = u\"\\xD83D\\xDE00\";\n"
        "char gu8x[] = u8\"\\x7F\\u00E9\";\n"
        "char16_t gpad[6] = u\"hi\";\n"
        "char16_t gexact[3] = u\"hi\";\n"
        "struct WS { char16_t a[6]; wchar_t b[4]; };\n"
        "struct WS gws = { u\"hi\", L\"OK\" };\n"
        "unsigned int sz8 = sizeof(u8\"hi\");\n"
        "unsigned int sz16 = sizeof(u\"hi\");\n"
        "unsigned int sz32 = sizeof(U\"hi\");\n"
        "unsigned int szw = sizeof(L\"hi\");\n"
        "unsigned int sz_sur = sizeof(u\"\\U0001F600\");\n"
        "unsigned int sz_cat1 = sizeof(\"A\" u\"B\");\n"
        "unsigned int sz_cat2 = sizeof(u\"a\" \"b\");\n"
        "unsigned int sz_cat3 = sizeof(U\"a\" U\"b\");\n"
        "unsigned int sz_cat4 = sizeof(L\"1\" \"2\");\n"
        "unsigned int sz_cat5 = sizeof(\"hi\" u8\"!\");\n"
        "int gen16 = _Generic(u\"hi\", char16_t *: 1, default: 0);\n"
        "int gen32 = _Generic(U\"hi\", char32_t *: 2, default: 0);\n"
        "int genw = _Generic(L\"hi\", wchar_t *: 3, default: 0);\n"
        "int ct_u = _Generic(u'A', char16_t: 1, default: 0);\n"
        "int ct_U = _Generic(U'A', char32_t: 2, default: 0);\n"
        "int ct_L = _Generic(L'A', wchar_t: 3, default: 0);\n"
        "int ct_plain = _Generic('A', char: 9, int: 4, default: 0);\n"
        "int v_u = u'A';\n"
        "int v_U = U'\\u4E2D';\n"
        "int v_emoji = U'\\U0001F600';\n"
        "int v_L = L'A';\n"
        "int v_omega = L'\\u03A9';\n"
        "unsigned int sz_cu = sizeof(u'A');\n"
        "unsigned int sz_cU = sizeof(U'A');\n"
        "unsigned int sz_cL = sizeof(L'A');\n"
        "#if L'A' == 65\n"
        "int pp_char_ok = 1;\n"
        "#else\n"
        "int pp_char_ok = 0;\n"
        "#endif\n"
        "#if u'A' == 65 && U'A' == 65\n"
        "int pp_char_ok2 = 1;\n"
        "#else\n"
        "int pp_char_ok2 = 0;\n"
        "#endif\n"
        "int idents_ok(int u, int u8, int U, int L) {\n"
        "    return u + u8 + U + L;\n"
        "}\n"
        "int utf_locals(void) {\n"
        "    char l8[] = u8\"hi\\u00E9\";\n"
        "    char16_t l16[] = u\"A\\U0001F600\";\n"
        "    char16_t lpad[5] = u\"ab\";\n"
        "    char32_t l32[] = U\"Z\";\n"
        "    wchar_t lw[] = L\"Q\";\n"
        "    struct WS ls = { u\"xy\", L\"Z\" };\n"
        "    const char16_t *cp = (const char16_t[]){ u\"hi\" };\n"
        "    return (int)(sizeof(l8) + sizeof(l16) + sizeof(lpad) +\n"
        "                 sizeof(l32) + sizeof(lw) + ls.a[1] + cp[0]);\n"
        "}\n";
    Sym *s;
    Sym *fn;
    StrLit *sl;
    InitItem *it;
    int ok = 0;
    int64_t v = 0;

    printf("[test] C11 UTF-8/UTF-16/UTF-32/wide literals + <uchar.h> (M8c)\n");
    check(parse_ok(cc, "m8c_utf.c", src), "M8c UTF literal source parses");
    check(cc_error_count(cc) == 0, "M8c UTF literal source has no diagnostics");

    v = global_int(cc, "utf16_macro", &ok);
    check(ok && v == 1, "__STDC_UTF_16__ == 1");
    v = global_int(cc, "utf32_macro", &ok);
    check(ok && v == 1, "__STDC_UTF_32__ == 1");

    /* u8"hi\u00E9" -> UTF-8 bytes h i C3 A9 NUL. */
    s = cc_find_global(cc, "g8");
    sl = s ? s->str_init : NULL;
    check(s && s->type && s->type->kind == TY_ARRAY &&
              s->type->base && s->type->base->kind == TY_CHAR &&
              s->type->array_len == 5, "u8\"\" has char[5] type");
    check(sl && sl->elem_size == 1 && sl->len == 5 &&
              (unsigned char)sl->data[0] == 'h' &&
              (unsigned char)sl->data[1] == 'i' &&
              (unsigned char)sl->data[2] == 0xC3 &&
              (unsigned char)sl->data[3] == 0xA9 &&
              sl->data[4] == 0, "u8\"\" encodes UTF-8 with the NUL");

    /* u"A\u4E2D\U0001F600" -> 41 00 2D 4E 3D D8 00 DE 00 00. */
    s = cc_find_global(cc, "g16");
    sl = s ? s->str_init : NULL;
    check(s && s->type && s->type->kind == TY_ARRAY &&
              s->type->base && s->type->base->kind == TY_SHORT &&
              s->type->base->is_unsigned && s->type->array_len == 5 &&
              s->type->size == 10, "u\"\" has char16_t[5] type");
    check(sl && sl->elem_size == 2 && sl->len == 10 &&
              (unsigned char)sl->data[0] == 0x41 && sl->data[1] == 0 &&
              (unsigned char)sl->data[2] == 0x2D &&
              (unsigned char)sl->data[3] == 0x4E &&
              (unsigned char)sl->data[4] == 0x3D &&
              (unsigned char)sl->data[5] == 0xD8 &&
              (unsigned char)sl->data[6] == 0x00 &&
              (unsigned char)sl->data[7] == 0xDE &&
              sl->data[8] == 0 && sl->data[9] == 0,
          "u\"\" builds UTF-16LE with a surrogate pair");

    s = cc_find_global(cc, "g32");
    sl = s ? s->str_init : NULL;
    check(s && s->type && s->type->base &&
              s->type->base->kind == TY_INT && s->type->base->is_unsigned &&
              s->type->array_len == 4 && s->type->size == 16,
          "U\"\" has char32_t[4] type");
    check(sl && sl->elem_size == 4 && sl->len == 16 &&
              (unsigned char)sl->data[0] == 0x41 && sl->data[1] == 0 &&
              (unsigned char)sl->data[4] == 0x2D &&
              (unsigned char)sl->data[5] == 0x4E &&
              (unsigned char)sl->data[8] == 0x00 &&
              (unsigned char)sl->data[9] == 0xF6 &&
              (unsigned char)sl->data[10] == 0x01 &&
              sl->data[12] == 0 && sl->data[15] == 0,
          "U\"\" builds UTF-32LE code points");

    s = cc_find_global(cc, "gw");
    sl = s ? s->str_init : NULL;
    check(s && s->type && s->type->base &&
              s->type->base->kind == TY_INT && !s->type->base->is_unsigned &&
              s->type->array_len == 4 && s->type->size == 16,
          "L\"\" has wchar_t[4] type");
    check(sl && sl->elem_size == 4 && sl->len == 16 &&
              (unsigned char)sl->data[0] == 'O' &&
              (unsigned char)sl->data[4] == 'K' &&
              (unsigned char)sl->data[8] == 0xA9 &&
              (unsigned char)sl->data[9] == 0x03 && sl->data[12] == 0,
          "L\"\" builds wchar_t UTF-32 values");

    /* Numeric escapes are code units, not code points re-encoded as UTF-8. */
    s = cc_find_global(cc, "g16x");
    sl = s ? s->str_init : NULL;
    check(sl && sl->elem_size == 2 && sl->len == 4 &&
              (unsigned char)sl->data[0] == 0x34 &&
              (unsigned char)sl->data[1] == 0x12 &&
              sl->data[2] == 0 && sl->data[3] == 0,
          "u\"\\x1234\" is one char16_t code unit");
    s = cc_find_global(cc, "g16p");
    sl = s ? s->str_init : NULL;
    check(sl && sl->len == 6 &&
              (unsigned char)sl->data[0] == 0x3D &&
              (unsigned char)sl->data[1] == 0xD8 &&
              (unsigned char)sl->data[2] == 0x00 &&
              (unsigned char)sl->data[3] == 0xDE &&
              sl->data[4] == 0 && sl->data[5] == 0,
          "separate \\x surrogate escapes stay separate code units");
    s = cc_find_global(cc, "gu8x");
    sl = s ? s->str_init : NULL;
    check(sl && sl->elem_size == 1 && sl->len == 4 &&
              (unsigned char)sl->data[0] == 0x7F &&
              (unsigned char)sl->data[1] == 0xC3 &&
              (unsigned char)sl->data[2] == 0xA9 && sl->data[3] == 0,
          "u8\"\" mixes a byte escape with a UTF-8 UCN");

    /* Sized arrays keep their size and are zero padded by codegen. */
    s = cc_find_global(cc, "gpad");
    check(s && s->type && s->type->array_len == 6 && s->type->size == 12 &&
              s->str_init && s->str_init->len == 6,
          "sized char16_t array keeps its size and shorter literal");
    s = cc_find_global(cc, "gexact");
    check(s && s->type && s->type->array_len == 3 && s->type->size == 6 &&
              s->str_init && s->str_init->len == 6,
          "exactly sized char16_t array accepts the NUL");
    s = cc_find_global(cc, "gws");
    it = s ? s->init : NULL;
    check(s && s->type && s->type->size == 28 && it &&
              it->kind == INIT_LIST && init_children(it) == 2,
          "struct with char16_t[]/wchar_t[] members initializes");
    check(it && init_child_n(it, 0) && init_child_n(it, 0)->kind == INIT_STR &&
              init_child_n(it, 0)->offset == 0 &&
              init_child_n(it, 0)->str &&
              init_child_n(it, 0)->str->elem_size == 2 &&
              init_child_n(it, 1) && init_child_n(it, 1)->kind == INIT_STR &&
              init_child_n(it, 1)->offset == 12 &&
              init_child_n(it, 1)->str &&
              init_child_n(it, 1)->str->elem_size == 4,
          "nested member string initializers keep their encodings");

    v = global_int(cc, "sz8", &ok);
    check(ok && v == 3, "sizeof(u8\"hi\") == 3");
    v = global_int(cc, "sz16", &ok);
    check(ok && v == 6, "sizeof(u\"hi\") == 6");
    v = global_int(cc, "sz32", &ok);
    check(ok && v == 12, "sizeof(U\"hi\") == 12");
    v = global_int(cc, "szw", &ok);
    check(ok && v == 12, "sizeof(L\"hi\") == 12");
    v = global_int(cc, "sz_sur", &ok);
    check(ok && v == 6, "sizeof(u\"\\U0001F600\") == 6 (surrogate pair)");
    v = global_int(cc, "sz_cat1", &ok);
    check(ok && v == 6, "\"A\" u\"B\" concatenates as UTF-16");
    v = global_int(cc, "sz_cat2", &ok);
    check(ok && v == 6, "u\"a\" \"b\" keeps the UTF-16 prefix");
    v = global_int(cc, "sz_cat3", &ok);
    check(ok && v == 12, "U\"a\" U\"b\" concatenates as UTF-32");
    v = global_int(cc, "sz_cat4", &ok);
    check(ok && v == 12, "L\"1\" \"2\" concatenates as wchar_t");
    v = global_int(cc, "sz_cat5", &ok);
    check(ok && v == 4, "\"hi\" u8\"!\" concatenates as UTF-8");

    v = global_int(cc, "gen16", &ok);
    check(ok && v == 1, "_Generic sees char16_t * for u\"\"");
    v = global_int(cc, "gen32", &ok);
    check(ok && v == 2, "_Generic sees char32_t * for U\"\"");
    v = global_int(cc, "genw", &ok);
    check(ok && v == 3, "_Generic sees wchar_t * for L\"\"");
    v = global_int(cc, "ct_u", &ok);
    check(ok && v == 1, "u'x' has type char16_t");
    v = global_int(cc, "ct_U", &ok);
    check(ok && v == 2, "U'x' has type char32_t");
    v = global_int(cc, "ct_L", &ok);
    check(ok && v == 3, "L'x' has type wchar_t");
    v = global_int(cc, "ct_plain", &ok);
    check(ok && v == 4, "plain 'x' still has type int");
    v = global_int(cc, "v_u", &ok);
    check(ok && v == 65, "u'A' == 65");
    v = global_int(cc, "v_U", &ok);
    check(ok && v == 0x4E2D, "U'\\u4E2D' value");
    v = global_int(cc, "v_emoji", &ok);
    check(ok && v == 0x1F600, "U'\\U0001F600' value");
    v = global_int(cc, "v_L", &ok);
    check(ok && v == 65, "L'A' == 65");
    v = global_int(cc, "v_omega", &ok);
    check(ok && v == 0x3A9, "L'\\u03A9' value");
    v = global_int(cc, "sz_cu", &ok);
    check(ok && v == 2, "sizeof(u'A') == 2");
    v = global_int(cc, "sz_cU", &ok);
    check(ok && v == 4, "sizeof(U'A') == 4");
    v = global_int(cc, "sz_cL", &ok);
    check(ok && v == 4, "sizeof(L'A') == 4");
    v = global_int(cc, "pp_char_ok", &ok);
    check(ok && v == 1, "#if L'A' == 65");
    v = global_int(cc, "pp_char_ok2", &ok);
    check(ok && v == 1, "#if u'A' == 65 && U'A' == 65");
    check(cc_find_global(cc, "idents_ok") != NULL,
          "u/u8/U/L stay ordinary identifiers without a quote");

    fn = cc_find_global(cc, "utf_locals");
    s = find_local(fn, "l16");
    check(s && s->type && s->type->array_len == 4 && s->type->size == 8,
          "local unsized char16_t[] gets the surrogate-pair count");
    s = find_local(fn, "lpad");
    check(s && s->type && s->type->array_len == 5 && s->type->size == 10 &&
              s->str_init && s->str_init->len == 6 &&
              s->str_init->elem_size == 2,
          "local sized char16_t[] keeps its size");
    s = find_local(fn, "ls");
    it = s ? s->init : NULL;
    check(s && it && it->kind == INIT_LIST && init_children(it) == 2 &&
              init_child_n(it, 0) && init_child_n(it, 0)->kind == INIT_STR &&
              init_child_n(it, 1) && init_child_n(it, 1)->kind == INIT_STR,
          "local struct string member initializers");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8c_bad_concat.c",
                    "unsigned int x = sizeof(u\"a\" U\"b\");\n"),
          "mismatched string prefixes are rejected");
    check(strstr(g_diag, "different prefixes") != NULL,
          "mismatched string prefix diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8c_bad_char.c", "int x = u'\\U0001F600';\n"),
          "u'\\U0001F600' overflow is rejected");
    check(strstr(g_diag, "too large for char16_t") != NULL,
          "char16_t character constant overflow diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8c_bad_ucn.c", "char s[] = \"\\u12\";\n"),
          "short \\u escape is rejected");
    check(strstr(g_diag, "incomplete universal character name") != NULL,
          "incomplete UCN diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8c_bad_sur.c", "char s[] = \"\\uD800\";\n"),
          "surrogate UCN is rejected");
    check(strstr(g_diag, "surrogate") != NULL, "surrogate UCN diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8c_bad_range.c", "char s[] = \"\\U00110000\";\n"),
          "out-of-range UCN is rejected");
    check(strstr(g_diag, "out of range") != NULL, "UCN range diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8c_bad_hex.c", "char s[] = \"\\uZZZZ\";\n"),
          "\\u without hex digits is rejected");
    check(strstr(g_diag, "incomplete universal character name") != NULL,
          "UCN without hex digits diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8c_bad_elem.c",
                    "char16_t a[] = \"plain\";\n"
                    "int b[] = u\"x\";\n"),
          "string encoding must match the array element type");
    check(strstr(g_diag, "does not match array element type") != NULL,
          "encoding/element mismatch diagnostic");
    cc_free(cc);
}

static void test_c23_lex_keywords(void)
{
    CcState *cc = make_cc();
    const char *native_src =
        "bool gb = true;\n"
        "bool gbf = false;\n"
        "alignas(16) int gal = 5;\n"
        "thread_local int gtl = 7;\n"
        "static_assert(true);\n"
        "static_assert(alignof(int) == 4);\n"
        "int gen_true = _Generic(true, _Bool: 1, int: 2, default: 0);\n"
        "int gen_false = _Generic(false, bool: 3, int: 2, default: 0);\n"
        "#if true && !false\n"
        "int pp_bool = 1;\n"
        "#else\n"
        "int pp_bool = 0;\n"
        "#endif\n"
        "int native_locals(void) {\n"
        "    bool b = true;\n"
        "    alignas(8) int x = 1;\n"
        "    thread_local static int y = 2;\n"
        "    return b + (int)alignof(x) + y;\n"
        "}\n";
    const char *null_src =
        "#include <stddef.h>\n"
        "_Static_assert(sizeof(nullptr) == 4, \"size\");\n"
        "_Static_assert(alignof(nullptr) == 4, \"align\");\n"
        "_Static_assert(sizeof(nullptr_t) == 4, \"np size\");\n"
        "_Static_assert(alignof(nullptr_t) == 4, \"np align\");\n"
        "_Static_assert(nullptr == (void *)0, \"eq\");\n"
        "_Static_assert(!nullptr, \"false\");\n"
        "int *gp = nullptr;\n"
        "void *gv = nullptr;\n"
        "nullptr_t gnp = nullptr;\n"
        "bool gbool = nullptr;\n"
        "void (*gfp)(void) = nullptr;\n"
        "int gen_np = _Generic(nullptr, nullptr_t: 1, void *: 2, "
        "int: 3, default: 0);\n"
        "int gen_np2 = _Generic(nullptr, void *: 2, int: 3, default: 0);\n"
        "int eq_np = (nullptr == nullptr);\n"
        "int ne_np = (nullptr != nullptr);\n"
        "int eq_zero = (nullptr == 0);\n"
        "int eq_vp = (nullptr == (void *)0);\n"
        "int not_np = !nullptr;\n"
        "int land_np = nullptr && 1;\n"
        "int lor_np = nullptr || 1;\n"
        "int cast_i = (int)nullptr;\n"
        "int cast_b = (bool)nullptr;\n"
        "void *cast_vp = (void *)nullptr;\n"
        "int *tern_a(int *p) { return p ? p : nullptr; }\n"
        "int *tern_b(int *p) { return p ? nullptr : p; }\n"
        "nullptr_t tern_c(int c) { return c ? nullptr : nullptr; }\n"
        "int is_null(nullptr_t p) { return p == nullptr; }\n"
        "int takes_np(nullptr_t p) { return p == (void *)0; }\n";
    const char *lit_src =
        "int b1 = 0b1010;\n"
        "int b2 = 0B11110000;\n"
        "unsigned long long b3 = 0b1010ULL;\n"
        "unsigned b4 = 0b11u;\n"
        "int s1 = 1'000'000;\n"
        "unsigned s2 = 0xDEAD'BEEF;\n"
        "int s3 = 0b1010'0101;\n"
        "int s4 = 07'55;\n"
        "double f1 = 3.141'592'65;\n"
        "double f2 = 1'000.5e+1'0;\n"
        "double f3 = 0x1.8'0p+1'0;\n"
        "#if 0b1010'0101 == 0xA5 && 1'000 == 1000\n"
        "int pp_sep = 1;\n"
        "#else\n"
        "int pp_sep = 0;\n"
        "#endif\n";
    const char *u8_src =
        "#include <uchar.h>\n"
        "_Static_assert(sizeof(char8_t) == 1, \"char8\");\n"
        "int uc = u8'A';\n"
        "int ugen = _Generic(u8'A', unsigned char: 1, char: 2, "
        "default: 0);\n"
        "int usz = sizeof(u8'A');\n"
        "int ustr = _Generic(u8\"hi\", unsigned char *: 1, char *: 2, "
        "default: 0);\n"
        "int ustr2 = _Generic(u8\"hi\", char8_t *: 3, default: 0);\n"
        "char c8a[] = u8\"hi\";\n"
        "char8_t c8b[] = u8\"hi\";\n"
        "unsigned char c8c[] = u8\"hi\";\n"
        "#if u8'A' == 65\n"
        "int u8pp = 1;\n"
        "#else\n"
        "int u8pp = 0;\n"
        "#endif\n";
    Sym *s;
    Sym *fn;
    double dv = 0.0;
    int ok = 0;
    int64_t v = 0;

    printf("[test] C23 native keywords, nullptr, binary/separator literals, "
           "u8 literals (M9a)\n");
    check(parse_ok(cc, "m9a_native.c", native_src),
          "C23 native keywords parse with zero includes");
    check(cc_error_count(cc) == 0, "C23 native keyword source is clean");
    v = global_int(cc, "gb", &ok);
    check(ok && v == 1, "native bool true initializer");
    v = global_int(cc, "gbf", &ok);
    check(ok && v == 0, "native bool false initializer");
    v = global_int(cc, "gal", &ok);
    check(ok && v == 5, "native alignas global initializer");
    v = global_int(cc, "gtl", &ok);
    check(ok && v == 7, "native thread_local global initializer");
    v = global_int(cc, "gen_true", &ok);
    check(ok && v == 1, "true has _Bool type");
    v = global_int(cc, "gen_false", &ok);
    check(ok && v == 3, "false has bool type");
    v = global_int(cc, "pp_bool", &ok);
    check(ok && v == 1, "#if true && !false");
    s = cc_find_global(cc, "gal");
    check(s && s->explicit_align == 16, "alignas sets global alignment");
    s = cc_find_global(cc, "gtl");
    check(s && s->is_thread_local, "thread_local sets storage class");
    fn = cc_find_global(cc, "native_locals");
    s = find_local(fn, "x");
    check(fn && s && s->explicit_align == 8,
          "alignas sets local alignment");
    check(cc_find_global(cc, "gb") &&
              cc_find_global(cc, "gb")->type->kind == TY_BOOL,
          "bool is the native _Bool type");
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m9a_nullptr.c", null_src),
          "C23 nullptr/nullptr_t source parses");
    check(cc_error_count(cc) == 0, "C23 nullptr source is clean");
    v = global_int(cc, "gen_np", &ok);
    check(ok && v == 1, "_Generic(nullptr) selects nullptr_t");
    v = global_int(cc, "gen_np2", &ok);
    check(ok && v == 0, "nullptr_t differs from void * and int");
    v = global_int(cc, "eq_np", &ok);
    check(ok && v == 1, "nullptr == nullptr");
    v = global_int(cc, "ne_np", &ok);
    check(ok && v == 0, "nullptr != nullptr is false");
    v = global_int(cc, "eq_zero", &ok);
    check(ok && v == 1, "nullptr == 0");
    v = global_int(cc, "eq_vp", &ok);
    check(ok && v == 1, "nullptr == (void *)0");
    v = global_int(cc, "not_np", &ok);
    check(ok && v == 1, "!nullptr");
    v = global_int(cc, "land_np", &ok);
    check(ok && v == 0, "nullptr && 1");
    v = global_int(cc, "lor_np", &ok);
    check(ok && v == 1, "nullptr || 1");
    v = global_int(cc, "cast_i", &ok);
    check(ok && v == 0, "(int)nullptr");
    v = global_int(cc, "cast_b", &ok);
    check(ok && v == 0, "(bool)nullptr");
    s = cc_find_global(cc, "gnp");
    check(s && s->type && s->type->kind == TY_NULLPTR,
          "nullptr_t global has TY_NULLPTR type");
    s = cc_find_global(cc, "gfp");
    check(s && s->type && s->type->kind == TY_PTR &&
              s->type->base && s->type->base->kind == TY_FUNC,
          "nullptr initializes a function pointer");
    s = cc_find_global(cc, "gbool");
    check(s && s->type && s->type->kind == TY_BOOL,
          "nullptr initializes bool");
    fn = cc_find_global(cc, "tern_c");
    check(fn && fn->type && fn->type->base &&
              fn->type->base->kind == TY_NULLPTR,
          "cond ? nullptr : nullptr yields nullptr_t");
    fn = cc_find_global(cc, "is_null");
    s = find_local(fn, "p");
    check(s && s->type && s->type->kind == TY_NULLPTR,
          "nullptr_t parameter type");
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m9a_literals.c", lit_src),
          "C23 binary/digit-separator literals parse");
    check(cc_error_count(cc) == 0, "C23 literal source is clean");
    v = global_int(cc, "b1", &ok);
    check(ok && v == 10, "0b1010");
    v = global_int(cc, "b2", &ok);
    check(ok && v == 240, "0B11110000");
    v = global_int(cc, "b3", &ok);
    check(ok && v == 10, "0b1010ULL");
    v = global_int(cc, "b4", &ok);
    check(ok && v == 3, "0b11u");
    v = global_int(cc, "s1", &ok);
    check(ok && v == 1000000, "1'000'000");
    v = global_int(cc, "s2", &ok);
    check(ok && v == 3735928559LL, "0xDEAD'BEEF");
    v = global_int(cc, "s3", &ok);
    check(ok && v == 165, "0b1010'0101");
    v = global_int(cc, "s4", &ok);
    check(ok && v == 493, "07'55");
    v = global_int(cc, "pp_sep", &ok);
    check(ok && v == 1, "#if with binary literal and separators");
    check(eval_fp(cc, cc_find_global(cc, "f1"), &dv) &&
              fp_close(dv, 3.14159265, 1e-12),
          "3.141'592'65");
    check(eval_fp(cc, cc_find_global(cc, "f2"), &dv) &&
              fp_close(dv, 1.0005e13, 1e-12),
          "1'000.5e+1'0");
    check(eval_fp(cc, cc_find_global(cc, "f3"), &dv) && dv == 1536.0,
          "0x1.8'0p+1'0");
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m9a_u8.c", u8_src),
          "C23 u8 character/string literals parse");
    check(cc_error_count(cc) == 0, "C23 u8 literal source is clean");
    v = global_int(cc, "uc", &ok);
    check(ok && v == 65, "u8'A' == 65");
    v = global_int(cc, "ugen", &ok);
    check(ok && v == 1, "u8'A' has unsigned char type");
    v = global_int(cc, "usz", &ok);
    check(ok && v == 1, "sizeof(u8'A') == 1");
    v = global_int(cc, "ustr", &ok);
    check(ok && v == 1, "_Generic sees unsigned char * for u8\"\"");
    v = global_int(cc, "ustr2", &ok);
    check(ok && v == 3, "char8_t * matches u8\"\"");
    v = global_int(cc, "u8pp", &ok);
    check(ok && v == 1, "#if u8'A' == 65");
    s = cc_find_global(cc, "c8a");
    check(s && s->type && s->type->base &&
              s->type->base->kind == TY_CHAR &&
              s->type->base->is_plain_char && s->type->array_len == 3,
          "u8\"\" initializes char[]");
    s = cc_find_global(cc, "c8b");
    check(s && s->type && s->type->base &&
              s->type->base->kind == TY_CHAR && s->type->base->is_unsigned &&
              s->type->array_len == 3, "u8\"\" initializes char8_t[]");
    s = cc_find_global(cc, "c8c");
    check(s && s->type && s->type->base &&
              s->type->base->kind == TY_CHAR && s->type->base->is_unsigned &&
              s->type->array_len == 3, "u8\"\" initializes unsigned char[]");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_null_int.c", "int x = nullptr;\n"),
          "int x = nullptr is rejected");
    check(strstr(g_diag, "nullptr") != NULL,
          "nullptr-to-integer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_null_arg.c",
                    "int f(int); int g(void) { return f(nullptr); }\n"),
          "passing nullptr to an int parameter is rejected");
    check(strstr(g_diag, "nullptr") != NULL,
          "nullptr argument diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_null_add.c",
                    "int x = (int)(nullptr + 1);\n"),
          "nullptr + 1 is rejected");
    check(strstr(g_diag, "invalid operands") != NULL,
          "nullptr arithmetic diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_null_deref.c", "int x = *nullptr;\n"),
          "*nullptr is rejected");
    check(strstr(g_diag, "dereference") != NULL,
          "nullptr dereference diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_null_fp.c", "double d = nullptr;\n"),
          "double d = nullptr is rejected");
    check(strstr(g_diag, "nullptr") != NULL,
          "nullptr-to-floating diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_bad_bin.c", "int x = 0b;\n"),
          "empty binary constant is rejected");
    check(strstr(g_diag, "binary constant has no digits") != NULL,
          "empty binary diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_bad_bin2.c", "int x = 0b102;\n"),
          "invalid binary digit is rejected");
    check(strstr(g_diag, "invalid digit '2' in binary constant") != NULL,
          "invalid binary digit diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_bad_sep.c", "int x = 1''2;\n"),
          "consecutive digit separators are rejected");
    check(cc_error_count(cc) > 0, "consecutive separator diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_bad_hexsep.c", "int x = 0x'1;\n"),
          "separator after 0x is rejected");
    check(strstr(g_diag, "hexadecimal constant has no digits") != NULL,
          "0x'1 diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9a_bad_u8.c", "int x = u8'\\u00E9';\n"),
          "u8 character above 0x7F is rejected");
    check(strstr(g_diag, "UTF-8 character constant is too large") != NULL,
          "u8 character overflow diagnostic");
    cc_free(cc);
}

static void test_c17_std_macros(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stddef.h>\n"
        "_Static_assert(__STDC_VERSION__ == 202311L, \"c23\");\n"
        "_Static_assert(__STDC_NO_THREADS__ == 1, \"no threads\");\n"
        "#ifdef __STDC_NO_COMPLEX__\n"
        "#error __STDC_NO_COMPLEX__ must not be defined (complex is supported)\n"
        "#endif\n"
        "_Static_assert(__STDC_UTF_16__ == 1, \"utf16\");\n"
        "_Static_assert(__STDC_UTF_32__ == 1, \"utf32\");\n"
        "_Static_assert(__STDC_EMBED_NOT_FOUND__ == 0, \"embed not found\");\n"
        "_Static_assert(__STDC_EMBED_FOUND__ == 1, \"embed found\");\n"
        "_Static_assert(__STDC_EMBED_EMPTY__ == 2, \"embed empty\");\n"
        "#if __STDC_VERSION__ < 202311L || __STDC_NO_THREADS__ != 1\n"
        "#error C23 feature-test macros are missing\n"
        "#endif\n"
        "#ifdef __STDC_NO_COMPLEX__\n"
        "#error __STDC_NO_COMPLEX__ must be undefined (ISO C23 6.10.9.3)\n"
        "#endif\n"
        "int m8e_version = __STDC_VERSION__ / 100L;\n"
        "int m8e_threads = __STDC_NO_THREADS__;\n"
        "int m8e_utf16 = __STDC_UTF_16__;\n"
        "int m8e_utf32 = __STDC_UTF_32__;\n"
        "int m8e_embed_nf = __STDC_EMBED_NOT_FOUND__;\n"
        "int m8e_embed_found = __STDC_EMBED_FOUND__;\n"
        "int m8e_embed_empty = __STDC_EMBED_EMPTY__;\n"
        "int m8e_long = _Generic(1L, long: 2, int: 1, default: 0);\n"
        "int m8e_ulong = _Generic(1UL, unsigned long: 3, "
        "unsigned int: 1, default: 0);\n";
    int ok = 0;
    int64_t v = 0;

    printf("[test] ISO C23 predefined macros (M9d/M12b)\n");
    check(parse_ok(cc, "m8e_std.c", src), "M9d C23 macro source parses");
    check(cc_error_count(cc) == 0,
          "M9d C23 macro source has no diagnostics");
    v = global_int(cc, "m8e_version", &ok);
    check(ok && v == 2023, "__STDC_VERSION__ / 100L == 2023 (202311L)");
    v = global_int(cc, "m8e_threads", &ok);
    check(ok && v == 1, "__STDC_NO_THREADS__ == 1");
    { int len = 0; const char *ct = cc_builtin_header("complex.h", &len);
      check(ct != NULL && len > 0, "<complex.h> is embedded");
      check(strstr(ct, "__STDC_VERSION_COMPLEX_H__") != NULL,
            "<complex.h> declares its version macro"); }
    v = global_int(cc, "m8e_utf16", &ok);
    check(ok && v == 1, "__STDC_UTF_16__ == 1");
    v = global_int(cc, "m8e_utf32", &ok);
    check(ok && v == 1, "__STDC_UTF_32__ == 1");
    v = global_int(cc, "m8e_embed_nf", &ok);
    check(ok && v == 0, "__STDC_EMBED_NOT_FOUND__ == 0");
    v = global_int(cc, "m8e_embed_found", &ok);
    check(ok && v == 1, "__STDC_EMBED_FOUND__ == 1");
    v = global_int(cc, "m8e_embed_empty", &ok);
    check(ok && v == 2, "__STDC_EMBED_EMPTY__ == 2");
    v = global_int(cc, "m8e_long", &ok);
    check(ok && v == 2, "L-suffixed literal has type long");
    v = global_int(cc, "m8e_ulong", &ok);
    check(ok && v == 3, "UL-suffixed literal has type unsigned long");
    cc_free(cc);
}

static void test_c11_atomic(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <stdatomic.h>\n"
        "_Atomic int gai = 5;\n"
        "_Atomic (int) gai2 = 6;\n"
        "int _Atomic gai3 = 7;\n"
        "_Atomic int *pai;\n"
        "int * _Atomic api;\n"
        "_Atomic(long long) gall = 9LL;\n"
        "_Atomic int garr[3];\n"
        "atomic_int tai = 1;\n"
        "atomic_llong tall = 2;\n"
        "atomic_size_t tas = 3;\n"
        "atomic_flag tflag = ATOMIC_FLAG_INIT;\n"
        "_Static_assert(ATOMIC_INT_LOCK_FREE == 2, \"int lock free\");\n"
        "_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2, \"ptr lock free\");\n"
        "int gorder = memory_order_seq_cst;\n"
        "int gen_atomic = _Generic(gai, int: 1, default: 0);\n"
        "int gen_atomic_q = _Generic(gai, _Atomic int: 1, int: 2, "
        "default: 0);\n"
        "int gen_atomic_p = _Generic(pai, int *: 1, default: 0);\n"
        "int gen_atomic_p2 = _Generic(api, int *: 1, default: 0);\n"
        "int gen_atomic_p3 = _Generic(pai, _Atomic int *: 1, default: 0);\n"
        "int gen_atomic_p4 = _Generic(api, int * _Atomic: 1, default: 0);\n"
        "int atomic_ops(void) {\n"
        "    _Atomic int a = 1;\n"
        "    _Atomic long long b = 2;\n"
        "    _Atomic(int *) ap = 0;\n"
        "    _Atomic unsigned char uc = 0;\n"
        "    int e = 1;\n"
        "    int v;\n"
        "    atomic_init(&a, 2);\n"
        "    v = atomic_load(&a);\n"
        "    atomic_store(&a, 3);\n"
        "    v = atomic_exchange(&a, 4);\n"
        "    v = atomic_compare_exchange_strong(&a, &e, 5);\n"
        "    v = atomic_compare_exchange_weak_explicit(&a, &e, 6,\n"
        "            memory_order_acq_rel, memory_order_relaxed);\n"
        "    v = atomic_fetch_add(&a, 1);\n"
        "    v = atomic_fetch_sub(&a, 1);\n"
        "    v = atomic_fetch_or(&a, 8);\n"
        "    v = atomic_fetch_xor(&a, 1);\n"
        "    v = atomic_fetch_and(&a, 7);\n"
        "    v = (int)atomic_fetch_add(&ap, 1);\n"
        "    v = atomic_load_explicit(&b, memory_order_acquire);\n"
        "    v = (int)atomic_exchange(&b, 8LL);\n"
        "    v = (int)atomic_fetch_add(&b, 2LL);\n"
        "    atomic_thread_fence(memory_order_seq_cst);\n"
        "    atomic_signal_fence(memory_order_acquire);\n"
        "    v = atomic_is_lock_free(&a);\n"
        "    v = kill_dependency(a);\n"
        "    a = 9; ++a; a++; --a; a--;\n"
        "    a += 2; a -= 1; a |= 4; a &= 7; a ^= 1;\n"
        "    ap++; ap += 2;\n"
        "    b++; --b; b += 5; b -= 3; b |= 2; b &= 7; b ^= 1;\n"
        "    uc++; uc += 1;\n"
        "    return v;\n"
        "}\n";
    Sym *s;
    Sym *fn;
    int64_t v = 0;
    int ok = 0;
    int count = 0;
    Node *nodes[32];

    printf("[test] C11 _Atomic and <stdatomic.h> (M8d)\n");
    check(parse_ok(cc, "m8d_atomic.c", src), "M8d atomic source parses");
    check(cc_error_count(cc) == 0, "M8d atomic source has no diagnostics");

    s = cc_find_global(cc, "gai");
    check(s && s->type && s->type->is_atomic && s->type->kind == TY_INT &&
              s->type->size == 4,
          "_Atomic int is a 4-byte atomic type");
    s = cc_find_global(cc, "gai2");
    check(s && s->type && s->type->is_atomic && s->type->kind == TY_INT,
          "_Atomic(int) type specifier form");
    s = cc_find_global(cc, "gai3");
    check(s && s->type && s->type->is_atomic && s->type->kind == TY_INT,
          "int _Atomic qualifier form");
    s = cc_find_global(cc, "pai");
    check(s && s->type && s->type->kind == TY_PTR && !s->type->is_atomic &&
              s->type->base && s->type->base->is_atomic,
          "_Atomic int * is a pointer to an atomic int");
    s = cc_find_global(cc, "api");
    check(s && s->type && s->type->kind == TY_PTR && s->type->is_atomic &&
              s->type->base && !s->type->base->is_atomic,
          "int * _Atomic is an atomic pointer");
    s = cc_find_global(cc, "gall");
    check(s && s->type && s->type->is_atomic &&
              s->type->kind == TY_LLONG && s->type->size == 8 &&
              s->type->align == 8,
          "_Atomic long long is 8-byte and 8-aligned");
    s = cc_find_global(cc, "garr");
    check(s && s->type && s->type->kind == TY_ARRAY && !s->type->is_atomic &&
              s->type->base && s->type->base->is_atomic,
          "_Atomic int array has atomic elements");
    s = cc_find_global(cc, "tai");
    check(s && s->type && s->type->is_atomic && s->type->kind == TY_INT,
          "atomic_int typedef is an atomic int");
    s = cc_find_global(cc, "tall");
    check(s && s->type && s->type->is_atomic &&
              s->type->kind == TY_LLONG,
          "atomic_llong typedef is an atomic long long");
    s = cc_find_global(cc, "tas");
    check(s && s->type && s->type->is_atomic && s->type->size == 4,
          "atomic_size_t typedef is atomic");
    s = cc_find_global(cc, "tflag");
    check(s && s->type && s->type->is_atomic && s->type->size == 1,
          "atomic_flag is a 1-byte atomic object");

    v = global_int(cc, "gorder", &ok);
    check(ok && v == 5, "memory_order enum constants");
    v = global_int(cc, "gen_atomic", &ok);
    check(ok && v == 1, "_Generic lvalue conversion yields int for _Atomic int");
    v = global_int(cc, "gen_atomic_q", &ok);
    check(ok && v == 2, "_Generic strips top-level _Atomic from the control");
    v = global_int(cc, "gen_atomic_p", &ok);
    check(ok && v == 0, "_Atomic int * is not compatible with int *");
    v = global_int(cc, "gen_atomic_p2", &ok);
    check(ok && v == 1, "atomic pointer undergoes lvalue conversion to int *");
    v = global_int(cc, "gen_atomic_p3", &ok);
    check(ok && v == 1, "_Atomic int * matches its own type");
    v = global_int(cc, "gen_atomic_p4", &ok);
    check(ok && v == 0, "int * _Atomic does not match after lvalue conversion");

    fn = cc_find_global(cc, "atomic_ops");
    check(fn && fn->is_defined, "atomic builtin function body parsed");
    collect_fn_nodes(fn, ND_ATOMIC, nodes, &count, 32);
    check(count >= 18, "atomic builtins produce ND_ATOMIC nodes");
    count = 0;
    collect_fn_nodes(fn, ND_ASSIGN, nodes, &count, 32);
    check(count >= 12, "direct atomic assignments/compound assignments parsed");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8d_arr.c",
                    "_Atomic(int[3]) x;\n"),
          "_Atomic on an array type is rejected");
    check(strstr(g_diag, "array type") != NULL,
          "_Atomic array diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8d_fn.c",
                    "_Atomic(int(void)) f;\n"),
          "_Atomic on a function type is rejected");
    check(strstr(g_diag, "function type") != NULL,
          "_Atomic function diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8d_const.c",
                    "_Atomic(const int) x;\n"),
          "_Atomic(const int) is rejected");
    check(strstr(g_diag, "const-qualified") != NULL,
          "_Atomic const diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8d_twice.c",
                    "_Atomic(_Atomic int) x;\n"),
          "nested _Atomic type specifier is rejected");
    check(strstr(g_diag, "already atomic") != NULL,
          "_Atomic already-atomic diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8d_tarr.c",
                    "typedef int A[3];\n"
                    "_Atomic A x;\n"),
          "_Atomic qualifier on an array typedef is rejected");
    check(strstr(g_diag, "array type") != NULL,
          "_Atomic array typedef diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8d_tfun.c",
                    "typedef int F(void);\n"
                    "_Atomic F f;\n"),
          "_Atomic qualifier on a function typedef is rejected");
    check(strstr(g_diag, "function type") != NULL,
          "_Atomic function typedef diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m8d_pcompat.c",
                    "_Atomic int ai;\n"
                    "_Atomic int *p;\n"
                    "int *q = &ai;\n"
                    "void f(void) { p = q; }\n"),
          "_Atomic int * and int * are incompatible in assignment");
    check(strstr(g_diag, "incompatible") != NULL,
          "atomic pointer compatibility diagnostic");
    cc_free(cc);
}

/* ------------------------------------------------------------------ */
/* Milestone M9b: ISO C23 preprocessor                                 */
/* ------------------------------------------------------------------ */

static void write_binary_file(const char *path, const unsigned char *data,
                              int n)
{
    FILE *fp = fopen(path, "wb");

    if (!fp)
        return;
    if (n > 0)
        (void)fwrite(data, 1, (size_t)n, fp);
    fclose(fp);
}

static int global_string_is(CcState *cc, const char *name, const char *want)
{
    Sym *s = cc_find_global(cc, name);

    return s && s->init && s->init->kind == INIT_EXPR && s->init->expr &&
           s->init->expr->kind == ND_STR && s->init->expr->strlit &&
           strcmp(s->init->expr->strlit->data, want) == 0;
}

static int64_t array_elem(CcState *cc, Sym *s, int index, int *ok_out)
{
    InitItem *it;
    int64_t val = 0;
    int ok = 0;

    *ok_out = 0;
    if (!s || !s->init)
        return 0;
    it = init_child_n(s->init, index);
    val = init_int(cc, it, &ok);
    *ok_out = ok;
    return val;
}

static void test_c23_preprocessor_m9b(const char *dir)
{
    CcState *cc;
    char path_bin[1024];
    char path_empty[1024];
    static const unsigned char bytes[8] = {
        0x00, 0x1A, 0x0D, 0x0A, 'M', 'C', 0x7F, 0xFF
    };
    Sym *s;
    int64_t v;
    int good;
    int i;

    printf("[test] C23 preprocessor M9b (#elifdef, #warning, __VA_OPT__, "
           "#embed)\n");

    snprintf(path_bin, sizeof(path_bin), "%s/fe_m9b.bin", dir);
    snprintf(path_empty, sizeof(path_empty), "%s/fe_m9b_empty.bin", dir);
    write_binary_file(path_bin, bytes, (int)sizeof(bytes));
    write_binary_file(path_empty, NULL, 0);

    /* ---- #elifdef / #elifndef ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9b_elifdef.c",
                   "#define DEF\n"
                   "#define OTHER_MACRO\n"
                   "#if 0\n"
                   "int bad1;\n"
                   "#elifdef DEF\n"
                   "int good1 = 1;\n"
                   "#else\n"
                   "int bad2;\n"
                   "#endif\n"
                   "#if 0\n"
                   "int bad3;\n"
                   "#elifndef DEF\n"
                   "int bad4;\n"
                   "#elifdef DEF\n"
                   "int good2 = 2;\n"
                   "#else\n"
                   "int bad5;\n"
                   "#endif\n"
                   "#if 1\n"
                   "int good3 = 3;\n"
                   "#elifdef DEF\n"
                   "int bad6;\n"
                   "#endif\n"
                   "#if 0\n"
                   "#if 0\n"
                   "#elifdef DEF\n"
                   "int bad7;\n"
                   "#elifndef NOPE\n"
                   "int bad8;\n"
                   "#endif\n"
                   "#endif\n"
                   "#ifdef NOPE\n"
                   "#elifdef OTHER_MACRO\n"
                   "int good4 = 4;\n"
                   "#endif\n"),
          "#elifdef / #elifndef conditionals parse");
    check(cc_error_count(cc) == 0, "#elifdef conditional chain is clean");
    v = global_int(cc, "good1", &good);
    check(good && v == 1, "#elifdef selects its branch after #if 0");
    v = global_int(cc, "good2", &good);
    check(good && v == 2, "#elifndef false falls through to #elifdef");
    v = global_int(cc, "good3", &good);
    check(good && v == 3, "#elifdef skipped after a taken #if branch");
    v = global_int(cc, "good4", &good);
    check(good && v == 4, "#elifdef evaluated when #ifndef is false");
    check(cc_find_global(cc, "bad1") == NULL &&
              cc_find_global(cc, "bad2") == NULL &&
              cc_find_global(cc, "bad3") == NULL &&
              cc_find_global(cc, "bad4") == NULL &&
              cc_find_global(cc, "bad5") == NULL &&
              cc_find_global(cc, "bad6") == NULL &&
              cc_find_global(cc, "bad7") == NULL &&
              cc_find_global(cc, "bad8") == NULL,
          "inactive/skipped #elifdef branches removed");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9b_elif_else.c",
                    "#if 1\n"
                    "int a;\n"
                    "#else\n"
                    "int b;\n"
                    "#elifdef X\n"
                    "int c;\n"
                    "#endif\n"),
          "#elifdef after #else is rejected");
    check(strstr(g_diag, "#elifdef after #else") != NULL,
          "#elifdef after #else diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9b_elif_orphan.c",
                    "#elifndef X\nint a;\n"),
          "#elifndef without #if is rejected");
    check(strstr(g_diag, "#elifndef without #if") != NULL,
          "#elifndef without #if diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9b_elif_noname.c",
                    "#if 0\nint a;\n#elifdef\nint b;\n#endif\n"),
          "#elifdef without a macro name is rejected");
    check(strstr(g_diag, "expected macro name after #elifdef") != NULL,
          "#elifdef missing-name diagnostic");
    cc_free(cc);

    /* ---- #warning ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9b_warning.c",
                   "#warning hello from M9b\n"
                   "#if 0\n"
                   "#warning this one stays hidden\n"
                   "#endif\n"
                   "int warn_ok = 1;\n"),
          "#warning is non-fatal and compiles");
    check(cc_error_count(cc) == 0, "#warning leaves error_count at zero");
    check(strstr(g_diag, "warning: hello from M9b") != NULL,
          "#warning text is delivered");
    check(strstr(g_diag, "m9b_warning.c:1:") != NULL,
          "#warning carries file:line:col");
    check(strstr(g_diag, "hidden") == NULL,
          "#warning in a skipped branch is silent");
    v = global_int(cc, "warn_ok", &good);
    check(good && v == 1, "code after #warning is still compiled");
    g_diag[0] = '\0';
    cc_warn(cc, "warn_api.c", 7, 9, "custom warning %d", 42);
    check(cc_error_count(cc) == 0, "cc_warn does not increment error_count");
    check(strstr(g_diag, "warn_api.c:7:9: warning: custom warning 42") != NULL,
          "cc_warn formats file:line:col: warning: message");
    cc_free(cc);

    /* ---- __VA_OPT__ ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9b_va_opt.c",
                   "#define EMPTY\n"
                   "#define M0(...) 1 __VA_OPT__(+ 2)\n"
                   "#define M1(a, ...) a __VA_OPT__(+ 10)\n"
                   "#define M2(...) 100 __VA_OPT__(- (1 + (2 * 3)))\n"
                   "#define S0(...) #__VA_OPT__(a b)\n"
                   "#define SV(a, ...) #__VA_OPT__(a)\n"
                   "#define P0(...) 12 ## __VA_OPT__(3)\n"
                   "#define P1(...) __VA_OPT__(4) ## 5\n"
                   "static int va_empty = M0();\n"
                   "static int va_args = M0(x);\n"
                   "static int va_fixed_empty = M1(5);\n"
                   "static int va_fixed_args = M1(5, 0);\n"
                   "static int va_macro_empty = M1(7, EMPTY);\n"
                   "static int va_nested_empty = M2();\n"
                   "static int va_nested_args = M2(q);\n"
                   "static const char *va_str_empty = S0();\n"
                   "static const char *va_str_args = S0(x);\n"
                   "static const char *va_str_param = SV(9, x);\n"
                   "static const char *va_str_param_empty = SV();\n"
                   "static int va_paste_left_empty = P0();\n"
                   "static int va_paste_left_args = P0(x);\n"
                   "static int va_paste_right_empty = P1();\n"
                   "static int va_paste_right_args = P1(x);\n"),
          "__VA_OPT__ source parses");
    check(cc_error_count(cc) == 0, "__VA_OPT__ source is clean");
    v = global_int(cc, "va_empty", &good);
    check(good && v == 1, "__VA_OPT__ omitted for zero arguments");
    v = global_int(cc, "va_args", &good);
    check(good && v == 3, "__VA_OPT__ included for one argument");
    v = global_int(cc, "va_fixed_empty", &good);
    check(good && v == 5, "__VA_OPT__ omitted when no variadic arguments");
    v = global_int(cc, "va_fixed_args", &good);
    check(good && v == 15, "__VA_OPT__ included after fixed parameters");
    v = global_int(cc, "va_macro_empty", &good);
    check(good && v == 7,
          "__VA_OPT__ emptiness honours macro-expanded empty arguments");
    v = global_int(cc, "va_nested_empty", &good);
    check(good && v == 100, "__VA_OPT__ nested parentheses omitted case");
    v = global_int(cc, "va_nested_args", &good);
    check(good && v == 93, "__VA_OPT__ balanced nested parentheses");
    check(global_string_is(cc, "va_str_empty", ""),
          "#__VA_OPT__ empty stringifies to \"\"");
    check(global_string_is(cc, "va_str_args", "a b"),
          "#__VA_OPT__ stringifies non-empty content");
    check(global_string_is(cc, "va_str_param", "9"),
          "#__VA_OPT__ stringifies an expanded parameter");
    check(global_string_is(cc, "va_str_param_empty", ""),
          "#__VA_OPT__ parameter empty stringifies to \"\"");
    v = global_int(cc, "va_paste_left_empty", &good);
    check(good && v == 12, "lhs ## empty __VA_OPT__ keeps the lhs token");
    v = global_int(cc, "va_paste_left_args", &good);
    check(good && v == 123, "lhs ## __VA_OPT__(rhs) pastes");
    v = global_int(cc, "va_paste_right_empty", &good);
    check(good && v == 5, "empty __VA_OPT__ ## rhs keeps rhs only");
    v = global_int(cc, "va_paste_right_args", &good);
    check(good && v == 45, "__VA_OPT__(lhs) ## rhs pastes");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9b_va_nonvariadic.c",
                    "#define NV(x) __VA_OPT__(x)\n"
                    "int nv = NV(1);\n"),
          "__VA_OPT__ in a non-variadic macro is rejected");
    check(strstr(g_diag, "__VA_OPT__") != NULL &&
              strstr(g_diag, "non-variadic") != NULL,
          "__VA_OPT__ non-variadic diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9b_va_noparen.c",
                    "#define BAD(...) __VA_OPT__ 1\n"
                    "int bad = BAD(0);\n"),
          "__VA_OPT__ without '(' is rejected");
    check(strstr(g_diag, "__VA_OPT__ must be followed by '('") != NULL,
          "__VA_OPT__ missing parenthesis diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9b_va_nested.c",
                    "#define NEST(...) __VA_OPT__(__VA_OPT__(1))\n"
                    "int n = NEST(x);\n"),
          "nested __VA_OPT__ is rejected");
    check(strstr(g_diag, "nested __VA_OPT__") != NULL,
          "nested __VA_OPT__ diagnostic");
    cc_free(cc);

    /* ---- #embed / __has_embed / __has_include ---- */
    cc = make_cc();
    check(cc_add_include_dir(cc, dir) == 0, "M9b include directory added");
    check(parse_ok(cc, "m9b_embed.c",
                   "#define M9B_FILE \"fe_m9b.bin\"\n"
                   "static const unsigned char emb_full[] = {\n"
                   "#embed \"fe_m9b.bin\"\n"
                   "};\n"
                   "static const unsigned char emb_limited[] = {\n"
                   "#embed \"fe_m9b.bin\" limit(4) prefix(0xAA,)"
                   " suffix(, 0x55)\n"
                   "};\n"
                   "static const unsigned char emb_empty[] = {\n"
                   "#embed \"fe_m9b_empty.bin\" prefix(0x11,)"
                   " suffix(, 0x22) if_empty(0x99)\n"
                   "};\n"
                   "static const unsigned char emb_limit0[] = {\n"
                   "#embed \"fe_m9b.bin\" limit(0) if_empty(0x77)\n"
                   "};\n"
                   "static const unsigned char emb_macro[] = {\n"
                   "#embed M9B_FILE limit(2)\n"
                   "};\n"
                   "#if __has_embed(\"fe_m9b.bin\") == "
                   "__STDC_EMBED_FOUND__\n"
                   "int emb_h_found = 1;\n"
                   "#else\n"
                   "int emb_h_found = 0;\n"
                   "#endif\n"
                   "#if __has_embed(\"fe_m9b_empty.bin\") == "
                   "__STDC_EMBED_EMPTY__\n"
                   "int emb_h_empty = 1;\n"
                   "#else\n"
                   "int emb_h_empty = 0;\n"
                   "#endif\n"
                   "#if __has_embed(\"fe_m9b.bin\" limit(0)) == "
                   "__STDC_EMBED_EMPTY__\n"
                   "int emb_h_limit0 = 1;\n"
                   "#else\n"
                   "int emb_h_limit0 = 0;\n"
                   "#endif\n"
                   "#if __has_embed(\"no_such_bin.dat\") == "
                   "__STDC_EMBED_NOT_FOUND__\n"
                   "int emb_h_missing = 1;\n"
                   "#else\n"
                   "int emb_h_missing = 0;\n"
                   "#endif\n"
                   "#if __has_embed(\"fe_m9b.bin\" bogus(1)) == "
                   "__STDC_EMBED_NOT_FOUND__\n"
                   "int emb_h_badparam = 1;\n"
                   "#else\n"
                   "int emb_h_badparam = 0;\n"
                   "#endif\n"
                   "#if __has_include(<stdint.h>) == 1\n"
                   "int inc_builtin = 1;\n"
                   "#else\n"
                   "int inc_builtin = 0;\n"
                   "#endif\n"
                   "#if __has_include(<missing_c23_hdr.h>) == 0\n"
                   "int inc_missing = 1;\n"
                   "#else\n"
                   "int inc_missing = 0;\n"
                   "#endif\n"
                   "#if __has_include(\"fe_m9b.bin\") == 1\n"
                   "int inc_disk = 1;\n"
                   "#else\n"
                   "int inc_disk = 0;\n"
                   "#endif\n"),
          "#embed / __has_embed / __has_include source parses");
    check(cc_error_count(cc) == 0, "#embed source is clean");
    s = cc_find_global(cc, "emb_full");
    check(s && s->type && s->type->array_len == 8,
          "#embed emits the full resource length");
    if (s) {
        for (i = 0; i < 8; i++) {
            v = array_elem(cc, s, i, &good);
            if (!good || v != (int64_t)bytes[i]) {
                check(0, "#embed emitted the wrong binary byte");
                break;
            }
        }
        if (i == 8)
            check(1, "#embed preserves 0x00/0x1A/CR/LF/0x7F/0xFF bytes");
    }
    s = cc_find_global(cc, "emb_limited");
    check(s && s->type && s->type->array_len == 6,
          "limit(4) + prefix + suffix emits six elements");
    if (s) {
        v = array_elem(cc, s, 0, &good);
        check(good && v == 0xAA, "embed prefix precedes the bytes");
        v = array_elem(cc, s, 1, &good);
        check(good && v == 0x00, "limit(4) first byte");
        v = array_elem(cc, s, 4, &good);
        check(good && v == 0x0A, "limit(4) truncates the resource");
        v = array_elem(cc, s, 5, &good);
        check(good && v == 0x55, "embed suffix follows the bytes");
    }
    s = cc_find_global(cc, "emb_empty");
    check(s && s->type && s->type->array_len == 1,
          "if_empty replaces prefix/suffix for an empty resource");
    v = array_elem(cc, s, 0, &good);
    check(good && v == 0x99, "empty resource emits if_empty tokens");
    s = cc_find_global(cc, "emb_limit0");
    check(s && s->type && s->type->array_len == 1,
          "limit(0) is an empty resource");
    v = array_elem(cc, s, 0, &good);
    check(good && v == 0x77, "limit(0) + if_empty emits one element");
    s = cc_find_global(cc, "emb_macro");
    check(s && s->type && s->type->array_len == 2,
          "macro-expanded #embed file name works");
    v = array_elem(cc, s, 1, &good);
    check(good && v == 0x1A, "macro-expanded #embed byte value");
    v = global_int(cc, "emb_h_found", &good);
    check(good && v == 1, "__has_embed FOUND");
    v = global_int(cc, "emb_h_empty", &good);
    check(good && v == 1, "__has_embed EMPTY for a zero-byte file");
    v = global_int(cc, "emb_h_limit0", &good);
    check(good && v == 1, "__has_embed EMPTY for limit(0)");
    v = global_int(cc, "emb_h_missing", &good);
    check(good && v == 1, "__has_embed NOT_FOUND for a missing file");
    v = global_int(cc, "emb_h_badparam", &good);
    check(good && v == 1, "__has_embed NOT_FOUND for an unknown parameter");
    v = global_int(cc, "inc_builtin", &good);
    check(good && v == 1, "__has_include finds a builtin header");
    v = global_int(cc, "inc_missing", &good);
    check(good && v == 1, "__has_include rejects a missing header");
    v = global_int(cc, "inc_disk", &good);
    check(good && v == 1, "__has_include finds a disk include-dir file");
    cc_free(cc);

    cc = make_cc();
    check(cc_add_include_dir(cc, dir) == 0, "M9b error include dir added");
    check(!parse_ok(cc, "m9b_embed_missing.c",
                    "static const unsigned char a[] = {\n"
                    "#embed \"no_such.bin\"\n"
                    "};\n"),
          "#embed of a missing file is rejected");
    check(strstr(g_diag, "embed file not found") != NULL,
          "#embed missing-file diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(cc_add_include_dir(cc, dir) == 0, "M9b param include dir added");
    check(!parse_ok(cc, "m9b_embed_badparam.c",
                    "static const unsigned char a[] = {\n"
                    "#embed \"fe_m9b.bin\" bogus(1)\n"
                    "};\n"),
          "#embed with an unknown parameter is rejected");
    check(strstr(g_diag, "unknown #embed parameter") != NULL,
          "#embed unknown-parameter diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(cc_add_include_dir(cc, dir) == 0, "M9b limit include dir added");
    check(!parse_ok(cc, "m9b_embed_negative.c",
                    "static const unsigned char a[] = {\n"
                    "#embed \"fe_m9b.bin\" limit(-1)\n"
                    "};\n"),
          "#embed negative limit is rejected");
    check(strstr(g_diag, "must not be negative") != NULL,
          "#embed negative-limit diagnostic");
    cc_free(cc);
}

/* ------------------------------------------------------------------ */
/* Milestone M9c: C23 attributes, `{}`, label rules, unnamed params    */
/* ------------------------------------------------------------------ */

static int init_is_empty_list(Sym *s)
{
    return s && s->init && s->init->kind == INIT_LIST &&
           s->init->children == NULL;
}

static void test_c23_attributes_m9c(void)
{
    CcState *cc;
    Sym *s;
    Type *ty;
    Node *nodes[8];
    int n;
    int i;
    int64_t v;
    int good;

    printf("[test] C23 attributes, empty init, label rules, unnamed params "
           "(M9c)\n");

    /* ---- __has_c_attribute: all eight standard attributes ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9c_has.c",
                   "#if __has_c_attribute(deprecated) == 202311L && "
                   "__has_c_attribute(__deprecated__) == 202311L && "
                   "__has_c_attribute(fallthrough) == 202311L && "
                   "__has_c_attribute(__fallthrough__) == 202311L && "
                   "__has_c_attribute(maybe_unused) == 202311L && "
                   "__has_c_attribute(__maybe_unused__) == 202311L && "
                   "__has_c_attribute(nodiscard) == 202311L && "
                   "__has_c_attribute(__nodiscard__) == 202311L && "
                   "__has_c_attribute(noreturn) == 202311L && "
                   "__has_c_attribute(__noreturn__) == 202311L && "
                   "__has_c_attribute(_Noreturn) == 202311L && "
                   "__has_c_attribute(reproducible) == 202311L && "
                   "__has_c_attribute(__reproducible__) == 202311L && "
                   "__has_c_attribute(unsequenced) == 202311L && "
                   "__has_c_attribute(__unsequenced__) == 202311L\n"
                   "int ha_std = 1;\n"
                   "#else\n"
                   "int ha_std = 0;\n"
                   "#endif\n"
                   "#if __has_c_attribute(gnu::nonexistent) == 0 && "
                   "__has_c_attribute(unknown_attr) == 0 && "
                   "__has_c_attribute(vendor::name) == 0\n"
                   "int ha_unknown = 1;\n"
                   "#else\n"
                   "int ha_unknown = 0;\n"
                   "#endif\n"),
          "__has_c_attribute source parses");
    check(cc_error_count(cc) == 0, "__has_c_attribute is clean");
    v = global_int(cc, "ha_std", &good);
    check(good && v == 1,
          "all eight standard attributes report 202311L (plain and __x__)");
    v = global_int(cc, "ha_unknown", &good);
    check(good && v == 1,
          "unknown and vendor attributes report zero");
    cc_free(cc);

    /* ---- attributes in every C23 grammar position ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9c_attr.c",
                   "struct [[nodiscard]] Res { int err; };\n"
                   "union [[maybe_unused]] U { int i; };\n"
                   "enum [[deprecated]] E { OLD [[deprecated]] = 1, NEW = 2 };\n"
                   "[[nodiscard]] int nd(void);\n"
                   "[[nodiscard(\"must use\")]] int nd2(void);\n"
                   "[[deprecated]] int old_fn(void);\n"
                   "[[deprecated(\"use new\")]] int old2(void);\n"
                   "[[noreturn]] void die(void);\n"
                   "[[_Noreturn]] void die2(void);\n"
                   "void die3(void) [[noreturn]];\n"
                   "[[maybe_unused]] int g_unused = 1;\n"
                   "static [[maybe_unused]] const int k = 1;\n"
                   "int x [[maybe_unused]] = 1;\n"
                   "int * [[maybe_unused]] p;\n"
                   "[[virtual::slot(1, 2)]] int vendor_ok;\n"
                   "[[ ]] int empty_attr = 1;\n"
                   "struct M { int [[maybe_unused]] a; "
                   "[[maybe_unused]] int b; };\n"
                   "int f([[maybe_unused]] int a, int [[maybe_unused]] b) "
                   "{ return b; }\n"
                   "int lblattr(int c) { if (c) goto done; "
                   "[[maybe_unused]] done: return c; }\n"
                   "int arr[2][2];\n"
                   "int nested(int i) { int b[2] = {0, 1}; "
                   "return arr[b[i]][1]; }\n"
                   "int fall(int v) { switch (v) { case 1: [[fallthrough]]; "
                   "case 2: return 2; default: return 0; } }\n"
                   "int at_end(int c) { int r = 0; { if (c) goto done; "
                   "r = 1; done: } return r; }\n"),
          "attributes in all standard positions parse");
    check(cc_error_count(cc) == 0, "attribute grammar is clean");
    ty = cc_find_tag(cc, "Res");
    check(ty && ty->kind == TY_STRUCT && ty->is_nodiscard,
          "struct [[nodiscard]] sets Type.is_nodiscard");
    s = cc_find_global(cc, "nd");
    check(s && s->is_nodiscard, "[[nodiscard]] sets Sym.is_nodiscard");
    s = cc_find_global(cc, "nd2");
    check(s && s->is_nodiscard && s->nodiscard_msg &&
              strcmp(s->nodiscard_msg, "must use") == 0,
          "[[nodiscard(\"reason\")]] records its message");
    s = cc_find_global(cc, "old_fn");
    check(s && s->is_deprecated, "[[deprecated]] sets Sym.is_deprecated");
    s = cc_find_global(cc, "old2");
    check(s && s->is_deprecated && s->deprecated_msg &&
              strcmp(s->deprecated_msg, "use new") == 0,
          "[[deprecated(\"reason\")]] records its message");
    s = cc_find_global(cc, "die");
    check(s && s->is_noreturn, "[[noreturn]] sets Sym.is_noreturn");
    s = cc_find_global(cc, "die2");
    check(s && s->is_noreturn, "[[_Noreturn]] sets Sym.is_noreturn");
    s = cc_find_global(cc, "die3");
    check(s && s->is_noreturn,
          "post-declarator [[noreturn]] sets Sym.is_noreturn");
    s = cc_find_global(cc, "OLD");
    check(s && s->kind == SYM_ENUM_CONST && s->is_deprecated,
          "enumerator [[deprecated]] is recorded");
    s = cc_find_global(cc, "nested");
    nodes[0] = NULL;
    n = 0;
    if (s)
        collect_nodes(s->body, ND_INDEX, nodes, &n, 8);
    good = 0;
    for (i = 0; i < n; i++) {
        if (nodes[i] && nodes[i]->rhs && nodes[i]->rhs->kind == ND_INDEX)
            good = 1;
    }
    check(good,
          "nested indexing a[b[i]] still parses as nested ND_INDEX");
    cc_free(cc);

    /* ---- warnings: deprecated, nodiscard, and (void) suppression ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9c_warn.c",
                   "struct [[nodiscard]] Res { int err; };\n"
                   "[[nodiscard]] int nd(void);\n"
                   "[[deprecated]] int old_fn(void);\n"
                   "struct Res mk(void);\n"
                   "int f(void) { nd(); old_fn(); mk(); (void)nd(); "
                   "return nd(); }\n"),
          "attribute warnings are non-fatal");
    check(cc_error_count(cc) == 0,
          "attribute warnings leave error_count at zero");
    check(strstr(g_diag, "warning: ignoring return value") != NULL,
          "discarded [[nodiscard]] call emits cc_warn");
    check(strstr(g_diag, "warning: 'old_fn' is deprecated") != NULL,
          "deprecated reference emits cc_warn");
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m9c_void.c",
                   "[[nodiscard]] int nd(void);\n"
                   "int f(void) { (void)nd(); return 0; }\n"),
          "(void) [[nodiscard]] call parses");
    check(strstr(g_diag, "nodiscard") == NULL,
          "(void) cast suppresses the nodiscard warning");
    cc_free(cc);

    /* ---- C23 empty initializer `{}` ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9c_empty.c",
                   "#include <stddef.h>\n"
                   "struct S { int x; int y; };\n"
                   "union U { int i; double d; };\n"
                   "int g_i = {};\n"
                   "double g_d = {};\n"
                   "long long g_ll = {};\n"
                   "_Bool g_b = {};\n"
                   "int *g_p = {};\n"
                   "nullptr_t g_np = {};\n"
                   "struct S g_s = {};\n"
                   "union U g_u = {};\n"
                   "int g_a[4] = {};\n"
                   "struct S g_sa[2] = { {}, { .x = 5 } };\n"
                   "static int gs_i = {};\n"
                   "int gf(void) { static int si = {}; int li = {}; "
                   "int *lp = {}; struct S ls = {}; union U lu = {}; "
                   "int la[3] = {}; int lsa[2][2] = { {}, { 3 } }; "
                   "return si + li + (lp == 0) + ls.x + lu.i + la[2] + "
                   "lsa[1][0]; }\n"
                   "int gc(void) { struct S s = (struct S){}; "
                   "int *p = (int[4]){}; int z = (int){}; "
                   "return s.x + p[3] + z; }\n"),
          "{} works for every scalar and aggregate initializer");
    check(cc_error_count(cc) == 0, "{} zero-initializer source is clean");
    check(init_is_empty_list(cc_find_global(cc, "g_i")),
          "global scalar {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_d")),
          "global double {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_ll")),
          "global long long {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_b")),
          "global bool {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_p")),
          "global pointer {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_np")),
          "global nullptr_t {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_s")),
          "global struct {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_u")),
          "global union {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "g_a")),
          "global array {} is an empty zero initializer");
    check(init_is_empty_list(cc_find_global(cc, "gs_i")),
          "global static scalar {} is an empty zero initializer");
    s = cc_find_global(cc, "g_sa");
    check(s && s->init && s->init->kind == INIT_LIST &&
              init_children(s->init) == 2 &&
              init_child_n(s->init, 0) &&
              init_child_n(s->init, 0)->kind == INIT_LIST &&
              init_child_n(s->init, 0)->children == NULL,
          "array-of-struct { {}, { .x = 5 } } mixes empty and designated");
    s = cc_find_global(cc, "gf");
    check(s && init_is_empty_list(find_local(s, "si")),
          "static local scalar {} is an empty zero initializer");
    check(s && init_is_empty_list(find_local(s, "li")),
          "automatic local scalar {} is an empty zero initializer");
    check(s && init_is_empty_list(find_local(s, "lp")),
          "automatic local pointer {} is an empty zero initializer");
    check(s && init_is_empty_list(find_local(s, "ls")),
          "automatic local struct {} is an empty zero initializer");
    check(s && init_is_empty_list(find_local(s, "lu")),
          "automatic local union {} is an empty zero initializer");
    check(s && init_is_empty_list(find_local(s, "la")),
          "automatic local array {} is an empty zero initializer");
    s = cc_find_global(cc, "gc");
    nodes[0] = NULL;
    n = 0;
    if (s)
        collect_fn_nodes(s, ND_COMPOUND, nodes, &n, 8);
    check(n >= 3, "compound literals (struct){} (int[4]){} (int){} parse");
    cc_free(cc);

    /* ---- C23 VLA empty initializer (and non-empty rejection) ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9c_vla.c",
                   "int f(int n) { int v[n] = {}; return v[0]; }\n"
                   "int g(int r, int c) { int m[r][c] = {}; "
                   "return m[r - 1][c - 1]; }\n"),
          "C23 VLA {} initializer parses");
    s = cc_find_global(cc, "f");
    nodes[0] = NULL;
    n = 0;
    if (s)
        collect_nodes(s->body, ND_VLA_DECL, nodes, &n, 8);
    check(n >= 1 && nodes[0] && nodes[0]->vla_zero_init,
          "1D VLA declaration records vla_zero_init");
    s = cc_find_global(cc, "g");
    nodes[0] = NULL;
    n = 0;
    if (s)
        collect_nodes(s->body, ND_VLA_DECL, nodes, &n, 8);
    check(n >= 1 && nodes[0] && nodes[0]->vla_zero_init,
          "2D VLA declaration records vla_zero_init");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9c_vla_bad.c",
                    "int f(int n) { int v[n] = { 1 }; return v[0]; }\n"),
          "non-empty VLA initializer is still rejected");
    check(strstr(g_diag, "variable-length array cannot be initialized") !=
              NULL,
          "non-empty VLA initializer diagnostic");
    cc_free(cc);

    /* ---- labels before declarations and at block end ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9c_label.c",
                   "int f(void) { int r = 0; goto skip; "
                   "skip: int x = 5; r = x; return r; }\n"
                   "int g(int v) { switch (v) { case 1: int y = 7; "
                   "return y; default: return 0; } }\n"
                   "int h(int c) { int x = 0; { if (c) goto done; "
                   "x = 1; done: } return x; }\n"
                   "int k(void) { int x = 0; { a: b: } return x; }\n"
                   "int vla_end(int n) { int r = 0; { int a[n] = {}; "
                   "if (n) goto end; a[0] = 1; end: r = a[0]; } "
                   "int b[n] = {}; return r + b[0]; }\n"),
          "labels before declarations, at block end and over VLAs parse");
    check(cc_error_count(cc) == 0, "label grammar is clean");
    s = cc_find_global(cc, "f");
    nodes[0] = NULL;
    n = 0;
    if (s)
        collect_nodes(s->body, ND_LABEL, nodes, &n, 8);
    check(n >= 1 && nodes[0] && nodes[0]->body &&
              (nodes[0]->body->kind == ND_INIT ||
               (nodes[0]->body->kind == ND_BLOCK &&
                nodes[0]->body->body &&
                nodes[0]->body->body->kind == ND_INIT)),
          "label body accepts a local declaration without a dummy ';'");
    s = cc_find_global(cc, "g");
    nodes[0] = NULL;
    n = 0;
    if (s)
        collect_nodes(s->body, ND_CASE, nodes, &n, 8);
    check(n >= 1 && nodes[0] && nodes[0]->body &&
              nodes[0]->body->kind == ND_INIT,
          "case label body accepts a local declaration");
    s = cc_find_global(cc, "h");
    nodes[0] = NULL;
    n = 0;
    if (s)
        collect_nodes(s->body, ND_LABEL, nodes, &n, 8);
    check(n >= 1 && nodes[0] && nodes[0]->body &&
              nodes[0]->body->kind == ND_NULL,
          "label immediately before '}' gets a null body");
    cc_free(cc);

    /* ---- C23 unnamed function-definition parameters ---- */
    cc = make_cc();
    check(parse_ok(cc, "m9c_params.c",
                   "struct Pt { int x; int y; };\n"
                   "struct Big { int a[4]; };\n"
                   "int pick(int, int b, double, struct Pt, int e) "
                   "{ return b + e; }\n"
                   "int pick2(int, long long q, double, int z) "
                   "{ return (int)q + z; }\n"
                   "int pick8(int, long long, double, int z) { return z; }\n"
                   "struct Big mk(int, int b, double d) "
                   "{ struct Big r = {}; r.a[0] = b; return r; }\n"
                   "int noargs() { return 77; }\n"),
          "unnamed parameters in definitions parse");
    check(cc_error_count(cc) == 0, "unnamed parameter source is clean");
    s = cc_find_global(cc, "pick");
    check(s && find_local(s, "b") && find_local(s, "b")->offset == 12,
          "unnamed int parameter advances the next slot to EBP+12");
    check(s && find_local(s, "e") && find_local(s, "e")->offset == 32,
          "unnamed double + struct parameters preserve later offsets");
    s = cc_find_global(cc, "pick2");
    check(s && find_local(s, "q") && find_local(s, "q")->offset == 12,
          "unnamed parameter before long long keeps it at EBP+12");
    check(s && find_local(s, "z") && find_local(s, "z")->offset == 28,
          "unnamed long long and double advance two 8-byte slots");
    s = cc_find_global(cc, "pick8");
    check(s && find_local(s, "z") && find_local(s, "z")->offset == 28,
          "unnamed long long + double before a named int keep it at EBP+28");
    s = cc_find_global(cc, "mk");
    check(s && find_local(s, "b") && find_local(s, "b")->offset == 16,
          "struct return sret at +8 moves unnamed/named parameters");
    check(s && find_local(s, "d") && find_local(s, "d")->offset == 20,
          "unnamed double follows the named parameter after sret");
    s = cc_find_global(cc, "noargs");
    check(s && s->type && s->type->kind == TY_FUNC &&
              s->type->nparams == 0 && !s->type->is_variadic,
          "C23 () definition means (void), not an old-style list");
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m9c_zero_ok.c",
                   "int f();\n"
                   "int g(void) { return f(); }\n"),
          "int f() accepts a zero-argument call");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m9c_zero_bad.c",
                    "int f();\n"
                    "int g(void) { return f(1); }\n"),
          "int f() rejects a call with extra arguments");
    check(strstr(g_diag, "too many arguments") != NULL,
          "() = (void) extra-argument diagnostic");
    cc_free(cc);
}

/* Milestone M10a: ISO C23 typeof / typeof_unqual, auto type inference and
 * fixed-underlying-type enums. */
static void test_m10a_c23_types(void)
{
    CcState *cc;
    Sym *s;
    Sym *fn;
    Type *tg;
    int64_t v;
    int good;

    /* ---- typeof / typeof_unqual ---- */
    cc = make_cc();
    printf("[test] C23 typeof / typeof_unqual and auto inference (M10a)\n");
    check(parse_ok(cc, "m10a_typeof.c",
                   "#include <stddef.h>\n"
                   "#include <stdint.h>\n"
                   "typedef typeof(int) myint;\n"
                   "typedef typeof_unqual(const int * const) mycip;\n"
                   "typedef typeof(nullptr) my_np;\n"
                   "const int carr[5] = { 1, 2, 3, 4, 5 };\n"
                   "int gi = sizeof(typeof(carr));\n"
                   "int gn = (int)sizeof(typeof(int[5]));\n"
                   "int ga = _Alignof(typeof(long long));\n"
                   "int gs = sizeof(typeof(int));\n"
                   "int gsel = _Generic((typeof(1))0, int: 5, default: 0);\n"
                   "int gsel2 = _Generic((typeof_unqual(carr[0]))0, int: 7, "
                   "default: 0);\n"
                   "int f(void) {\n"
                   "    int k = 0; int v = 3;\n"
                   "    typeof(k++) x = 7;\n"
                   "    typeof_unqual(const int) uy = 4;\n"
                   "    const int cx = 9;\n"
                   "    typeof_unqual(cx) ux = 10;\n"
                   "    typeof(carr) ac;\n"
                   "    typeof(int) *p = &v;\n"
                   "    typeof(v) arr2[3] = { 1, 2, 3 };\n"
                   "    typeof(typeof(v) *) pp = &v;\n"
                   "    typeof_unqual(cx) *up = &ux;\n"
                   "    return k + x + uy + ux + ac[0] + *p + arr2[0] + "
                   "*pp + *up;\n"
                   "}\n"),
          "typeof and typeof_unqual parse in every declaration context");
    check(cc_error_count(cc) == 0, "typeof source is diagnostic-free");
    s = cc_find_global(cc, "myint");
    check(s && s->kind == SYM_TYPEDEF && s->type->kind == TY_INT,
          "typedef typeof(int) is int");
    s = cc_find_global(cc, "mycip");
    check(s && s->kind == SYM_TYPEDEF && s->type->kind == TY_PTR &&
              s->type->is_const == 0 && s->type->base &&
              s->type->base->is_const == 1,
          "typeof_unqual strips only the outer const of const int * const");
    s = cc_find_global(cc, "my_np");
    check(s && s->kind == SYM_TYPEDEF && s->type->kind == TY_NULLPTR,
          "typedef typeof(nullptr) keeps nullptr_t");
    s = cc_find_global(cc, "carr");
    check(s && s->type->kind == TY_ARRAY && s->type->array_len == 5 &&
              s->type->base->is_const && s->type->size == 20,
          "typeof(array) does not decay and keeps const elements");
    v = eval_init(cc, cc_find_global(cc, "gi"), &good);
    check(good && v == 20, "sizeof(typeof(arr)) == 20");
    v = eval_init(cc, cc_find_global(cc, "gn"), &good);
    check(good && v == 20, "sizeof(typeof(int[5])) == 20");
    v = eval_init(cc, cc_find_global(cc, "ga"), &good);
    check(good && v == 4, "alignof(typeof(long long)) == 4");
    v = eval_init(cc, cc_find_global(cc, "gs"), &good);
    check(good && v == 4, "sizeof(typeof(int)) == 4");
    v = eval_init(cc, cc_find_global(cc, "gsel"), &good);
    check(good && v == 5, "_Generic sees the typeof(int) type");
    v = eval_init(cc, cc_find_global(cc, "gsel2"), &good);
    check(good && v == 7,
          "_Generic sees typeof_unqual(const int) as plain int");
    fn = cc_find_global(cc, "f");
    s = fn ? find_local(fn, "x") : NULL;
    check(s && s->type->kind == TY_INT &&
              s->init && s->init->kind == INIT_EXPR,
          "typeof(k++) declares a plain int object");
    s = fn ? find_local(fn, "uy") : NULL;
    check(s && s->type->kind == TY_INT && !s->type->is_const,
          "typeof_unqual(const int) strips const");
    s = fn ? find_local(fn, "ux") : NULL;
    check(s && s->type->kind == TY_INT && !s->type->is_const,
          "typeof_unqual(cx) is a mutable int");
    s = fn ? find_local(fn, "ac") : NULL;
    check(s && s->type->kind == TY_ARRAY && s->type->array_len == 5 &&
              s->type->size == 20 && s->type->base->is_const,
          "typeof(carr) keeps the full const int[5] array type");
    s = fn ? find_local(fn, "p") : NULL;
    check(s && s->type->kind == TY_PTR && s->type->base->kind == TY_INT,
          "typeof(int) *p is int *");
    s = fn ? find_local(fn, "arr2") : NULL;
    check(s && s->type->kind == TY_ARRAY && s->type->array_len == 3 &&
              s->type->base->kind == TY_INT,
          "typeof(v) arr2[3] is int[3]");
    s = fn ? find_local(fn, "pp") : NULL;
    check(s && s->type->kind == TY_PTR && s->type->base->kind == TY_INT,
          "nested typeof(typeof(v) *) is int *");
    s = fn ? find_local(fn, "up") : NULL;
    check(s && s->type->kind == TY_PTR && !s->type->is_const &&
              s->type->base->kind == TY_INT && !s->type->base->is_const,
          "typeof_unqual(cx) *up is a mutable int pointer");
    cc_free(cc);

    /* `const int * const` used directly as a cast and a sizeof operand. */
    cc = make_cc();
    check(parse_ok(cc, "m10a_typeof2.c",
                   "int f(void) {\n"
                   "    int v = 1;\n"
                   "    const int * const p = &v;\n"
                   "    return *(typeof_unqual(p))p + "
                   "(int)sizeof(typeof_unqual(p));\n"
                   "}\n"),
          "typeof_unqual works in casts and sizeof");
    check(cc_error_count(cc) == 0, "typeof cast/sizeof source is clean");
    cc_free(cc);

    /* ---- C23 auto type inference ---- */
    cc = make_cc();
    check(parse_ok(cc, "m10a_auto.c",
                   "#include <stddef.h>\n"
                   "struct S { int a; int b; };\n"
                   "static auto g = 42;\n"
                   "auto gd = 2.5;\n"
                   "int fact(int n) { return n < 2 ? 1 : n * fact(n - 1); }\n"
                   "int f(void) {\n"
                   "    int arr[4] = { 1, 2, 3, 4 }; int n = 3;\n"
                   "    auto a = n + 1;\n"
                   "    auto b = 5LL;\n"
                   "    auto c = 2.5;\n"
                   "    auto d = (bool)1;\n"
                   "    auto np = nullptr;\n"
                   "    auto str = \"hi\";\n"
                   "    auto ap = arr;\n"
                   "    auto fp = fact;\n"
                   "    auto sv = (struct S){ 1, 2 };\n"
                   "    const auto ca = 3;\n"
                   "    auto br = { 42 };\n"
                   "    for (auto i = 0; i < 3; i++) n += i;\n"
                   "    auto int legacy = 1;\n"
                   "    return a + (int)b + (int)c + d + (np == 0) + str[0] + "
                   "ap[0] + fp(3) + sv.b + ca + br + n + legacy;\n"
                   "}\n"),
          "auto inference parses at file/block scope and in for-init");
    check(cc_error_count(cc) == 0, "auto inference source is clean");
    s = cc_find_global(cc, "g");
    check(s && s->type->kind == TY_INT && s->is_static,
          "static auto g infers int");
    v = eval_init(cc, s, &good);
    check(good && v == 42, "static auto g initializes to 42");
    s = cc_find_global(cc, "gd");
    check(s && s->type->kind == TY_DOUBLE, "auto gd infers double");
    fn = cc_find_global(cc, "f");
    s = fn ? find_local(fn, "a") : NULL;
    check(s && s->type->kind == TY_INT, "auto a = n + 1 infers int");
    s = fn ? find_local(fn, "b") : NULL;
    check(s && s->type->kind == TY_LLONG, "auto b = 5LL infers long long");
    s = fn ? find_local(fn, "c") : NULL;
    check(s && s->type->kind == TY_DOUBLE, "auto c infers double");
    s = fn ? find_local(fn, "d") : NULL;
    check(s && s->type->kind == TY_BOOL, "auto d infers bool");
    s = fn ? find_local(fn, "np") : NULL;
    check(s && s->type->kind == TY_NULLPTR, "auto np infers nullptr_t");
    s = fn ? find_local(fn, "str") : NULL;
    check(s && s->type->kind == TY_PTR && s->type->base->kind == TY_CHAR,
          "auto str decays char[] to char *");
    s = fn ? find_local(fn, "ap") : NULL;
    check(s && s->type->kind == TY_PTR && s->type->base->kind == TY_INT,
          "auto ap decays int[4] to int *");
    s = fn ? find_local(fn, "fp") : NULL;
    check(s && s->type->kind == TY_PTR && s->type->base->kind == TY_FUNC,
          "auto fp infers a function pointer");
    s = fn ? find_local(fn, "sv") : NULL;
    check(s && s->type->kind == TY_STRUCT && s->type->size == 8,
          "auto sv keeps struct S by value");
    s = fn ? find_local(fn, "ca") : NULL;
    check(s && s->type->kind == TY_INT && s->type->is_const,
          "const auto ca applies const after inference");
    s = fn ? find_local(fn, "br") : NULL;
    check(s && s->type->kind == TY_INT, "auto br = { 42 } infers int");
    v = eval_init(cc, s, &good);
    check(good && v == 42, "single-element braced auto keeps its value");
    s = fn ? find_local(fn, "i") : NULL;
    check(s && s->type->kind == TY_INT, "for (auto i = 0; ...) infers int");
    s = fn ? find_local(fn, "legacy") : NULL;
    check(s && s->type->kind == TY_INT,
          "legacy auto int x = 1 still works");
    cc_free(cc);

    /* auto diagnostics. */
    cc = make_cc();
    check(!parse_ok(cc, "m10a_auto_bad1.c",
                    "int f(void) { int x = 1; auto a; return x; }\n"),
          "auto without an initializer is rejected");
    check(strstr(g_diag, "requires an initializer") != NULL,
          "missing auto initializer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_auto_bad2.c",
                    "int f(void) { auto a = {}; return 0; }\n"),
          "auto with an empty initializer is rejected");
    check(strstr(g_diag, "empty initializer") != NULL,
          "empty auto initializer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_auto_bad3.c",
                    "int f(void) { auto a = { 1, 2 }; return 0; }\n"),
          "auto with a multi-element brace list is rejected");
    check(strstr(g_diag, "single-element") != NULL,
          "multi-element auto initializer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_auto_bad4.c",
                    "int f(void) { int x = 1; auto *p = &x; return 0; }\n"),
          "auto with a pointer declarator is rejected");
    check(strstr(g_diag, "pointer, array or function declarator") != NULL,
          "pointer auto declarator diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_auto_bad5.c", "void f(auto x);\n"),
          "auto function parameter is rejected");
    check(strstr(g_diag, "function parameter") != NULL,
          "auto parameter diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_auto_bad6.c",
                    "int f(void) { auto a = 1, b = 2; return a + b; }\n"),
          "auto with multiple declarators is rejected");
    check(strstr(g_diag, "multiple declarators") != NULL,
          "multiple auto declarator diagnostic");
    cc_free(cc);

    /* ---- C23 fixed underlying type enums ---- */
    cc = make_cc();
    check(parse_ok(cc, "m10a_enum.c",
                   "#include <stdint.h>\n"
                   "enum B : bool { B0 = 0, B1 = 1 };\n"
                   "enum I8 : int8_t { I8_MIN = -128, I8_MAX = 127 };\n"
                   "enum U8 : uint8_t { U8_MAX = 255 };\n"
                   "enum I16 : int16_t { I16_MIN = -32768, I16_MAX = 32767 };\n"
                   "enum U16 : uint16_t { U16_MAX = 65535 };\n"
                   "enum I32 : int32_t { I32_MIN = -2147483647 - 1, "
                   "I32_MAX = 2147483647 };\n"
                   "enum U32 : uint32_t { U32_MAX = 4294967295U };\n"
                   "enum I64 : int64_t { I64_BIG = 1LL << 50, "
                   "I64_NEG = -100000000000LL };\n"
                   "enum U64 : uint64_t { U64_BIG = 1ULL << 50, "
                   "U64_MAX = 18446744073709551615ULL };\n"
                   "enum Fwd : uint8_t;\n"
                   "enum Fwd { FWD_A = 7 };\n"
                   "enum : uint16_t { ANON = 9 };\n"
                   "int sb = sizeof(enum B);\n"
                   "int si8 = sizeof(enum I8);\n"
                   "int su16 = sizeof(enum U16);\n"
                   "int si64 = sizeof(enum I64);\n"
                   "int su64 = sizeof(enum U64);\n"
                   "int ab = _Alignof(enum B);\n"
                   "int au16 = _Alignof(enum U16);\n"
                   "int64_t gneg = I64_NEG;\n"
                   "uint64_t gbig = U64_BIG;\n"
                   "_Static_assert(I64_BIG == (1LL << 50), \"i64\");\n"
                   "_Static_assert(U32_MAX == 4294967295U, \"u32\");\n"
                   "_Static_assert(sizeof(enum U64) == 8, \"u64\");\n"),
          "fixed-underlying enums parse with 64-bit enumerators");
    check(cc_error_count(cc) == 0, "fixed enum source is clean");
    tg = cc_find_tag(cc, "B");
    check(tg && tg->size == 1 && tg->align == 1 && tg->has_fixed_under &&
              tg->enum_under && tg->enum_under->kind == TY_BOOL,
          "enum B : bool is 1 byte with bool underlying");
    tg = cc_find_tag(cc, "I8");
    check(tg && tg->size == 1 && !tg->is_unsigned && tg->has_fixed_under,
          "enum I8 : int8_t is a signed 1-byte enum");
    tg = cc_find_tag(cc, "U8");
    check(tg && tg->size == 1 && tg->is_unsigned,
          "enum U8 : uint8_t is an unsigned 1-byte enum");
    tg = cc_find_tag(cc, "I16");
    check(tg && tg->size == 2 && tg->align == 2 && !tg->is_unsigned,
          "enum I16 : int16_t is signed 2 bytes");
    tg = cc_find_tag(cc, "U16");
    check(tg && tg->size == 2 && tg->align == 2 && tg->is_unsigned,
          "enum U16 : uint16_t is unsigned 2 bytes");
    tg = cc_find_tag(cc, "I32");
    check(tg && tg->size == 4 && !tg->is_unsigned, "enum I32 is 4 bytes");
    tg = cc_find_tag(cc, "U32");
    check(tg && tg->size == 4 && tg->is_unsigned, "enum U32 is unsigned");
    tg = cc_find_tag(cc, "I64");
    check(tg && tg->size == 8 && tg->align == 4 && !tg->is_unsigned,
          "enum I64 : int64_t is 8 bytes, align 4");
    tg = cc_find_tag(cc, "U64");
    check(tg && tg->size == 8 && tg->align == 4 && tg->is_unsigned,
          "enum U64 : uint64_t is 8 bytes, unsigned");
    tg = cc_find_tag(cc, "Fwd");
    check(tg && tg->size == 1 && tg->align == 1 && tg->has_fixed_under &&
              tg->enum_defined,
          "forward enum Fwd : uint8_t is complete and then definable");
    s = cc_find_global(cc, "ANON");
    check(s && s->kind == SYM_ENUM_CONST && s->enum_val == 9 &&
              s->type && s->type->kind == TY_ENUM && s->type->size == 2,
          "unnamed enum : uint16_t constants use the 2-byte enum type");
    s = cc_find_global(cc, "I8_MIN");
    check(s && s->kind == SYM_ENUM_CONST && s->enum_val == -128,
          "int8_t enum keeps -128 exactly");
    s = cc_find_global(cc, "I64_BIG");
    check(s && s->kind == SYM_ENUM_CONST &&
              s->enum_val == (int64_t)(1LL << 50),
          "int64_t enum keeps 1 << 50 exactly");
    s = cc_find_global(cc, "I64_NEG");
    check(s && s->kind == SYM_ENUM_CONST &&
              s->enum_val == -100000000000LL,
          "int64_t enum keeps -100000000000 exactly");
    s = cc_find_global(cc, "U64_BIG");
    check(s && s->kind == SYM_ENUM_CONST &&
              (uint64_t)s->enum_val == (1ULL << 50) &&
              s->type->is_unsigned,
          "uint64_t enum keeps 1ULL << 50 with unsigned type");
    s = cc_find_global(cc, "U64_MAX");
    check(s && s->kind == SYM_ENUM_CONST &&
              (uint64_t)s->enum_val == ~(uint64_t)0 &&
              s->type->is_unsigned,
          "uint64_t enum keeps 0xFFFFFFFFFFFFFFFF exactly");
    v = eval_init(cc, cc_find_global(cc, "sb"), &good);
    check(good && v == 1, "sizeof(enum : bool) == 1");
    v = eval_init(cc, cc_find_global(cc, "si8"), &good);
    check(good && v == 1, "sizeof(enum : int8_t) == 1");
    v = eval_init(cc, cc_find_global(cc, "su16"), &good);
    check(good && v == 2, "sizeof(enum : uint16_t) == 2");
    v = eval_init(cc, cc_find_global(cc, "si64"), &good);
    check(good && v == 8, "sizeof(enum : int64_t) == 8");
    v = eval_init(cc, cc_find_global(cc, "su64"), &good);
    check(good && v == 8, "sizeof(enum : uint64_t) == 8");
    v = eval_init(cc, cc_find_global(cc, "ab"), &good);
    check(good && v == 1, "alignof(enum : bool) == 1");
    v = eval_init(cc, cc_find_global(cc, "au16"), &good);
    check(good && v == 2, "alignof(enum : uint16_t) == 2");
    v = eval_init(cc, cc_find_global(cc, "gneg"), &good);
    check(good && v == -100000000000LL,
          "64-bit enum constant folds into an int64_t initializer");
    v = eval_init(cc, cc_find_global(cc, "gbig"), &good);
    check(good && (uint64_t)v == (1ULL << 50),
          "64-bit enum constant folds into a uint64_t initializer");
    cc_free(cc);

    /* Range, overflow and mismatch diagnostics. */
    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad1.c",
                    "#include <stdint.h>\n"
                    "enum E : uint8_t { EA = 256 };\n"),
          "uint8_t enumerator 256 is rejected");
    check(strstr(g_diag, "out of range") != NULL,
          "uint8_t range diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad2.c",
                    "#include <stdint.h>\n"
                    "enum E : int8_t { EA = -129 };\n"),
          "int8_t enumerator -129 is rejected");
    check(strstr(g_diag, "out of range") != NULL,
          "int8_t range diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad3.c",
                    "enum E : bool { EA = 2 };\n"),
          "bool enumerator 2 is rejected");
    check(strstr(g_diag, "out of range") != NULL,
          "bool range diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad4.c",
                    "#include <stdint.h>\n"
                    "enum E : uint64_t { EA = -1 };\n"),
          "negative uint64_t enumerator is rejected");
    check(strstr(g_diag, "out of range") != NULL,
          "uint64_t negative range diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad5.c",
                    "#include <stdint.h>\n"
                    "enum E : int64_t { EA = 9223372036854775807LL, EB };\n"),
          "auto-increment past INT64_MAX is rejected");
    check(strstr(g_diag, "overflow") != NULL,
          "enumerator auto-increment overflow diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad6.c",
                    "#include <stdint.h>\n"
                    "enum E : uint8_t;\n"
                    "enum E : uint16_t { EA = 1 };\n"),
          "conflicting fixed underlying type redeclaration is rejected");
    check(strstr(g_diag, "does not match") != NULL,
          "underlying type mismatch diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad7.c",
                    "enum E : float { EA = 1 };\n"),
          "float enum underlying type is rejected");
    check(strstr(g_diag, "standard integer type") != NULL,
          "float underlying diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad8.c",
                    "enum E : int * { EA = 0 };\n"),
          "pointer enum underlying type is rejected");
    check(strstr(g_diag, "standard integer type") != NULL,
          "pointer underlying diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad9.c",
                    "struct S { int x; };\n"
                    "enum E : struct S { EA = 0 };\n"),
          "struct enum underlying type is rejected");
    check(strstr(g_diag, "standard integer type") != NULL,
          "struct underlying diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10a_enum_bad10.c",
                    "enum A : int { AA = 1 };\n"
                    "enum B : enum A { BA = 1 };\n"),
          "enum enum underlying type is rejected");
    check(strstr(g_diag, "standard integer type") != NULL,
          "enum underlying diagnostic");
    cc_free(cc);

    /* 64-bit enumerators participate in constant expressions and switch. */
    cc = make_cc();
    check(parse_ok(cc, "m10a_enum_expr.c",
                   "#include <stdint.h>\n"
                   "enum I64 : int64_t { IB = 1LL << 50, IN = -100000000000LL };\n"
                   "int64_t add(void) { return IB + IN; }\n"
                   "int cmp(void) { return IN < 0 && IB > 0; }\n"
                   "int sw(int64_t v) { switch (v) { case IB: return 1; "
                   "default: return 0; } }\n"),
          "64-bit enum constants work in arithmetic, comparison and switch");
    check(cc_error_count(cc) == 0, "64-bit enum expression source is clean");
    cc_free(cc);
}

/* ------------------------------------------------------------------ */
/* Milestone M10b: ISO C23 constexpr objects and the compile-time     */
/* constant evaluator.                                                */
/* ------------------------------------------------------------------ */

static int64_t ce_int_at(Sym *s, int off, int *ok)
{
    int64_t v = 0;
    int n;
    int i;

    *ok = 0;
    if (!s || !s->ce_data || !s->type)
        return 0;
    n = (s->type->kind == TY_PTR || s->type->kind == TY_NULLPTR)
            ? 4 : s->type->size;
    if (n < 1 || n > 8 || off < 0 || off + n > s->ce_size)
        return 0;
    for (i = 0; i < n; i++)
        v |= ((int64_t)(unsigned char)s->ce_data[off + i]) << (8 * i);
    if (s->type->kind != TY_PTR && s->type->kind != TY_NULLPTR &&
        s->type->kind != TY_BOOL && !s->type->is_unsigned && n < 8 &&
        (v & ((int64_t)1 << (n * 8 - 1))) != 0)
        v |= ~((int64_t)(((uint64_t)1 << (n * 8)) - 1));
    *ok = 1;
    return v;
}

/* Raw integer read at an explicit offset/size inside an aggregate image. */
static int64_t ce_field(Sym *s, int off, int n, int is_signed, int *ok)
{
    uint64_t v = 0;
    int i;

    *ok = 0;
    if (!s || !s->ce_data || n < 1 || n > 8 ||
        off < 0 || off + n > s->ce_size)
        return 0;
    for (i = 0; i < n; i++)
        v |= ((uint64_t)(unsigned char)s->ce_data[off + i]) << (8 * i);
    if (is_signed && n < 8 && (v & ((uint64_t)1 << (n * 8 - 1))) != 0)
        v |= ~(((uint64_t)1 << (n * 8)) - 1);
    *ok = 1;
    return (int64_t)v;
}

static double ce_fp(Sym *s, int *ok)
{
    union {
        unsigned int u;
        float f;
    } f;
    union {
        uint64_t u;
        double d;
    } d;
    int i;

    *ok = 0;
    if (!s || !s->ce_data || !s->type || !cc_is_float(s->type))
        return 0.0;
    if (s->type->kind == TY_FLOAT) {
        if (s->ce_size < 4)
            return 0.0;
        f.u = 0;
        for (i = 0; i < 4; i++)
            f.u |= (unsigned int)(unsigned char)s->ce_data[i] << (8 * i);
        *ok = 1;
        return (double)f.f;
    }
    if (s->ce_size < 8)
        return 0.0;
    d.u = 0;
    for (i = 0; i < 8; i++)
        d.u |= (uint64_t)(unsigned char)s->ce_data[i] << (8 * i);
    *ok = 1;
    return d.d;
}

static void test_m10b_constexpr(void)
{
    CcState *cc;
    Sym *s;
    Sym *q;
    Sym *fn;
    int ok;
    int64_t v;

    printf("[test] C23 constexpr objects and compile-time evaluation (M10b)\n");
    cc = make_cc();
    check(parse_ok(cc, "m10b_ce.c",
                   "#include <stddef.h>\n"
                   "#include <stdint.h>\n"
                   "#include <uchar.h>\n"
                   "constexpr int N = 10;\n"
                   "static constexpr int SN = 4;\n"
                   "constexpr unsigned U = 4000000000u;\n"
                   "constexpr long long LL = -5000000000LL;\n"
                   "constexpr bool B = true;\n"
                   "constexpr float F = 1.5f;\n"
                   "constexpr double PI = 3.141592653589793;\n"
                   "constexpr auto AI = 42;\n"
                   "static constexpr auto AD = 3.5;\n"
                   "constexpr int *NP = nullptr;\n"
                   "constexpr void *ZP = (void *)0;\n"
                   "constexpr nullptr_t NPT = nullptr;\n"
                   "constexpr int *NP2 = NP;\n"
                   "struct Pt { int x; int y; };\n"
                   "constexpr struct Pt P = { 3, 4 };\n"
                   "constexpr struct Pt Q = P;\n"
                   "constexpr int ARR[3] = { 5, 6, 7 };\n"
                   "constexpr char MSG[] = \"hi\";\n"
                   "constexpr char16_t UMSG[] = u\"AB\";\n"
                   "struct Inner { int val; };\n"
                   "struct Table { struct Inner inner; int arr[2]; };\n"
                   "struct Cfg { int n; struct Table table[3]; };\n"
                   "constexpr struct Cfg CFG = {\n"
                   "    .n = 2,\n"
                   "    .table = { [1] = { .inner = { .val = 9 },\n"
                   "                       .arr = { 1, 2 } } }\n"
                   "};\n"
                   "static_assert(CFG.table[1].inner.val == 9, \"nested\");\n"
                   "static_assert(CFG.table[2].inner.val == 0, \"zero\");\n"
                   "struct BF { unsigned a:3; unsigned b:5; int c:6; };\n"
                   "constexpr struct BF BFV = { 5, 17, -2 };\n"
                   "static_assert(BFV.a == 5 && BFV.b == 17 && BFV.c == -2, "
                   "\"bf\");\n"
                   "struct Anon { int k; union { int u;\n"
                   "    struct { short lo; short hi; }; }; };\n"
                   "constexpr struct Anon AV = { 1, { .u = 0x00070008 } };\n"
                   "static_assert(AV.lo == 8 && AV.hi == 7, \"anon\");\n"
                   "constexpr int Z = {};\n"
                   "constexpr struct Pt EZ = {};\n"
                   "constexpr double SUM = PI + 1.25;\n"
                   "constexpr float FF = (float)PI;\n"
                   "static_assert(PI > 3.14 && PI < 3.15, \"pi\");\n"
                   "static_assert((int)PI == 3, \"fp cast\");\n"
                   "static_assert(SUM > 4.39 && SUM < 4.40, \"fp add\");\n"
                   "static_assert(FF > 3.14 && FF < 3.15, \"fp float\");\n"
                   "static_assert(MSG[0] == 'h' && MSG[2] == 0, \"str\");\n"
                   "static_assert(UMSG[0] == 'A' && UMSG[2] == 0, \"u16\");\n"
                   "static_assert(N == 10 && SN == 4 && U == 4000000000u, "
                   "\"scalars\");\n"
                   "static_assert(ARR[2] == 7 && P.y + Q.x == 7, \"agg\");\n"
                   "static_assert(Z == 0 && EZ.x == 0 && NP2 == nullptr, "
                   "\"zero/null\");\n"
                   "constexpr int CASEV = 2;\n"
                   "constexpr int ALIGNV = 16;\n"
                   "alignas(ALIGNV) int aligned_obj;\n"
                   "enum { EN = N + 1 };\n"
                   "int BUF[N];\n"
                   "int f(int i)\n"
                   "{\n"
                   "    constexpr int M = 5;\n"
                   "    static constexpr int SM = 6;\n"
                   "    register constexpr int RV = 3;\n"
                   "    constexpr auto LA = 7;\n"
                   "    constexpr int SEA[] = { 8, 9 };\n"
                   "    constexpr struct Pt LP = { 1, 2 };\n"
                   "    constexpr struct Pt LQ = LP;\n"
                   "    int LB[M];\n"
                   "    static_assert(M == 5 && SM == 6 && RV == 3, \"locals\");\n"
                   "    static_assert(LA == 7 && SEA[1] == 9, \"local agg\");\n"
                   "    static_assert(LQ.y == 2 && sizeof(LB) == 20, \"copy\");\n"
                   "    switch (i) {\n"
                   "    case CASEV: return M + SM;\n"
                   "    default: return SEA[0];\n"
                   "    }\n"
                   "}\n"),
          "constexpr objects parse in every C23 constant-expression context");
    check(cc_error_count(cc) == 0, "constexpr source is diagnostic-free");

    s = cc_find_global(cc, "N");
    check(s && s->is_constexpr && s->type->is_const && s->type->kind == TY_INT,
          "constexpr int N is an is_constexpr const int");
    check(s && s->ce_data && s->ce_size == 4, "N has a 4-byte ce_data image");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 10, "N ce_data holds 10");

    s = cc_find_global(cc, "SN");
    check(s && s->is_constexpr && s->is_static && s->type->is_const,
          "static constexpr int is static and const");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 4, "SN ce_data holds 4");

    s = cc_find_global(cc, "U");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 4000000000LL, "unsigned constexpr value is exact");

    s = cc_find_global(cc, "LL");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == -5000000000LL, "long long constexpr value is exact");

    s = cc_find_global(cc, "B");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 1, "constexpr bool normalizes to 1");

    s = cc_find_global(cc, "F");
    check(s && s->type->kind == TY_FLOAT && s->ce_size == 4,
          "constexpr float uses a 4-byte binary32 image");
    {
        double d = ce_fp(s, &ok);
        check(ok && fp_close(d, 1.5, 1e-6), "constexpr float value is 1.5");
    }

    s = cc_find_global(cc, "PI");
    check(s && s->type->kind == TY_DOUBLE && s->ce_size == 8,
          "constexpr double uses an 8-byte binary64 image");
    {
        double d = ce_fp(s, &ok);
        check(ok && fp_close(d, 3.141592653589793, 1e-12),
              "constexpr double PI is exact");
    }

    s = cc_find_global(cc, "AI");
    v = ce_int_at(s, 0, &ok);
    check(s && s->is_constexpr && s->type->is_const && ok && v == 42,
          "constexpr auto infers const int");
    s = cc_find_global(cc, "AD");
    {
        double d = ce_fp(s, &ok);
        check(ok && fp_close(d, 3.5, 1e-12), "static constexpr auto infers "
                                            "const double");
    }

    s = cc_find_global(cc, "NP");
    check(s && s->type->kind == TY_PTR && s->type->is_const,
          "constexpr int *NP is a const pointer");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 0, "null constexpr pointer materializes four zero bytes");
    s = cc_find_global(cc, "ZP");
    check(s && s->type->kind == TY_PTR && !s->type->base->is_const,
          "constexpr void * keeps a void pointee");
    s = cc_find_global(cc, "NPT");
    check(s && s->type->kind == TY_NULLPTR, "constexpr nullptr_t object");
    s = cc_find_global(cc, "NP2");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 0, "constexpr pointer copy from a null pointer is null");

    s = cc_find_global(cc, "P");
    check(s && s->type->kind == TY_STRUCT && s->ce_size == 8,
          "constexpr struct Pt has an 8-byte image");
    v = ce_field(s, 0, 4, 1, &ok);
    check(ok && v == 3, "P.x materialized first");
    v = ce_field(s, 4, 4, 1, &ok);
    check(ok && v == 4, "P.y materialized second");
    q = cc_find_global(cc, "Q");
    check(q && q->ce_size == 8 && q->ce_data && s->ce_data &&
              memcmp(q->ce_data, s->ce_data, 8) == 0,
          "constexpr struct copy reproduces the source image");

    s = cc_find_global(cc, "ARR");
    check(s && s->ce_size == 12, "constexpr int[3] has a 12-byte image");
    v = ce_field(s, 8, 4, 1, &ok);
    check(ok && v == 7, "constexpr array element materialized");

    s = cc_find_global(cc, "MSG");
    check(s && s->type->kind == TY_ARRAY && s->type->base->is_const &&
              s->type->array_len == 3 && s->ce_size == 3,
          "constexpr char[] string is const char[3]");
    check(s && s->ce_data && s->ce_data[0] == 'h' && s->ce_data[1] == 'i' &&
              s->ce_data[2] == 0,
          "string bytes and terminator materialized");

    s = cc_find_global(cc, "UMSG");
    check(s && s->type->kind == TY_ARRAY && s->type->base->size == 2 &&
              s->type->array_len == 3 && s->ce_size == 6,
          "constexpr char16_t[] from u\"AB\" is three 2-byte elements");
    check(s && s->ce_data && s->ce_data[0] == 'A' && s->ce_data[1] == 0 &&
              s->ce_data[2] == 'B' && s->ce_data[3] == 0 &&
              s->ce_data[4] == 0 && s->ce_data[5] == 0,
          "UTF-16 code units materialized little-endian");

    s = cc_find_global(cc, "CFG");
    check(s && s->ce_size == 40, "nested constexpr Cfg has a 40-byte image");
    v = ce_field(s, 16, 4, 1, &ok);
    check(ok && v == 9, "designated nested table member materialized");
    v = ce_field(s, 28, 4, 1, &ok);
    check(ok && v == 0, "omitted nested aggregate is zero-filled");

    s = cc_find_global(cc, "BFV");
    check(s && s->is_constexpr && s->ce_data &&
              s->ce_size == cc_type_size(s->type),
          "bit-field constexpr object has a full image");
    check(member_offset(s ? s->type : NULL, "a") == 0,
          "bit-field storage unit starts at offset 0");

    s = cc_find_global(cc, "AV");
    v = ce_field(s, 4, 2, 1, &ok);
    check(ok && v == 8, "anonymous union/struct member lo materialized");

    s = cc_find_global(cc, "Z");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 0, "constexpr int Z = {} is zero");
    s = cc_find_global(cc, "EZ");
    check(s && s->ce_size == 8 && s->ce_data[0] == 0 && s->ce_data[7] == 0,
          "constexpr struct EZ = {} is zero-filled");

    s = cc_find_global(cc, "CASEV");
    v = ce_int_at(s, 0, &ok);
    check(ok && v == 2, "constexpr case label value");
    s = cc_find_global(cc, "EN");
    check(s && s->kind == SYM_ENUM_CONST && s->enum_val == 11,
          "constexpr value drives an enum enumerator");
    s = cc_find_global(cc, "BUF");
    check(s && s->type->kind == TY_ARRAY && s->type->array_len == 10,
          "constexpr value drives an array bound");
    s = cc_find_global(cc, "aligned_obj");
    check(s && s->explicit_align == 16,
          "constexpr value drives alignas(ALIGNV)");

    fn = cc_find_global(cc, "f");
    check(fn && fn->kind == SYM_FUNC, "constexpr function body parsed");
    s = fn ? find_local(fn, "M") : NULL;
    check(s && s->is_constexpr && s->type->is_const && s->ce_size == 4,
          "automatic block-scope constexpr has an image");
    v = s ? ce_int_at(s, 0, &ok) : 0;
    check(s && ok && v == 5, "automatic block-scope constexpr value is 5");
    s = fn ? find_local(fn, "SM") : NULL;
    check(s && s->is_static && s->is_constexpr, "static block-scope "
                                                "constexpr is static");
    v = s ? ce_int_at(s, 0, &ok) : 0;
    check(s && ok && v == 6, "static block-scope constexpr value is 6");
    s = fn ? find_local(fn, "LA") : NULL;
    v = s ? ce_int_at(s, 0, &ok) : 0;
    check(s && s->type->is_const && ok && v == 7,
          "block-scope constexpr auto infers const int");
    s = fn ? find_local(fn, "SEA") : NULL;
    check(s && s->type->kind == TY_ARRAY && s->type->array_len == 2 &&
              s->ce_size == 8, "block-scope constexpr array has an image");
    v = s ? ce_field(s, 4, 4, 1, &ok) : 0;
    check(s && ok && v == 9, "block-scope constexpr array element");
    s = fn ? find_local(fn, "LP") : NULL;
    q = fn ? find_local(fn, "LQ") : NULL;
    check(s && q && s->ce_size == 8 && q->ce_size == 8 &&
              memcmp(s->ce_data, q->ce_data, 8) == 0,
          "block-scope constexpr struct copy reproduces the image");
    cc_free(cc);

    /* ---- diagnostics ---- */
    cc = make_cc();
    check(!parse_ok(cc, "m10b_missing.c",
                    "constexpr int x;\n"),
          "constexpr without an initializer is rejected");
    check(strstr(g_diag, "requires an initializer") != NULL,
          "missing-initializer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_nonconst.c",
                    "int g;\n"
                    "constexpr int x = g;\n"),
          "constexpr from a non-constexpr variable is rejected");
    check(strstr(g_diag, "not a constant expression") != NULL,
          "non-constant-initializer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_call.c",
                    "int f(void);\n"
                    "constexpr int x = f();\n"),
          "constexpr from a function call is rejected");
    check(strstr(g_diag, "not a constant expression") != NULL,
          "function-call initializer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_mutate.c",
                    "constexpr int N = 1;\n"
                    "int f(void) { N = 2; return N; }\n"),
          "assigning to a constexpr object is rejected");
    check(strstr(g_diag, "not a modifiable lvalue") != NULL,
          "constexpr assignment diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_mutate_member.c",
                    "struct P { int x; };\n"
                    "constexpr struct P p = { 1 };\n"
                    "int f(void) { p.x = 2; return 0; }\n"),
          "assigning to a constexpr struct member is rejected");
    check(strstr(g_diag, "not a modifiable lvalue") != NULL,
          "constexpr member assignment diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_mutate_str.c",
                    "constexpr char s[] = \"hi\";\n"
                    "int f(void) { s[0] = 'x'; return 0; }\n"),
          "assigning to a constexpr string element is rejected");
    check(strstr(g_diag, "not a modifiable lvalue") != NULL,
          "constexpr array element assignment diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_range1.c",
                    "constexpr signed char c = 200;\n"),
          "out-of-range constexpr signed char is rejected");
    check(strstr(g_diag, "not representable") != NULL,
          "signed-char representability diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_range2.c",
                    "constexpr unsigned char u = -1;\n"),
          "out-of-range constexpr unsigned char is rejected");
    check(strstr(g_diag, "not representable") != NULL,
          "unsigned-char representability diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_range3.c",
                    "constexpr int x = 3000000000u;\n"),
          "unsigned value outside signed int is rejected");
    check(strstr(g_diag, "not representable") != NULL,
          "signed-int representability diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_ptr.c",
                    "int g;\n"
                    "constexpr int *p = &g;\n"),
          "non-null constexpr pointer is rejected");
    check(strstr(g_diag, "null pointer constant") != NULL,
          "non-null pointer diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_func.c",
                    "constexpr int f(void) { return 1; }\n"),
          "constexpr function is rejected");
    check(strstr(g_diag, "constexpr cannot be applied to a function") != NULL,
          "constexpr function diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_extern.c",
                    "extern constexpr int x = 1;\n"),
          "constexpr combined with extern is rejected");
    check(strstr(g_diag, "constexpr cannot be combined with extern") != NULL,
          "constexpr extern diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_typedef.c",
                    "typedef constexpr int T;\n"),
          "constexpr combined with typedef is rejected");
    check(strstr(g_diag, "constexpr cannot be combined with typedef") != NULL,
          "constexpr typedef diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_tls.c",
                    "constexpr thread_local int x = 1;\n"),
          "constexpr combined with thread_local is rejected");
    check(strstr(g_diag, "_Thread_local") != NULL,
          "constexpr thread_local diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_atomic.c",
                    "constexpr _Atomic int x = 1;\n"),
          "constexpr on an _Atomic type is rejected");
    check(strstr(g_diag, "_Atomic") != NULL,
          "constexpr _Atomic diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10b_vla.c",
                    "int n;\n"
                    "void f(void) { constexpr int a[n]; }\n"),
          "constexpr on a VLA type is rejected");
    check(strstr(g_diag, "variable-length array") != NULL,
          "constexpr VLA diagnostic");
    cc_free(cc);

    /* An out-of-bounds constexpr subobject read is diagnosed. */
    cc = make_cc();
    check(!parse_ok(cc, "m10b_oob.c",
                    "constexpr int a[2] = { 1, 2 };\n"
                    "static_assert(a[2] == 0, \"oob\");\n"),
          "out-of-bounds constexpr array subscript is rejected");
    check(strstr(g_diag, "out of bounds") != NULL,
          "constexpr bounds diagnostic");
    cc_free(cc);
}

static void test_m10c_bitint(void)
{
    CcState *cc = make_cc();

    printf("[test] C23 _BitInt(N), BITINT_MAXWIDTH and wb/uwb literals (M10c)\n");

    check(parse_ok(cc, "m10c_size.c",
        "#include <limits.h>\n"
        "static_assert(BITINT_MAXWIDTH == 256, \"width\");\n"
        "static_assert(sizeof(_BitInt(2)) == 1, \"s2\");\n"
        "static_assert(_Alignof(_BitInt(2)) == 1, \"a2\");\n"
        "static_assert(sizeof(unsigned _BitInt(1)) == 1, \"s1\");\n"
        "static_assert(_Alignof(unsigned _BitInt(1)) == 1, \"a1\");\n"
        "static_assert(sizeof(_BitInt(5)) == 1, \"s5\");\n"
        "static_assert(sizeof(_BitInt(12)) == 2, \"s12\");\n"
        "static_assert(_Alignof(_BitInt(12)) == 2, \"a12\");\n"
        "static_assert(sizeof(_BitInt(24)) == 4, \"s24\");\n"
        "static_assert(sizeof(_BitInt(48)) == 8, \"s48\");\n"
        "static_assert(_Alignof(_BitInt(48)) == 4, \"a48\");\n"
        "static_assert(sizeof(_BitInt(64)) == 8, \"s64\");\n"
        "static_assert(sizeof(_BitInt(65)) == 12, \"s65\");\n"
        "static_assert(sizeof(_BitInt(128)) == 16, \"s128\");\n"
        "static_assert(_Alignof(_BitInt(128)) == 4, \"a128\");\n"
        "static_assert(sizeof(_BitInt(256)) == 32, \"s256\");\n"
        "int main(void) { return 0; }\n"),
        "M10c _BitInt size/align and BITINT_MAXWIDTH");
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m10c_gen.c",
        "static_assert(_Generic((_BitInt(5))1 + (_BitInt(5))2,\n"
        "                       _BitInt(5): 1, int: 2, default: 0) == 1,\n"
        "              \"no promotion\");\n"
        "static_assert(_Generic((_BitInt(32))0, int: 1, default: 0) == 0,\n"
        "              \"distinct int\");\n"
        "static_assert(_Generic((_BitInt(8))0, signed char: 1,\n"
        "                       default: 0) == 0, \"distinct schar\");\n"
        "static_assert(_Generic((_BitInt(12))0, _BitInt(16): 1,\n"
        "                       default: 0) == 0, \"distinct width\");\n"
        "static_assert(_Generic((unsigned _BitInt(5))0,\n"
        "                       _BitInt(5): 1, default: 0) == 0,\n"
        "              \"distinct signedness\");\n"
        "static_assert(_Generic(0uwb, unsigned _BitInt(1): 1,\n"
        "                       default: 0) == 1, \"0uwb\");\n"
        "static_assert(_Generic(5uwb, unsigned _BitInt(3): 1,\n"
        "                       default: 0) == 1, \"5uwb\");\n"
        "static_assert(_Generic(255uwb, unsigned _BitInt(8): 1,\n"
        "                       default: 0) == 1, \"255uwb\");\n"
        "static_assert(_Generic(5wb, _BitInt(4): 1, default: 0) == 1,\n"
        "              \"5wb\");\n"
        "static_assert(_Generic(127wb, _BitInt(8): 1, default: 0) == 1,\n"
        "              \"127wb\");\n"
        "static_assert(5wb == 5 && 5uwb == 5, \"literal values\");\n"
        "static_assert(_Generic(0x10000000000000000uwb,\n"
        "                       unsigned _BitInt(65): 1, default: 0) == 1,\n"
        "              \"wide literal\");\n"
        "int main(void) { return 0; }\n"),
        "M10c _Generic distinctness and wb/uwb literal typing");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10c_bad1.c", "_BitInt(1) x;\n"),
          "signed _BitInt(1) is rejected");
    check(strstr(g_diag, "_BitInt") != NULL, "signed width diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10c_bad2.c", "unsigned _BitInt(0) x;\n"),
          "unsigned _BitInt(0) is rejected");
    check(strstr(g_diag, "unsigned _BitInt") != NULL,
          "unsigned width diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10c_bad3.c", "_BitInt(257) x;\n"),
          "_BitInt(257) is rejected");
    check(strstr(g_diag, "between 2 and 256") != NULL,
          "too-wide diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10c_bad4.c", "_BitInt(-4) x;\n"),
          "_BitInt(-4) is rejected");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10c_bad5.c", "int _BitInt(8) x;\n"),
          "int _BitInt(8) is rejected");
    check(strstr(g_diag, "combined with _BitInt") != NULL,
          "combined specifier diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10c_bad6.c",
        "unsigned _BitInt(256) x = "
        "0x1ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
        "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffuwb;\n"),
          "overflowing wb literal is rejected");
    check(strstr(g_diag, "_BitInt") != NULL, "literal overflow diagnostic");
    cc_free(cc);
}

/* Milestone M10d: ISO C23 unreachable(), <stdckdint.h>, <stdbit.h>. */
static void test_m10d_util(void)
{
    CcState *cc;
    Sym *fn;
    Node *nodes[8];
    int count;

    printf("[test] C23 unreachable(), <stdckdint.h> and <stdbit.h> (M10d)\n");

    /* ---- <stddef.h> unreachable() ---- */
    cc = make_cc();
    check(parse_ok(cc, "m10d_unreach.c",
        "#include <stddef.h>\n"
        "int f(int x) {\n"
        "    switch (x) {\n"
        "    case 1: return 1;\n"
        "    default: unreachable();\n"
        "    }\n"
        "    return 0;\n"
        "}\n"
        "int g(void) {\n"
        "    if (0)\n"
        "        unreachable();\n"
        "    return 2;\n"
        "}\n"),
        "M10d unreachable() parses from <stddef.h>");
    fn = cc_find_global(cc, "f");
    check(fn && fn->is_defined &&
              ast_find(fn->body, ND_UNREACHABLE) != NULL,
          "M10d unreachable() produces an ND_UNREACHABLE node");
    check(fn && fn->body && fn->body->body &&
              fn->body->body->kind == ND_SWITCH,
          "M10d unreachable() inside a switch default arm");
    cc_free(cc);

    /* ---- <stdckdint.h> macro expansion and typing ---- */
    cc = make_cc();
    check(parse_ok(cc, "m10d_ckd.c",
        "#include <stdbool.h>\n"
        "#include <stdckdint.h>\n"
        "static_assert(__STDC_VERSION_STDCKDINT_H__ == 202311L, \"ckd\");\n"
        "int f(signed char *r8, unsigned char *ru8, int *r,\n"
        "      long long *r64) {\n"
        "    bool ov;\n"
        "    ov = ckd_add(r8, 100, 100);\n"
        "    ov = ckd_sub(ru8, -5, 2);\n"
        "    ov = ckd_mul(r, -1, 0x8000000000000000ULL);\n"
        "    ov = ckd_add(r64, 1LL, 2LL);\n"
        "    return ov;\n"
        "}\n"),
        "M10d <stdckdint.h> macros parse and expand");
    fn = cc_find_global(cc, "f");
    count = 0;
    collect_fn_nodes(fn, ND_CKD_OP, nodes, &count, 8);
    check(count == 4, "M10d four checked operations reach the AST");
    check(count > 0 && nodes[0]->type && nodes[0]->type->kind == TY_BOOL,
          "M10d ckd_* yields bool");
    if (count >= 3) {
        check(nodes[2]->ckd_op == CKD_MUL, "M10d ckd_mul opcode");
        check(nodes[2]->lhs && nodes[2]->lhs->type &&
                  nodes[2]->lhs->type->kind == TY_PTR,
              "M10d first argument is the result pointer");
        check(nodes[2]->cast_ty && nodes[2]->cast_ty->kind == TY_INT &&
                  !nodes[2]->cast_ty->is_unsigned,
              "M10d *R target type is signed int");
        check(nodes[2]->cond && nodes[2]->cond->type &&
                  nodes[2]->cond->type->kind == TY_INT &&
                  !nodes[2]->cond->type->is_unsigned,
              "M10d A keeps its own int type (no usual conversions)");
        check(nodes[2]->rhs && nodes[2]->rhs->type &&
                  nodes[2]->rhs->type->kind == TY_LLONG &&
                  nodes[2]->rhs->type->is_unsigned,
              "M10d B keeps its own unsigned long long type");
    }
    cc_free(cc);

    /* ---- <stdckdint.h> diagnostics ---- */
    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_const.c",
        "#include <stdckdint.h>\n"
        "int f(void) { const int ci = 1; int r;\n"
        "             return ckd_add(&ci, 1, 2) + r; }\n"),
        "M10d ckd_add rejects a pointer to const int");
    check(strstr(g_diag, "const-qualified") != NULL,
          "M10d const target diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_bool.c",
        "#include <stdbool.h>\n"
        "#include <stdckdint.h>\n"
        "int f(void) { bool b = 0; return ckd_add(&b, 1, 2); }\n"),
        "M10d ckd_add rejects a bool target");
    check(strstr(g_diag, "standard integer type") != NULL,
          "M10d bool target diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_double.c",
        "#include <stdckdint.h>\n"
        "int f(void) { double d = 0; return ckd_add(&d, 1, 2); }\n"),
        "M10d ckd_add rejects a double target");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_ptr.c",
        "#include <stdckdint.h>\n"
        "int f(void) { int *p = 0; return ckd_add(&p, 1, 2); }\n"),
        "M10d ckd_add rejects a pointer target");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_struct.c",
        "#include <stdckdint.h>\n"
        "struct S { int a; };\n"
        "int f(void) { struct S s; s.a = 0; return ckd_add(&s, 1, 2); }\n"),
        "M10d ckd_add rejects a struct target");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_argf.c",
        "#include <stdckdint.h>\n"
        "int f(void) { int r; return ckd_add(&r, 1.5, 2); }\n"),
        "M10d ckd_add rejects a floating-point operand");
    check(strstr(g_diag, "standard integer type") != NULL,
          "M10d float operand diagnostic");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_argp.c",
        "#include <stdckdint.h>\n"
        "int f(void) { int r; int *p = 0; return ckd_add(&r, p, 2); }\n"),
        "M10d ckd_add rejects a pointer operand");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m10d_ckd_argb.c",
        "#include <stdbool.h>\n"
        "#include <stdckdint.h>\n"
        "int f(void) { int r; return ckd_add(&r, true, 2); }\n"),
        "M10d ckd_add rejects a bool operand");
    cc_free(cc);

    /* ---- <stdbit.h> endian macros, return types and all 14 families ---- */
    cc = make_cc();
    check(parse_ok(cc, "m10d_stdbit.c",
        "#include <stdbool.h>\n"
        "#include <stdbit.h>\n"
        "static_assert(__STDC_VERSION_STDBIT_H__ == 202311L, \"ver\");\n"
        "static_assert(__STDC_ENDIAN_LITTLE__ == 1234, \"le\");\n"
        "static_assert(__STDC_ENDIAN_BIG__ == 4321, \"be\");\n"
        "static_assert(__STDC_ENDIAN_NATIVE__ == __STDC_ENDIAN_LITTLE__,\n"
        "              \"native\");\n"
        "static_assert(sizeof(stdc_bit_floor((unsigned char)5)) == 1, \"fuc\");\n"
        "static_assert(sizeof(stdc_bit_floor((unsigned short)5)) == 2, \"fus\");\n"
        "static_assert(sizeof(stdc_bit_floor((unsigned int)5)) == 4, \"fui\");\n"
        "static_assert(sizeof(stdc_bit_floor((unsigned long)5)) == 4, \"ful\");\n"
        "static_assert(sizeof(stdc_bit_floor((unsigned long long)5)) == 8,\n"
        "              \"full\");\n"
        "static_assert(sizeof(stdc_bit_ceil((unsigned char)5)) == 1, \"cuc\");\n"
        "static_assert(sizeof(stdc_bit_ceil((unsigned short)5)) == 2, \"cus\");\n"
        "static_assert(sizeof(stdc_bit_ceil((unsigned int)5)) == 4, \"cui\");\n"
        "static_assert(sizeof(stdc_bit_ceil((unsigned long)5)) == 4, \"cul\");\n"
        "static_assert(sizeof(stdc_bit_ceil((unsigned long long)5)) == 8,\n"
        "              \"cull\");\n"
        "static_assert(_Generic(stdc_has_single_bit((unsigned char)1),\n"
        "                       bool: 1, default: 0) == 1, \"huc\");\n"
        "static_assert(_Generic(stdc_has_single_bit((unsigned short)1),\n"
        "                       bool: 1, default: 0) == 1, \"hus\");\n"
        "static_assert(_Generic(stdc_has_single_bit((unsigned int)1),\n"
        "                       bool: 1, default: 0) == 1, \"hui\");\n"
        "static_assert(_Generic(stdc_has_single_bit((unsigned long)1),\n"
        "                       bool: 1, default: 0) == 1, \"hul\");\n"
        "static_assert(_Generic(stdc_has_single_bit((unsigned long long)1),\n"
        "                       bool: 1, default: 0) == 1, \"hull\");\n"
        "static_assert(_Generic(stdc_leading_zeros((unsigned char)1),\n"
        "                       unsigned int: 1, default: 0) == 1, \"luc\");\n"
        "unsigned int all14(unsigned char a, unsigned short b,\n"
        "                   unsigned int c, unsigned long d,\n"
        "                   unsigned long long e) {\n"
        "    return stdc_leading_zeros(a) + stdc_leading_ones(b) +\n"
        "           stdc_trailing_zeros(c) + stdc_trailing_ones(d) +\n"
        "           stdc_first_leading_zero(e) +\n"
        "           stdc_first_leading_one(a) +\n"
        "           stdc_first_trailing_zero(b) +\n"
        "           stdc_first_trailing_one(c) +\n"
        "           stdc_count_zeros(d) + stdc_count_ones(e) +\n"
        "           stdc_has_single_bit(a) + stdc_bit_width(b) +\n"
        "           (unsigned int)stdc_bit_floor(c) +\n"
        "           (unsigned int)stdc_bit_ceil(d) +\n"
        "           (unsigned int)stdc_bit_ceil(e);\n"
        "}\n"),
        "M10d <stdbit.h> macros, endianness and _Generic return types");
    check(cc_find_global(cc, "stdc_bit_floor_uc") != NULL &&
              cc_find_global(cc, "stdc_bit_ceil_ull") != NULL &&
              cc_find_global(cc, "stdc_has_single_bit_ul") != NULL,
          "M10d all typed stdbit helpers are declared");
    cc_free(cc);
}

/* Milestone M11a: ISO C23 <stdio.h> %b/%B + scanf family, <stdlib.h> numeric
 * conversions / bsearch / atexit / memalignment / div, <string.h> additions. */
static void test_m11a_lib(void)
{
    CcState *cc;
    Sym *fn;
    Node *nodes[8];
    int count;
    static const char *const names[] = {
        "scanf", "fscanf", "sscanf", "vfscanf", "vsscanf",
        "strtoll", "strtoull", "strtod", "strtof", "llabs",
        "div", "ldiv", "lldiv", "bsearch", "atexit", "memalignment",
        "strdup", "strndup", "memset_explicit", "memccpy",
        "strtok", "strpbrk", "strspn", "strcspn"
    };
    int i;

    printf("[test] C23 binary output + scanf, strtoll/strtod/bsearch/atexit "
           "and strdup/memccpy (M11a)\n");

    cc = make_cc();
    check(parse_ok(cc, "m11a_lib.c",
        "#include <stddef.h>\n"
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n"
        "static_assert(sizeof(div_t) == 8, \"div_t\");\n"
        "static_assert(sizeof(ldiv_t) == 8, \"ldiv_t\");\n"
        "static_assert(sizeof(lldiv_t) == 16, \"lldiv_t\");\n"
        "static void hook(void) { }\n"
        "int scan(char *buf, int *ip, long long *llp,\n"
        "         unsigned long long *ullp, double *dp, float *fp) {\n"
        "    int n = 0;\n"
        "    n += sscanf(buf, \"%d %i %x %b %lld %llu %lf %f %5s %*d\",\n"
        "                ip, ip, ip, ip, llp, ullp, dp, fp, buf, ip);\n"
        "    n += fscanf(stdout, \"%[a-z]%[^,]%c%n%p\", buf, buf, buf, ip,\n"
        "                (void **)ip);\n"
        "    return n;\n"
        "}\n"
        "int lib(char *end, const char *s, const int *base) {\n"
        "    char *d = strdup(s);\n"
        "    char *e = strndup(s, 3);\n"
        "    char *t = strtok(d, \",;\");\n"
        "    char *h = strpbrk(d, s);\n"
        "    size_t a = strspn(d, s) + strcspn(d, s);\n"
        "    long long ll = strtoll(s, &end, 0);\n"
        "    unsigned long long u = strtoull(s, &end, 2);\n"
        "    double dv = strtod(s, &end);\n"
        "    float fv = strtof(s, &end);\n"
        "    div_t q = div(7, 2);\n"
        "    ldiv_t lq = ldiv(7, 2);\n"
        "    lldiv_t llq = lldiv(7LL, 2LL);\n"
        "    void *p = bsearch(s, base, 4, sizeof(int), NULL);\n"
        "    size_t al = memalignment(p);\n"
        "    int rc = atexit(hook);\n"
        "    (void)memset_explicit(d, 0, a);\n"
        "    (void)memccpy(d, s, 'x', 3);\n"
        "    return (int)(ll + u + (long long)dv + (long long)fv + t - h +\n"
        "                 q.quot + lq.rem + llq.quot + (long long)al + rc + e[0]);\n"
        "}\n"),
        "M11a <stdio.h>/<stdlib.h>/<string.h> additions parse");
    for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
        check(cc_find_global(cc, names[i]) != NULL, names[i]);
    fn = cc_find_global(cc, "scan");
    check(fn && fn->is_defined, "M11a scanf corpus function is defined");
    count = 0;
    collect_fn_nodes(fn, ND_CALL, nodes, &count, 8);
    check(count > 0, "M11a scanf family calls reach the AST");
    cc_free(cc);

    /* Prototype compatibility: each new symbol must be assignable to a
     * function pointer with the ISO C signature. */
    cc = make_cc();
    check(parse_ok(cc, "m11a_proto.c",
        "#include <stddef.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n"
        "long long (*p_ll)(const char *, char **, int) = strtoll;\n"
        "unsigned long long (*p_ull)(const char *, char **, int) = strtoull;\n"
        "double (*p_d)(const char *, char **) = strtod;\n"
        "float (*p_f)(const char *, char **) = strtof;\n"
        "size_t (*p_align)(const void *) = memalignment;\n"
        "char *(*p_dup)(const char *) = strdup;\n"
        "char *(*p_ndup)(const char *, size_t) = strndup;\n"
        "void *(*p_ccpy)(void *, const void *, int, size_t) = memccpy;\n"
        "int (*p_atexit)(void (*)(void)) = atexit;\n"
        "void *(*p_bsearch)(const void *, const void *, size_t, size_t,\n"
        "                   int (*)(const void *, const void *)) = bsearch;\n"),
        "M11a new symbols match their ISO C prototypes");
    cc_free(cc);
}

/* Milestone M11b: ISO C23 <setjmp.h>, <time.h> and <signal.h>.  The tricky
 * part is signal()'s function-pointer-returning-function-pointer prototype,
 * so it is checked both as a declaration and through a typed initializer. */
static void test_m11b_lib(void)
{
    CcState *cc;
    Sym *fn;
    static const char *const names[] = {
        "setjmp", "longjmp",
        "clock", "time", "timespec_get", "difftime",
        "gmtime_r", "gmtime", "localtime_r", "localtime",
        "mktime", "timegm", "strftime", "asctime", "ctime",
        "signal", "raise"
    };
    int i;

    printf("[test] C23 setjmp/longjmp, time and signal (M11b)\n");

    cc = make_cc();
    check(parse_ok(cc, "m11b_lib.c",
        "#include <stddef.h>\n"
        "#include <setjmp.h>\n"
        "#include <time.h>\n"
        "#include <signal.h>\n"
        "static_assert(sizeof(jmp_buf) == 24, \"jmp_buf\");\n"
        "static_assert(sizeof(time_t) == 8, \"time_t\");\n"
        "static_assert(sizeof(clock_t) == 4, \"clock_t\");\n"
        "static_assert(sizeof(struct timespec) == 12, \"timespec\");\n"
        "static_assert(sizeof(struct tm) == 36, \"tm\");\n"
        "static_assert(TIME_UTC == 1 && TIME_MONOTONIC == 2, \"time bases\");\n"
        "static_assert(CLOCKS_PER_SEC == 1000L, \"clocks\");\n"
        "static_assert(SIGINT == 2 && SIGILL == 4 && SIGABRT == 6 &&\n"
        "              SIGFPE == 8 && SIGSEGV == 11 && SIGTERM == 15,\n"
        "              \"signals\");\n"
        "static jmp_buf jb;\n"
        "static int hits;\n"
        "static void my_handler(int sig) { hits += sig; }\n"
        "static int jumps(void) {\n"
        "    volatile int n = 0;\n"
        "    int r = setjmp(jb);\n"
        "    if (r == 0) { n = 1; longjmp(jb, 7); }\n"
        "    return r + (int)n;\n"
        "}\n"
        "int probe(time_t *tp, struct tm *tmp, struct timespec *tsp,\n"
        "          char *buf, size_t max) {\n"
        "    void (*prev)(int) = signal(SIGINT, my_handler);\n"
        "    int rc = raise(SIGABRT);\n"
        "    time_t t = time(tp);\n"
        "    struct tm *g = gmtime_r(&t, tmp);\n"
        "    struct tm *l = localtime_r(&t, tmp);\n"
        "    struct tm *gu = gmtime(&t);\n"
        "    struct tm *lu = localtime(&t);\n"
        "    time_t m = mktime(tmp);\n"
        "    time_t u = timegm(tmp);\n"
        "    size_t n = strftime(buf, max, \"%Y-%m-%d %T\", tmp);\n"
        "    char *a = asctime(tmp);\n"
        "    char *c = ctime(&t);\n"
        "    int ig = timespec_get(tsp, TIME_UTC);\n"
        "    int im = timespec_get(tsp, TIME_MONOTONIC);\n"
        "    clock_t ck = clock();\n"
        "    double df = difftime(m, u);\n"
        "    (void)signal(SIGTERM, SIG_IGN);\n"
        "    return (int)(rc + (prev == SIG_DFL) + (g && l && gu && lu) +\n"
        "                 (int)(m + u + (time_t)n) + (a != 0) + (c != 0) +\n"
        "                 ig + im + (int)ck + (int)df + jumps());\n"
        "}\n"),
        "M11b <setjmp.h>/<time.h>/<signal.h> additions parse");
    for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
        check(cc_find_global(cc, names[i]) != NULL, names[i]);
    fn = cc_find_global(cc, "probe");
    check(fn && fn->is_defined, "M11b probe function is defined");
    check(fn && fn->type && fn->type->nparams == 5 &&
              fn->type->params[0]->kind == TY_PTR &&
              fn->type->params[0]->base->kind == TY_LLONG,
          "M11b time_t parameter is a 64-bit pointer");
    cc_free(cc);

    /* Prototype compatibility, including the nested function-pointer
     * declarator that ISO C uses for signal(). */
    cc = make_cc();
    check(parse_ok(cc, "m11b_proto.c",
        "#include <stddef.h>\n"
        "#include <setjmp.h>\n"
        "#include <time.h>\n"
        "#include <signal.h>\n"
        "void (*p_signal)(int, void (*)(int))(int) = signal;\n"
        "int (*p_raise)(int) = raise;\n"
        "int (*p_setjmp)(jmp_buf) = setjmp;\n"
        "void (*p_longjmp)(jmp_buf, int) = longjmp;\n"
        "clock_t (*p_clock)(void) = clock;\n"
        "time_t (*p_time)(time_t *) = time;\n"
        "int (*p_tsget)(struct timespec *, int) = timespec_get;\n"
        "double (*p_difftime)(time_t, time_t) = difftime;\n"
        "struct tm *(*p_gmtime_r)(const time_t *, struct tm *) = gmtime_r;\n"
        "struct tm *(*p_gmtime)(const time_t *) = gmtime;\n"
        "struct tm *(*p_localtime_r)(const time_t *, struct tm *) =\n"
        "    localtime_r;\n"
        "struct tm *(*p_localtime)(const time_t *) = localtime;\n"
        "time_t (*p_mktime)(struct tm *) = mktime;\n"
        "time_t (*p_timegm)(struct tm *) = timegm;\n"
        "size_t (*p_strftime)(char *, size_t, const char *, const struct tm *) =\n"
        "    strftime;\n"
        "char *(*p_asctime)(const struct tm *) = asctime;\n"
        "char *(*p_ctime)(const time_t *) = ctime;\n"
        "static void my_h(int sig) { (void)sig; }\n"
        "void (*prev)(int) = signal(SIGINT, my_h);\n"),
        "M11b new symbols match their ISO C prototypes");
    cc_free(cc);
}

/* ------------------------------------------------------------------ */
/* M15a: ISO/IEC 9899:2024 N3220 core language, lexer & preprocessor   */
/* ------------------------------------------------------------------ */
static void test_m15a_n3220(void)
{
    CcState *cc;
    Sym *s;
    Type *ty;
    int ok;

    /* (1) ISO C23 6.4.6 digraphs: all six spellings, their token kinds and
     * their preserved source spelling for # stringification. */
    cc = make_cc();
    {
        TokenVec tv;
        int i;
        int saw_lb = 0, saw_rb = 0, saw_lc = 0, saw_rc = 0;
        int saw_hash = 0, saw_hashhash = 0;
        const char *src = "a<:0:><%1%> %: %:%:\n";
        tokvec_init(&tv);
        check(cc_lex(cc, "digraph.c", src, (int)strlen(src), &tv) == 0,
              "digraph source lexes cleanly");
        for (i = 0; i < tv.len; i++) {
            Token *t = &tv.data[i];
            if (t->kind == TK_LBRACKET && t->text && strcmp(t->text, "<:") == 0)
                saw_lb = 1;
            else if (t->kind == TK_RBRACKET && t->text && strcmp(t->text, ":>") == 0)
                saw_rb = 1;
            else if (t->kind == TK_LBRACE && t->text && strcmp(t->text, "<%") == 0)
                saw_lc = 1;
            else if (t->kind == TK_RBRACE && t->text && strcmp(t->text, "%>") == 0)
                saw_rc = 1;
            else if (t->kind == TK_HASH && t->text && strcmp(t->text, "%:") == 0)
                saw_hash = 1;
            else if (t->kind == TK_HASHHASH && t->text &&
                     strcmp(t->text, "%:%:") == 0)
                saw_hashhash = 1;
        }
        check(saw_lb && saw_rb && saw_lc && saw_rc && saw_hash && saw_hashhash,
              "all six digraph punctuators map to their ISO token kinds");
        tokvec_free(&tv);
    }
    check(parse_ok(cc, "digraph_directive.c",
                   "%:define DG 7\n"
                   "%:include <stddef.h>\n"
                   "#if DG != 7\n"
                   "#error digraph #define failed\n"
                   "#endif\n"
                   "int dg = DG;\n"),
          "%:define / %:include act as preprocessing directives");
    check(global_int(cc, "dg", &ok) == 7 && ok,
          "macro defined through %:define expands correctly");
    check(parse_ok(cc, "digraph_stringify.c",
                   "#define STRX(x) #x\n"
                   "#define STR(x) STRX(x)\n"
                   "#define S2(x) %:x\n"
                   "#define CAT(a, b) a %:%: b\n"
                   "char ds[] = STR(<:);\n"
                   "char dh[] = STR(%:%:);\n"
                   "char dq[] = S2(hello);\n"
                   "int CAT(di, graph) = 11;\n"),
          "digraphs work as # and ## inside macro replacement lists");
    s = cc_find_global(cc, "ds");
    check(s && s->str_init && s->str_init->len == 3 &&
              memcmp(s->str_init->data, "<:", 3) == 0,
          "# stringification preserves the original digraph spelling (<:)");
    s = cc_find_global(cc, "dh");
    check(s && s->str_init && s->str_init->len == 5 &&
              memcmp(s->str_init->data, "%:%:", 5) == 0,
          "# stringification preserves the original digraph spelling (%:%:)");
    s = cc_find_global(cc, "dq");
    check(s && s->str_init && strcmp(s->str_init->data, "hello") == 0,
          "%: used as the stringification operator inside a macro");
    check(cc_find_global(cc, "digraph") != NULL,
          "%:%: used as the token-pasting operator inside a macro");

    /* (2) ISO C23 6.10.10.2 __DATE__ / __TIME__: shape, length and per-TU
     * snapshot. */
    check(strlen(cc->date_str) == 11 && cc->date_str[3] == ' ' &&
              cc->date_str[6] == ' ' && cc->date_str[7] >= '0' &&
              cc->date_str[7] <= '9' && cc->date_str[8] >= '0' &&
              cc->date_str[8] <= '9' && cc->date_str[9] >= '0' &&
              cc->date_str[9] <= '9' && cc->date_str[10] >= '0' &&
              cc->date_str[10] <= '9',
          "__DATE__ has the 11-character \"Mmm dd yyyy\" shape");
    check(strlen(cc->time_str) == 8 && cc->time_str[2] == ':' &&
              cc->time_str[5] == ':' && cc->time_str[0] >= '0' &&
              cc->time_str[0] <= '9' && cc->time_str[1] >= '0' &&
              cc->time_str[1] <= '9',
          "__TIME__ has the 8-character \"hh:mm:ss\" shape");
    check(parse_ok(cc, "datetime.c",
                   "#include <stdarg.h>\n"
                   "#ifndef __DATE__\n"
                   "#error __DATE__ must be predefined\n"
                   "#endif\n"
                   "#if !defined(__TIME__)\n"
                   "#error __TIME__ must be predefined\n"
                   "#endif\n"
                   "static_assert(sizeof(__DATE__) == 12, \"date\");\n"
                   "static_assert(sizeof(__TIME__) == 9, \"time\");\n"
                   "static_assert(__STDC_VERSION_STDARG_H__ == 202311L, \"sd\");\n"
                   "char dd[] = __DATE__;\n"
                   "char tt[] = __TIME__;\n"),
          "__DATE__/__TIME__ expand to correctly sized string literals");
    s = cc_find_global(cc, "dd");
    check(s && s->str_init && strcmp(s->str_init->data, cc->date_str) == 0,
          "__DATE__ expansion matches the current translation-unit snapshot");
    s = cc_find_global(cc, "tt");
    check(s && s->str_init && strcmp(s->str_init->data, cc->time_str) == 0,
          "__TIME__ expansion matches the current translation-unit snapshot");
    cc_reset_tu(cc);
    check(strlen(cc->date_str) == 11 && strlen(cc->time_str) == 8,
          "cc_reset_tu re-initializes a valid __DATE__/__TIME__ snapshot");

    /* (3) ISO C23 6.10.11 _Pragma, including macro-generated operands and
     * the push_macro/pop_macro handler. */
    check(parse_ok(cc, "pragma.c",
                   "#include <stdarg.h>\n"
                   "#define M 1\n"
                   "_Pragma(\"push_macro(\\\"M\\\")\")\n"
                   "#undef M\n"
                   "#define M 2\n"
                   "int pa = M;\n"
                   "_Pragma(\"pop_macro(\\\"M\\\")\")\n"
                   "int pb = M;\n"
                   "_Pragma(\"STDC FP_CONTRACT OFF\")\n"),
          "_Pragma destringizes and drives #pragma push_macro/pop_macro");
    check(global_int(cc, "pa", &ok) == 2 && ok,
          "push_macro keeps the new definition active");
    check(global_int(cc, "pb", &ok) == 1 && ok,
          "pop_macro restores the saved definition");
    check(parse_ok(cc, "pragma_macro.c",
                   "#define PM(x) _Pragma(#x)\n"
                   "#define N 5\n"
                   "PM(push_macro(\"N\"))\n"
                   "#undef N\n"
                   "#define N 6\n"
                   "int pc = N;\n"
                   "PM(pop_macro(\"N\"))\n"
                   "int pd = N;\n"),
          "macro-generated _Pragma(#x) operands work");
    check(global_int(cc, "pc", &ok) == 6 && ok &&
              global_int(cc, "pd", &ok) == 5 && ok,
          "macro-generated push_macro/pop_macro restore the right value");
    check(parse_fails(cc, "pragma_bad.c",
                      "_Pragma(1)\n"),
          "_Pragma without a string literal is diagnosed");

    /* (4) ISO C23 6.5.3.6 storage-class specifiers on compound literals. */
    cc_free(cc);
    cc = make_cc();
    check(parse_ok(cc, "clit_storage.c",
                   "static int *gp = &(static int){42};\n"
                   "static const int *ga = (static const int[]){1, 2, 3};\n"
                   "static int loop_static(void) {\n"
                   "    int i, *p = &(static int){0};\n"
                   "    for (i = 0; i < 3; i++) *p += 1;\n"
                   "    return *p;\n"
                   "}\n"
                   "static int local_clit(void) {\n"
                   "    return (register int){9};\n"
                   "}\n"
                   "static_assert((constexpr int){7} == 7, \"ce-scalar\");\n"
                   "constexpr int cex = (constexpr int[]){10, 20, 30}[2];\n"),
          "static/constexpr/register compound literals parse cleanly");
    s = cc_find_global(cc, "loop_static");
    {
        Node *nodes[8];
        int n = 0;
        collect_fn_nodes(s, ND_COMPOUND, nodes, &n, 8);
        check(n > 0 && nodes[0]->sym && nodes[0]->sym->is_static &&
                  !nodes[0]->sym->is_local,
              "(static int){0} is an anonymous static-duration object");
    }
    s = cc_find_global(cc, "gp");
    {
        Node *cl = s && s->init && s->init->kind == INIT_EXPR
                       ? ast_find(s->init->expr, ND_COMPOUND) : NULL;
        check(cl && cl->sym && cl->sym->is_static,
              "&(static int){42} keeps static storage for a returned address");
    }
    s = cc_find_global(cc, "local_clit");
    {
        Node *cl = s ? ast_find(s->body, ND_COMPOUND) : NULL;
        check(cl && cl->sym && cl->sym->is_local && !cl->sym->is_static,
              "plain (register int){9} remains an automatic object");
    }
    check(global_int(cc, "cex", &ok) == 30 && ok,
          "(constexpr int[]){...}[2] is readable as a compile-time constant");
    s = cc_find_global(cc, "cex");
    check(s && s->is_constexpr && s->ce_data && s->ce_size == 4,
          "constexpr compound-literal initializer materializes ce_data");
    check(parse_fails(cc, "clit_bad.c",
                      "int bad(void) { int x = 1; return (static int)x; }\n"),
          "a storage-class specifier without a compound literal body is "
          "rejected in a cast");

    /* (5) ISO C23 6.7.3.3 ordinary enums that exceed the int range. */
    cc_free(cc);
    cc = make_cc();
    check(parse_ok(cc, "enum_wide.c",
                   "enum Big { BIG = 1LL << 40, SMALL = 2 };\n"
                   "enum U32 { U32MAX = 0xFFFFFFFFu };\n"
                   "enum U64 { U64MAX = 0xFFFFFFFFFFFFFFFFULL };\n"
                   "enum Neg { NEG = -5, POS = 7 };\n"
                   "static_assert(sizeof(enum Big) == 8, \"big\");\n"
                   "static_assert(sizeof(enum U32) == 4, \"u32\");\n"
                   "static_assert(sizeof(enum U64) == 8, \"u64\");\n"
                   "static_assert(sizeof(enum Neg) == 4, \"neg\");\n"
                   "static_assert(BIG == (1LL << 40), \"bigval\");\n"
                   "static_assert(U64MAX == 0xFFFFFFFFFFFFFFFFULL, \"u64val\");\n"
                   "long long gbig = BIG;\n"
                   "enum Big gbigvar = BIG;\n"
                   "int sw(long long x) {\n"
                   "    switch (x) { case BIG: return 1; default: return 0; }\n"
                   "}\n"),
          "64-bit ordinary enums, their constants and switch labels parse");
    ty = cc_find_tag(cc, "Big");
    check(ty && ty->kind == TY_ENUM && ty->size == 8 && !ty->is_unsigned,
          "enum Big widens to a signed 64-bit representation");
    ty = cc_find_tag(cc, "U64");
    check(ty && ty->kind == TY_ENUM && ty->size == 8 && ty->is_unsigned,
          "enum U64 widens to an unsigned 64-bit representation");
    ty = cc_find_tag(cc, "U32");
    check(ty && ty->size == 4 && ty->is_unsigned,
          "enum U32 stays 32-bit unsigned");
    ty = cc_find_tag(cc, "Neg");
    check(ty && ty->size == 4 && !ty->is_unsigned,
          "an ordinary enum with a negative value stays signed int");
    s = cc_find_global(cc, "BIG");
    check(s && s->kind == SYM_ENUM_CONST && s->enum_val == (int64_t)(1LL << 40),
          "BIG keeps its full 64-bit enumerator value");
    s = cc_find_global(cc, "SMALL");
    check(s && s->type == cc->ty_int,
          "an in-range enumerator of a widened enum keeps type int");
    check(global_int(cc, "gbig", &ok) == (int64_t)(1LL << 40) && ok,
          "global long long initialized from BIG is exact");
    s = cc_find_global(cc, "sw");
    {
        Node *cs = s ? ast_find(s->body, ND_CASE) : NULL;
        check(cs && cs->case_value == (int64_t)(1LL << 40),
              "a 64-bit case label keeps its full value in the AST");
    }

    /* (6) ISO C23 one-argument va_start and ellipsis-only variadics. */
    cc_free(cc);
    cc = make_cc();
    check(parse_ok(cc, "va_start.c",
                   "#include <stdarg.h>\n"
                   "int f(int a, double b, ...) {\n"
                   "    va_list ap; va_start(ap);\n"
                   "    return a + (int)b + va_arg(ap, int);\n"
                   "}\n"
                   "int g(...) {\n"
                   "    va_list ap; va_start(ap);\n"
                   "    return va_arg(ap, int);\n"
                   "}\n"
                   "struct S { int a; };\n"
                   "struct S h(int a, ...) {\n"
                   "    va_list ap; va_start(ap);\n"
                   "    struct S s; s.a = a; return s;\n"
                   "}\n"
                   "int old(int a, ...) {\n"
                   "    va_list ap; va_start(ap, a);\n"
                   "    return va_arg(ap, int);\n"
                   "}\n"),
          "va_start(ap), ellipsis-only f(...) and the 2-argument spelling "
          "all parse");
    s = cc_find_global(cc, "f");
    {
        Node *va = s ? ast_find(s->body, ND_VA_START) : NULL;
        check(va && va->ival == 20,
              "va_start after (int, double) targets [ebp+20]");
    }
    s = cc_find_global(cc, "g");
    {
        Node *va = s ? ast_find(s->body, ND_VA_START) : NULL;
        check(va && va->ival == 8,
              "ellipsis-only f(...) starts variadic args at [ebp+8]");
    }
    s = cc_find_global(cc, "h");
    {
        Node *va = s ? ast_find(s->body, ND_VA_START) : NULL;
        check(va && va->ival == 16,
              "hidden sret slot shifts fixed parameters to [ebp+12]");
    }
    s = cc_find_global(cc, "old");
    {
        Node *va = s ? ast_find(s->body, ND_VA_START) : NULL;
        check(va && va->ival == 12,
              "the historical va_start(ap, last) spelling stays supported");
    }

    /* (7) ISO C23 6.4.5 string literal concatenation compatibility. */
    check(parse_ok(cc, "strcat_ok.c",
                   "static_assert(sizeof(\"a\" u8\"b\") == 3, \"n1\");\n"
                   "static_assert(sizeof(u8\"a\" \"b\") == 3, \"n2\");\n"
                   "static_assert(sizeof(L\"a\" \"b\") == 12, \"w\");\n"
                   "static_assert(sizeof(\"a\" u\"b\") == 6, \"u16\");\n"
                   "static_assert(sizeof(U\"a\" \"b\") == 12, \"u32\");\n"
                   "char ns[] = \"a\" u8\"b\";\n"),
          "narrow text may join one prefixed literal, in either order");
    check(parse_fails(cc, "strcat_bad1.c",
                      "static_assert(sizeof(u8\"a\" L\"b\") == 0, \"bad\");\n"),
          "concatenating u8 and L literals is diagnosed");
    check(parse_fails(cc, "strcat_bad2.c",
                      "static_assert(sizeof(u\"a\" U\"b\") == 0, \"bad\");\n"),
          "concatenating u and U literals is diagnosed");
    check(parse_fails(cc, "strcat_bad3.c",
                      "static_assert(sizeof(L\"a\" u\"b\") == 0, \"bad\");\n"),
          "concatenating L and u literals is diagnosed");

    cc_free(cc);
}

/* M15b/M15d: every one of the 30 non-optional ISO C23 standard headers must
 * be present in the embedded header table and parse as a single translation
 * unit.  (<threads.h> is the only remaining optional one.) */
static const char *const g_c23_standard_headers[] = {
    "assert.h", "complex.h", "ctype.h", "errno.h", "fenv.h", "float.h",
    "inttypes.h", "iso646.h", "limits.h", "locale.h", "math.h", "setjmp.h",
    "signal.h", "stdalign.h", "stdarg.h", "stdatomic.h", "stdbit.h",
    "stdbool.h", "stdckdint.h", "stddef.h", "stdint.h", "stdio.h",
    "stdlib.h", "stdnoreturn.h", "string.h", "tgmath.h", "time.h",
    "uchar.h", "wchar.h", "wctype.h"
};

static void test_all_standard_headers(void)
{
    CcState *cc = make_cc();
    char src[4096];
    size_t used = 0;
    unsigned int i;
    int count = (int)(sizeof(g_c23_standard_headers) /
                      sizeof(g_c23_standard_headers[0]));

    printf("[test] all %d non-optional ISO C23 standard headers\n", count);
    check(count == 30, "the standard header table lists 30 headers");
    for (i = 0; i < (unsigned int)count; i++) {
        int len = 0;
        const char *text = cc_builtin_header(g_c23_standard_headers[i], &len);
        char what[96];
        snprintf(what, sizeof(what), "embedded <%s> exists",
                 g_c23_standard_headers[i]);
        check(text != NULL && len > 0, what);
        if (text && used + strlen(g_c23_standard_headers[i]) + 16 < sizeof(src))
            used += (size_t)snprintf(src + used, sizeof(src) - used,
                                     "#include <%s>\n",
                                     g_c23_standard_headers[i]);
    }
    if (used + 96 < sizeof(src))
        snprintf(src + used, sizeof(src) - used,
                 "int all_headers_ok(void) { return %d; }\n", count);
    check(parse_ok(cc, "all_headers.c", src),
          "all 30 standard headers parse together");
    check(cc_find_global(cc, "all_headers_ok") != NULL,
          "translation unit after the 30 includes is parsed");
    check(cc_find_global(cc, "max_align_t") != NULL,
          "stddef.h declares max_align_t");
    check(cc_find_global(cc, "I") != NULL ||
          cc_find_global(cc, "csin") != NULL,
          "complex.h declares the complex functions");
    check(cc_find_tag(cc, "lconv") != NULL,
          "locale.h declares struct lconv");
    check(cc_find_global(cc, "imaxdiv_t") != NULL,
          "inttypes.h declares imaxdiv_t");
    cc_free(cc);
}

/* M15d: ISO C23 `_Complex`, <complex.h> and complex <tgmath.h> dispatch. */
static void test_c23_complex(void)
{
    CcState *cc = make_cc();
    const char *src =
        "#include <complex.h>\n"
        "#include <tgmath.h>\n"
        "_Static_assert(sizeof(float _Complex) == 8, \"cfloat size\");\n"
        "_Static_assert(sizeof(double _Complex) == 16, \"cdouble size\");\n"
        "_Static_assert(sizeof(long double _Complex) == 16, \"cldouble size\");\n"
        "_Static_assert(_Alignof(double _Complex) == 4, \"cdouble align\");\n"
        "_Static_assert(sizeof(_Complex) == 16, \"bare _Complex is double\");\n"
        "_Static_assert(__STDC_VERSION_COMPLEX_H__ == 202311L, \"complex ver\");\n"
        "static double complex gz = CMPLX(1.0, 2.0);\n"
        "static float complex gfz = CMPLXF(3.0f, 4.0f);\n"
        "constexpr double complex cz = CMPLX(3.0, 4.0);\n"
        "static_assert(__real__ cz == 3.0, \"constexpr real part\");\n"
        "static_assert(__imag__ cz == 4.0, \"constexpr imag part\");\n"
        "int cx_re = (int)(__real__ (CMPLX(1.0, 2.0)));\n"
        "int cx_im = (int)(__imag__ (CMPLX(1.0, 2.0)));\n"
        "int cx_gen = _Generic((double complex)0, double _Complex: 2, "
        "float _Complex: 1, default: 0);\n"
        "double complex cx_add(double complex a, double complex b) "
        "{ return a + b; }\n"
        "int cx_body(void) {\n"
        "    double complex z = CMPLX(1.0, 2.0);\n"
        "    double complex w;\n"
        "    w = z * CMPLX(3.0, 4.0);\n"
        "    w += I;\n"
        "    if (w == CMPLX(0.0, 0.0)) return 0;\n"
        "    return (int)__real__ (z + w);\n"
        "}\n";
    int ok = 0;
    int64_t v = 0;
    Sym *gz;
    Sym *fz;

    printf("[test] ISO C23 _Complex types and <complex.h> (M15d)\n");
    check(parse_ok(cc, "m15d_complex.c", src),
          "M15d complex source parses");
    check(cc_error_count(cc) == 0, "M15d complex source has no diagnostics");
    v = global_int(cc, "cx_re", &ok);
    check(ok && v == 1, "__real__ folds to 1");
    v = global_int(cc, "cx_im", &ok);
    check(ok && v == 2, "__imag__ folds to 2");
    v = global_int(cc, "cx_gen", &ok);
    check(ok && v == 2, "_Generic distinguishes double _Complex");
    gz = cc_find_global(cc, "gz");
    fz = cc_find_global(cc, "gfz");
    check(gz && gz->type && gz->type->kind == TY_CDOUBLE &&
              gz->type->size == 16 && gz->type->align == 4,
          "static double complex object has the ISO layout");
    check(fz && fz->type && fz->type->kind == TY_CFLOAT &&
              fz->type->size == 8,
          "static float complex object has the ISO layout");
    check(cc_find_global(cc, "cx_add") != NULL, "complex by-value function");
    check(cc_find_global(cc, "csin") != NULL, "csin declared by complex.h");
    check(cc_find_global(cc, "cpow") != NULL, "cpow declared by complex.h");
    cc_free(cc);
}

/* ------------------------------------------------------------------ */
/* M20: regressions pinned from the first Cloud Fuzzer triage          */
/* ------------------------------------------------------------------ */

/* .data fixup that carries a static pointer initializer's addend. */
static CgFixup *data_fixup_for(CgOutput *out, Sym *s)
{
    CgSymLoc *loc;
    CgFixup *f;

    if (!out || !s)
        return NULL;
    loc = cg_find_sym(out, s);
    if (!loc || loc->sec != CG_SEC_DATA)
        return NULL;
    for (f = out->fixups; f; f = f->next) {
        if (f->patch_sec == CG_SEC_DATA && f->patch_off == loc->off)
            return f;
    }
    return NULL;
}

/* ISO C 6.3.1.1(2): narrow unsigned bit-fields promote to signed int. */
static void test_m20_bitfield_promotion(void)
{
    CcState *cc = make_cc();
    const char *src =
        "struct BF {\n"
        "    signed int s21 : 21;\n"
        "    unsigned int u21 : 21;\n"
        "    unsigned int u32 : 32;\n"
        "    signed int s32 : 32;\n"
        "    unsigned char u8 : 8;\n"
        "    unsigned long long u40 : 40;\n"
        "};\n"
        "static struct BF g_bf;\n"
        "int p_u21  = _Generic(g_bf.u21 + 0, int: 1, unsigned: 2, default: 0);\n"
        "int p_s21  = _Generic(g_bf.s21 + 0, int: 1, unsigned: 2, default: 0);\n"
        "int p_u32  = _Generic(g_bf.u32 + 0, int: 1, unsigned: 2, default: 0);\n"
        "int p_s32  = _Generic(g_bf.s32 + 0, int: 1, unsigned: 2, default: 0);\n"
        "int p_u8   = _Generic(+g_bf.u8, int: 1, unsigned: 2, default: 0);\n"
        "int p_shl  = _Generic(g_bf.u21 << 1, int: 1, unsigned: 2, default: 0);\n"
        "int p_shr  = _Generic(g_bf.u21 >> 1, int: 1, unsigned: 2, default: 0);\n"
        "int p_tern = _Generic(1 ? g_bf.u21 : 0, int: 1, unsigned: 2, default: 0);\n"
        "int p_not  = _Generic(~g_bf.u21, int: 1, unsigned: 2, default: 0);\n"
        "int p_u40  = _Generic(g_bf.u40 + 0, unsigned long long: 3, default: 0);\n"
        "int p_cmp(void) { return g_bf.u21 >= -1; }\n";
    int64_t v;
    int ok;

    printf("[test] M20 narrow bit-field integer promotions\n");
    check(parse_ok(cc, "m20_bfpromo.c", src),
          "bit-field promotion source parses");
    v = global_int(cc, "p_u21", &ok);
    check(ok && v == 1, "unsigned:21 bit-field promotes to int");
    v = global_int(cc, "p_s21", &ok);
    check(ok && v == 1, "signed:21 bit-field promotes to int");
    v = global_int(cc, "p_u32", &ok);
    check(ok && v == 2, "unsigned:32 bit-field stays unsigned int");
    v = global_int(cc, "p_s32", &ok);
    check(ok && v == 1, "signed:32 bit-field promotes to int");
    v = global_int(cc, "p_u8", &ok);
    check(ok && v == 1, "unary + on unsigned:8 bit-field yields int");
    v = global_int(cc, "p_shl", &ok);
    check(ok && v == 1, "left shift of unsigned:21 bit-field yields int");
    v = global_int(cc, "p_shr", &ok);
    check(ok && v == 1, "right shift of unsigned:21 bit-field yields int");
    v = global_int(cc, "p_tern", &ok);
    check(ok && v == 1, "ternary with unsigned:21 bit-field yields int");
    v = global_int(cc, "p_not", &ok);
    check(ok && v == 1, "complement of unsigned:21 bit-field yields int");
    v = global_int(cc, "p_u40", &ok);
    check(ok && v == 3, "unsigned:40 bit-field keeps unsigned long long");
    /* The code generator must pick a signed comparison (`setge`). */
    {
        CgOutput out;
        Sym *fn = cc_find_global(cc, "p_cmp");
        int found = 0;
        int i;

        cg_output_init(&out, cc);
        check(cg_generate(cc, &out) == 0, "bit-field promotion code-generates");
        if (fn && fn->body) {
            for (i = 0; i + 3 < out.text.len; i++) {
                /* setge al = 0F 9D C0 */
                if ((unsigned char)out.text.data[i] == 0x0F &&
                    (unsigned char)out.text.data[i + 1] == 0x9D &&
                    (unsigned char)out.text.data[i + 2] == 0xC0) {
                    found = 1;
                    break;
                }
            }
        }
        check(found, "bit-field comparison of unsigned:21 emits setge");
        cg_output_free(&out);
    }
    cc_free(cc);
}

/* Static address constants: nested indexing, dereference and OP_SUB. */
static void test_m20_addr_const(void)
{
    CcState *cc = make_cc();
    const char *src =
        "static int ga[4][5];\n"
        "static int gb[3][4][5];\n"
        "static int gc[2][3];\n"
        "static int *p1 = &ga[2][3];\n"
        "static int *p2 = &gb[1][2][3];\n"
        "static int *p3 = &ga[2][3] - 1;\n"
        "static int *p4 = 2 + &ga[1][1];\n"
        "static int *p5 = &gb[1][2][3] - 2;\n"
        "static int (*prow)[3] = gc;\n"
        "static int *p6 = &(*gc)[1];\n"
        "static int *p7 = &(*gb)[0][2];\n"
        "static int fn(void) { return 7; }\n"
        "static int (*pf)(void) = &fn;\n"
        "static int (*pf2)(void) = fn;\n";
    CgOutput out;
    CgFixup *fx;
    Sym *ga;
    Sym *gb;

    printf("[test] M20 static address constants\n");
    check(parse_ok(cc, "m20_addrconst.c", src),
          "static address-constant source parses");
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) == 0, "static address constants generate");
    ga = cc_find_global(cc, "ga");
    gb = cc_find_global(cc, "gb");
    fx = data_fixup_for(&out, cc_find_global(cc, "p1"));
    check(fx && fx->target_kind == CG_TGT_SYM && fx->sym == ga &&
              fx->addend == 52,
          "2-D &ga[2][3] addend");
    fx = data_fixup_for(&out, cc_find_global(cc, "p2"));
    check(fx && fx->sym == gb && fx->addend == 132,
          "3-D &gb[1][2][3] addend");
    fx = data_fixup_for(&out, cc_find_global(cc, "p3"));
    check(fx && fx->sym == ga && fx->addend == 48,
          "&ga[2][3] - 1 subtracts one element");
    fx = data_fixup_for(&out, cc_find_global(cc, "p4"));
    check(fx && fx->sym == ga && fx->addend == 32,
          "2 + &ga[1][1] adds two elements");
    fx = data_fixup_for(&out, cc_find_global(cc, "p5"));
    check(fx && fx->sym == gb && fx->addend == 124,
          "&gb[1][2][3] - 2 subtracts two elements");
    fx = data_fixup_for(&out, cc_find_global(cc, "p6"));
    check(fx && fx->target_kind == CG_TGT_SYM && fx->sym != NULL &&
              fx->addend == 4,
          "&(*gc)[1] dereferences an array lvalue");
    fx = data_fixup_for(&out, cc_find_global(cc, "p7"));
    check(fx && fx->sym == gb && fx->addend == 8,
          "&(*gb)[0][2] handles a nested dereference");
    fx = data_fixup_for(&out, cc_find_global(cc, "pf"));
    check(fx && fx->target_kind == CG_TGT_SYM && fx->addend == 0 &&
              fx->sym == cc_find_global(cc, "fn"),
          "&fn is a static function address constant");
    fx = data_fixup_for(&out, cc_find_global(cc, "pf2"));
    check(fx && fx->sym == cc_find_global(cc, "fn") && fx->addend == 0,
          "a function designator decays to its address");
    cg_output_free(&out);
    cc_free(cc);
}

/* GNU zero-sized struct/union objects must be complete and emittable. */
static void test_m20_empty_aggregate(void)
{
    CcState *cc = make_cc();
    const char *src =
        "struct Empty { };\n"
        "union EmptyU { };\n"
        "static struct Empty ge;\n"
        "static union EmptyU gu;\n"
        "static struct Empty ge2[2];\n"
        "static int after = 42;\n"
        "int use_local(void) { struct Empty le; le = ge; return 0; }\n";
    CgOutput out;
    Sym *ge;
    int64_t v;
    int ok;

    printf("[test] M20 zero-sized struct/union objects\n");
    check(parse_ok(cc, "m20_empty.c", src),
          "empty struct/union source parses");
    ge = cc_find_global(cc, "ge");
    check(ge && ge->type && ge->type->size == 0 && ge->type->align == 1,
          "empty struct has size 0 and alignment 1");
    check(cc_find_global(cc, "gu") &&
              cc_find_global(cc, "gu")->type->size == 0,
          "empty union has size 0");
    cg_output_init(&out, cc);
    check(cg_generate(cc, &out) == 0 &&
              out.failed == 0,
          "empty struct/union objects code-generate");
    check(cg_find_sym(&out, ge) != NULL,
          "zero-sized .bss symbol is laid out");
    v = global_int(cc, "after", &ok);
    check(ok && v == 42, "object after a zero-sized one is unaffected");
    cg_output_free(&out);
    cc_free(cc);
}

/* Nested braces around a scalar initializer are a warning, not an error. */
static void test_m20_scalar_braces(void)
{
    CcState *cc = make_cc();
    const char *src =
        "static int z1 = {{}};\n"
        "static int z2 = {{5}};\n"
        "static int z3 = {{{7}}};\n"
        "static int z4 = { -3 };\n";
    int64_t v;
    int ok;

    printf("[test] M20 nested braces around scalar initializers\n");
    check(parse_ok(cc, "m20_braces.c", src),
          "nested scalar braces are accepted");
    check(strstr(g_diag, "braces around scalar initializer") != NULL,
          "nested scalar braces warn");
    {
        Sym *z1 = cc_find_global(cc, "z1");
        check(z1 && z1->init && z1->init->kind == INIT_LIST &&
                  init_children(z1->init) == 0,
              "{{}} zero-initializes a scalar");
    }
    v = global_int(cc, "z2", &ok);
    check(ok && v == 5, "{{5}} initializes a scalar");
    v = global_int(cc, "z3", &ok);
    check(ok && v == 7, "{{{7}}} initializes a scalar");
    v = global_int(cc, "z4", &ok);
    check(ok && v == -3, "{-3} initializes a scalar");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m20_braces_bad.c", "int x = {1, 2};\n"),
          "excess scalar initializers stay an error");
    cc_free(cc);
}

/* Pointer targets that differ only in signedness warn (like -Wpointer-sign). */
static void test_m20_pointer_signedness(void)
{
    CcState *cc = make_cc();
    const char *src =
        "static unsigned int *g_up;\n"
        "static int *g_ip;\n"
        "static unsigned char *g_ucp;\n"
        "static char *g_cp;\n"
        "static const int *g_cip;\n"
        "static void take(int *p) { (void)p; }\n"
        "static int *ret(void) { return g_up; }\n"
        "static void body(void) {\n"
        "    g_ip = g_up;\n"
        "    g_cp = g_ucp;\n"
        "    take(g_up);\n"
        "    (void)(g_ip == g_up);\n"
        "    (void)(1 ? g_ip : g_up);\n"
        "    g_cip = g_ip;\n"
        "}\n";

    printf("[test] M20 pointer signedness diagnostics\n");
    check(parse_ok(cc, "m20_ptrsign.c", src),
          "signedness-only pointer mismatches are accepted");
    check(strstr(g_diag, "pointer targets differ in signedness") != NULL,
          "signedness-only pointer mismatch warns");
    cc_free(cc);

    cc = make_cc();
    check(parse_ok(cc, "m20_ptrconst.c",
                   "static int *p;\n"
                   "static const int *cp;\n"
                   "static volatile int *vp;\n"
                   "static void f(void) { cp = p; vp = p; p = p + 0; }\n"),
          "adding const/volatile qualifiers is silently accepted");
    check(strstr(g_diag, "signedness") == NULL,
          "qualification conversions do not warn");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m20_ptrbad1.c",
                    "static double *d;\n"
                    "static int *p;\n"
                    "static void f(void) { p = d; }\n"),
          "int * vs double * stays a hard error");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m20_ptrbad2.c",
                    "static short *s;\n"
                    "static int *p;\n"
                    "static void f(void) { p = s; }\n"),
          "int * vs short * stays a hard error");
    cc_free(cc);

    cc = make_cc();
    check(!parse_ok(cc, "m20_ptrbad3.c",
                    "struct S { int a; };\n"
                    "static struct S *s;\n"
                    "static int *p;\n"
                    "static void f(void) { p = s; }\n"),
          "int * vs struct S * stays a hard error");
    cc_free(cc);
}

static unsigned char *p2a_read_file(const char *path, long *out_len)
{
    FILE *fp = fopen(path, "rb");
    unsigned char *buf;
    long n;

    if (out_len)
        *out_len = 0;
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    n = ftell(fp);
    if (n < 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    buf = (unsigned char *)malloc((size_t)n);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (n > 0 && fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    if (out_len)
        *out_len = n;
    return buf;
}

static unsigned int p2a_adler(const unsigned char *p, long n)
{
    unsigned int s1 = 1, s2 = 0;
    long i;

    for (i = 0; i < n; i++) {
        s1 = (s1 + p[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

static unsigned int p2a_u32(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static void test_phase2a_mex(const char *dir)
{
    CcState *cc;
    CgOutput out;
    char path[512];
    const char *src =
        "#include <minios.h>\n"
        "int main(void) { return (int)minios_gray(64); }\n";
    unsigned char *buf;
    long n;
    unsigned int flags;
    unsigned int image;

    printf("[test] Phase 2A MEX1 emitter\n");
    rt_set_slim(0);
    cc = make_cc();
    check(parse_ok(cc, "p2a_mex.c", src), "MEX1 source parses");
    cg_output_init(&out, cc);
    out.opt_level = 1;
    check(cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0,
          "MEX1 source code-generates");
    out.mex_mode = 1u;
    out.mex_gui = 1u;
    memcpy(out.mex_name, "P2ATEST", 7);
    out.mex_name[7] = '\0';
    snprintf(path, sizeof(path), "%s/p2a_test.MEX", dir);
    check(cg_emit_ump1(cc, &out, path, 0) == 0, "MEX1 emission succeeds");
    check(out.image_size > 32, "MEX1 payload image is nonzero");

    buf = p2a_read_file(path, &n);
    check(buf != NULL && n > 64, "MEX1 output is readable");
    if (buf) {
        check(n == (long)out.image_size + 64,
              "MEX1 file is exactly 64-byte header + payload");
        check(memcmp(buf, "MEX1", 4) == 0, "MEX1 magic");
        check((buf[4] | (buf[5] << 8)) == 1, "MEX1 abi_ver is 1");
        check((buf[6] | (buf[7] << 8)) == 64, "MEX1 header_size is 64");
        flags = p2a_u32(buf + 8);
        check(flags == 0x2u, "MEX1 GUI flag on the full runtime");
        check(p2a_u32(buf + 12) == 0x20u, "MEX1 entry_offset is 0x20");
        image = p2a_u32(buf + 16);
        check(image == out.image_size, "MEX1 image_size matches payload");
        check(p2a_u32(buf + 24) == 0x00100000u, "MEX1 heap hint is 1 MiB");
        check(p2a_u32(buf + 28) == 0u, "MEX1 ro_size is 0");
        check(memcmp(buf + 32, "P2ATEST", 7) == 0 &&
                  buf[32 + 7] == 0,
              "MEX1 app_name from --mex-name");
        check(memcmp(buf + 64, "UMP1", 4) == 0,
              "MEX1 payload is the exact UMP1 image");
        check(p2a_u32(buf + 48) == p2a_adler(buf + 64, (long)image),
              "MEX1 Adler-32 covers the payload");
        free(buf);
    }
    cg_output_free(&out);
    cc_free(cc);

    /* Slim runtime + CLI flag. */
    rt_set_slim(1);
    cc = make_cc();
    check(parse_ok(cc, "p2a_slim.c", src), "slim MEX1 source parses");
    cg_output_init(&out, cc);
    out.opt_level = 1;
    check(cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0,
          "slim MEX1 source code-generates");
    out.mex_mode = 1u;
    out.mex_gui = 0u;
    snprintf(path, sizeof(path), "%s/p2a_slim.MEX", dir);
    check(cg_emit_ump1(cc, &out, path, 0) == 0,
          "slim MEX1 emission succeeds");
    buf = p2a_read_file(path, &n);
    if (buf) {
        flags = p2a_u32(buf + 8);
        check((flags & 0x4u) != 0, "slim MEX1 sets MEX_FLAG_SLIM");
        check((flags & 0x1u) != 0, "CLI MEX1 sets MEX_FLAG_CLI");
        check((flags & 0x2u) == 0, "CLI MEX1 clears MEX_FLAG_GUI");
        check(memcmp(buf + 64, "UMP1", 4) == 0,
              "slim MEX1 payload is a UMP1 image");
        free(buf);
    }
    cg_output_free(&out);
    cc_free(cc);
    rt_set_slim(0);
}

static void test_phase2a_sdk(void)
{
    static const char *const names[] = {
        "minios_yield", "minios_abi_version", "minios_getpid",
        "minios_get_console", "minios_kill", "minios_stop", "minios_cont",
        "minios_reboot", "minios_halt", "minios_theme", "minios_open_win",
        "minios_new_console", "minios_spawn_ex", "minios_stat",
        "minios_readdir", "minios_sysinfo", "minios_task_list",
        "minios_pipe", "minios_poll_ctrl_c", "minios_canvas_blit",
        "minios_canvas_capture", "minios_screen_size"
    };
    const char *src =
        "#include <minios.h>\n"
        "int p2a_use(void) {\n"
        "    struct minios_stat st;\n"
        "    struct minios_dirent de;\n"
        "    struct minios_sysinfo si;\n"
        "    struct minios_taskinfo ti;\n"
        "    struct minios_canvas_event ev;\n"
        "    struct minios_spawn_req req;\n"
        "    int w = 0, h = 0, n = 0;\n"
        "    n += minios_stat(\"X\", &st);\n"
        "    n += minios_readdir(0, &de);\n"
        "    n += minios_sysinfo(&si);\n"
        "    n += minios_task_list(&ti, 1);\n"
        "    n += minios_theme(1);\n"
        "    n += minios_open_win(0);\n"
        "    n += minios_new_console();\n"
        "    n += (int)minios_abi_version();\n"
        "    n += minios_getpid();\n"
        "    n += minios_get_console();\n"
        "    n += minios_kill(-1);\n"
        "    n += minios_stop(-1);\n"
        "    n += minios_cont(-1);\n"
        "    minios_yield();\n"
        "    minios_canvas_blit(0, 0, 1, 1, (const uint8_t *)\"x\");\n"
        "    n += minios_canvas_capture(0);\n"
        "    minios_screen_size(&w, &h);\n"
        "    n += minios_pipe(MINIOS_PIPE_WRITE, 0, \"x\", 1);\n"
        "    n += minios_poll_ctrl_c();\n"
        "    req.name = \"X\";\n"
        "    req.argv = 0;\n"
        "    req.argc = 0;\n"
        "    req.console_id = -1;\n"
        "    req.pipe_in = -1;\n"
        "    req.pipe_out = -1;\n"
        "    req.flags = 0;\n"
        "    n += minios_spawn_ex(&req);\n"
        "    n += (int)minios_rgb(1, 2, 3) + (int)minios_gray(128);\n"
        "    n += MINIOS_EV_KEY + MINIOS_KEY_UP + MINIOS_COL_WHITE;\n"
        "    return n + w + h + _Generic(ev.type, uint32_t: 1, default: 0);\n"
        "}\n";
    CcState *cc;
    int mode;

    printf("[test] Phase 2A <minios.h> SDK exports\n");
    for (mode = 0; mode < 2; mode++) {
        unsigned int i;
        rt_set_slim(mode);
        for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            char msg[128];
            snprintf(msg, sizeof(msg), "%s%s runtime exports %s",
                     mode ? "slim" : "full", "", names[i]);
            check(rt_find_export(names[i]) != 0, msg);
        }
        cc = make_cc();
        check(parse_ok(cc, mode ? "p2a_sdk_slim.c" : "p2a_sdk_full.c", src),
              "complete <minios.h> SDK parses");
        check(cc_find_global(cc, "p2a_use") &&
                  cc_find_global(cc, "p2a_use")->is_defined,
              "SDK consumer function is defined");
        check(cc_find_global(cc, "minios_abi_version") &&
                  cc_find_global(cc, "minios_abi_version")->is_rt,
              "SDK call binds to the runtime export table");
        check(cc_find_global(cc, "MINIOS_EV_KEY") == NULL,
              "SDK constants are macros, not symbols");
        cc_free(cc);
    }
    rt_set_slim(0);
}

static void test_slim_runtime(void)
{
    printf("[test] --slim runtime profile\n");
    check(rt_slim_blob_size() > 0 && rt_slim_blob_size() <= 16384,
          "slim blob size is in 1..16,384 bytes");
    check(!rt_is_slim(), "full runtime is selected by default");
    check(rt_find_export("sin") != 0, "full runtime exports sin");
    check(rt_find_export("scanf") != 0, "full runtime exports scanf");
    check(rt_find_export("printf") != 0, "full runtime exports printf");
    check(rt_blob_size() > rt_slim_blob_size(),
          "full runtime blob is larger than the slim blob");
    check(rt_blob_data() && rt_blob_data()[0] == 'U' &&
              rt_blob_data()[1] == 'M' && rt_blob_data()[2] == 'P' &&
              rt_blob_data()[3] == '1',
          "full runtime blob starts with a UMP1 header");

    rt_set_slim(1);
    check(rt_is_slim(), "rt_set_slim(1) selects the slim runtime");
    check(rt_find_export("printf") != 0, "slim runtime exports printf");
    check(rt_find_export("malloc") != 0, "slim runtime exports malloc");
    check(rt_find_export("minios_canvas_open") != 0,
          "slim runtime exports minios_canvas_open");
    check(rt_find_export("memcpy") != 0, "slim runtime exports memcpy");
    check(rt_find_export("qsort") != 0, "slim runtime exports qsort");
    check(rt_find_export("sin") == 0,
          "slim runtime rejects full-only sin");
    check(rt_find_export("scanf") == 0,
          "slim runtime rejects full-only scanf");
    check(rt_find_export("strftime") == 0,
          "slim runtime rejects full-only strftime");
    check(rt_blob_size() == rt_slim_blob_size(),
          "rt_blob_size() follows the slim selection");
    check(rt_blob_data() == rt_slim_blob_data(),
          "rt_blob_data() follows the slim selection");
    check(rt_blob_data() && rt_blob_data()[0] == 'U' &&
              rt_blob_data()[1] == 'M' && rt_blob_data()[2] == 'P' &&
              rt_blob_data()[3] == '1',
          "slim runtime blob starts with a UMP1 header");

    rt_set_slim(0);
    check(!rt_is_slim(), "rt_set_slim(0) restores the full runtime");
    check(rt_find_export("sin") != 0,
          "full runtime exports sin again after reset");
    check(rt_find_export("scanf") != 0,
          "full runtime exports scanf again after reset");
    check(rt_blob_size() > rt_slim_blob_size(),
          "rt_blob_size() returns to the full runtime");
}

int main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : ".";
    printf("MiniCC frontend test suite\n");
    printf("scratch directory: %s\n", dir);
    test_macros();
    test_preprocessor_expressions();
    test_builtin_headers();
    test_c23_complex();
    test_all_standard_headers();
    test_struct_union_enum();
    test_function_pointers();
    test_initializers_and_frames();
    test_multi_file(dir);
    test_multi_tu_isolation(dir);
    test_error_diagnostics();
    test_strings_and_declarators();
    test_statements();
    test_macro_and_include_api(dir);
    test_literals();
    test_long_long_frontend();
    test_floating_point_frontend();
    test_struct_value_semantics();
    test_c99_designated_and_compound();
    test_c99_designator_errors();
    test_c99_bitfields();
    test_c99_bitfield_errors();
    test_c99_vla_and_c99_keywords();
    test_c99_vla_errors();
    test_c11_anonymous_members();
    test_c11_anonymous_member_errors();
    test_c11_static_assert();
    test_c11_noreturn_thread_local();
    test_c11_alignof_alignas();
    test_m17a_gnu_attributes();
    test_m17b_inline_asm();
    test_m19_asm();
    test_m18_opt();
    test_m18_addc_byte_load();
    test_xf004_volatile_rmw();
    test_c11_generic();
    test_c11_utf_literals();
    test_c23_lex_keywords();
    test_c23_preprocessor_m9b(dir);
    test_c23_attributes_m9c();
    test_c11_atomic();
    test_c17_std_macros();
    test_full_program();
    test_m10a_c23_types();
    test_m10b_constexpr();
    test_m10c_bitint();
    test_m10d_util();
    test_m11a_lib();
    test_m11b_lib();
    test_m15a_n3220();
    test_m20_bitfield_promotion();
    test_m20_addr_const();
    test_m20_empty_aggregate();
    test_m20_scalar_braces();
    test_m20_pointer_signedness();
    test_slim_runtime();
    test_phase2a_sdk();
    test_phase2a_mex(dir);
    printf("\n%d checks, %d failure%s\n", g_checks, g_failures,
           g_failures == 1 ? "" : "s");
    if (g_failures == 0)
        printf("FRONTEND PASS\n");
    else
        printf("FRONTEND FAIL\n");
    return g_failures == 0 ? 0 : 1;
}