/* MiniCC compiler frontend - public types and interfaces (Milestone M3).
 *
 * 100% original MIT code.  This header is shared by the host frontend test
 * and by the freestanding CC.BIN build, so it only uses the small subset of
 * C11 that the MiniCC runtime headers provide.
 *
 * The data model is deliberately ILP32 and codegen-friendly (Milestone M4):
 *   char=1, short=2, int=4, long=4, long long=8, pointer=4, enum=4.
 * C23 fixed-underlying-type enums (`enum E : uint8_t`, M10a) instead use the
 * size/alignment/signedness of their declared integer type, and an ordinary
 * enum whose enumerators do not fit int widens to 32-bit unsigned or 64-bit
 * (ISO C23 6.7.3.3, M15a).
 * `long long` / `unsigned long long` are 8 bytes with 4-byte alignment, as
 * required by the i386 System V ABI; 64-bit code generation arrives in M6c.
 * Local variables carry negative EBP-relative offsets; cdecl parameters carry
 * positive offsets starting at +8.  Structures/unions record every member
 * offset and the aggregate alignment.  A single CcState may parse several
 * source files into one translation unit; `cc_reset_tu` (M13a) starts a new
 * one so that each `.c` file gets its own macros, typedefs, tags and `static`
 * names while external-linkage names stay shared.
 */
#ifndef MINICC_MINICC_H
#define MINICC_MINICC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CC_MAX_INCLUDE_DEPTH 16
#define CC_MAX_INCLUDE_DIRS  16
#define CC_MAX_MACRO_DEPTH   200
#define CC_MAX_ERRORS        100

/* ISO C23 `_BitInt(N)` support (M10c).  BITINT_MAXWIDTH is exposed through
 * <limits.h>; the backend carries at most eight little-endian 32-bit words. */
#define CC_BITINT_MAXWIDTH 256
#define CC_BITINT_MAXWORDS (CC_BITINT_MAXWIDTH / 32)

/* ------------------------------------------------------------------ */
/* Growable byte buffer                                                */
/* ------------------------------------------------------------------ */

typedef struct Buf {
    char *data;
    int len;
    int cap;
} Buf;

void buf_init(Buf *b);
void buf_free(Buf *b);
void buf_reserve(Buf *b, int extra);
void buf_putc(Buf *b, int c);
void buf_put(Buf *b, const void *p, int n);
void buf_puts(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...);

/* ------------------------------------------------------------------ */
/* Tokens                                                              */
/* ------------------------------------------------------------------ */

typedef enum TokKind {
    TK_EOF = 0,
    TK_IDENT,
    TK_NUM,
    TK_FNUM,        /* floating-point constant (M6d) */
    TK_STR,
    TK_NL,
    TK_LPAREN,
    TK_RPAREN,
    TK_LBRACE,
    TK_RBRACE,
    TK_LBRACKET,
    TK_RBRACKET,
    TK_SEMI,
    TK_COMMA,
    TK_DOT,
    TK_ARROW,
    TK_ELLIPSIS,
    TK_PLUS,
    TK_MINUS,
    TK_STAR,
    TK_SLASH,
    TK_PERCENT,
    TK_AMP,
    TK_PIPE,
    TK_CARET,
    TK_LAND,
    TK_LOR,
    TK_TILDE,
    TK_BANG,
    TK_QUESTION,
    TK_COLON,
    TK_ASSIGN,
    TK_EQ,
    TK_NE,
    TK_LT,
    TK_LE,
    TK_GT,
    TK_GE,
    TK_SHL,
    TK_SHR,
    TK_INC,
    TK_DEC,
    TK_ADD_ASSIGN,
    TK_SUB_ASSIGN,
    TK_MUL_ASSIGN,
    TK_DIV_ASSIGN,
    TK_MOD_ASSIGN,
    TK_AND_ASSIGN,
    TK_OR_ASSIGN,
    TK_XOR_ASSIGN,
    TK_SHL_ASSIGN,
    TK_SHR_ASSIGN,
    TK_HASH,
    TK_HASHHASH,
    /* Preprocessor-internal placemarker token (C23 __VA_OPT__ / ## rules).
     * It never reaches the parser: macro expansion strips every occurrence
     * before the final token stream is emitted. */
    TK_PLACEMARKER,
    /* Source character with no C token spelling (for example the `$` and `{}`
     * of a Tcl script inside `#if 0`).  The lexer keeps it as a token so the
     * preprocessor can drop it with the rest of an inactive group; active
     * code still gets the ISO "stray character in program" diagnostic. */
    TK_STRAY
} TokKind;

/* C11 string/character literal encoding prefixes (M8c):
 *   STR_NONE  "..."   ordinary (byte) string / character constant
 *   STR_UTF8  u8"..."
 *   STR_UTF16 u"..." / u'...'   (char16_t, unsigned short)
 *   STR_UTF32 U"..." / U'...'   (char32_t, unsigned int)
 *   STR_WIDE  L"..." / L'...'   (wchar_t, int)
 * `str_enc` is also carried by TK_NUM char-literal tokens so the parser can
 * give u'x' the type unsigned short, U'x' unsigned int and L'x' int. */
typedef enum StrEnc {
    STR_NONE = 0,
    STR_UTF8,
    STR_UTF16,
    STR_UTF32,
    STR_WIDE
} StrEnc;

typedef struct Token {
    TokKind kind;
    const char *file;
    int line;
    int col;
    char *text;        /* spelling; identifiers/numbers/strings only */
    int len;           /* byte length for TK_STR, strlen otherwise */
    int str_enc;       /* StrEnc prefix for TK_STR / character-literal TK_NUM */
    /* M8c: exact literal contents as a list of 32-bit items.  A non-negative
     * item is a Unicode code point (raw source character or \u/\U escape);
     * an item with the high bit set is a numeric escape whose value is
     * item & 0x7FFFFFFF (\xNN, octal, and the simple escapes).  Keeping the
     * two kinds apart is what makes `u"\x1234"` a single char16_t code unit
     * while `u"\u1234"` is a code point, and it lets adjacent literals of
     * different prefixes be concatenated before the final encoding. */
    unsigned int *units;
    int nunits;
    int64_t ival;      /* TK_NUM value (raw 64-bit bit pattern) */
    int is_unsigned;   /* TK_NUM suffix / range */
    int is_llong;      /* TK_NUM has long long / unsigned long long type */
    int is_long;       /* TK_NUM has long / unsigned long type (L suffix) */
    /* ISO C23 `_BitInt` literal suffixes wb/WB/uwb/UWB/wbu/WBU (M10c).
     * `bitint_width` is non-zero for such a literal and holds the minimal
     * width required by 6.4.4.1; `big_words` holds the little-endian value. */
    int bitint_width;
    uint32_t big_words[CC_BITINT_MAXWORDS];
    int is_big_lit;    /* TK_NUM value does not fit in 64 bits */
    double fval;       /* TK_FNUM value, already rounded to float if 'f' */
    int is_float_lit;  /* TK_FNUM: 'f'/'F' suffix (float) vs double */
    int at_bol;        /* first token of a logical source line */
    int space_before;  /* whitespace/comment before this token */
    int bad_num;       /* malformed pp-number, only an error if it survives
                        * preprocessing (needed for `a##b` token pasting) */
    /* ISO C23 6.10.4.2 "blue paint": a macro name found while its own
     * replacement list is rescanned is permanently unavailable for further
     * replacement.  Keeping the names on the token (instead of a transient
     * per-macro flag) is required for nested invocations such as F(F(2)). */
    const char *paint[4];
} Token;

typedef struct TokenVec {
    Token *data;
    int len;
    int cap;
} TokenVec;

void tokvec_init(TokenVec *v);
void tokvec_free(TokenVec *v);
void tokvec_push(TokenVec *v, const Token *t);
void tokvec_push_copy(TokenVec *v, const Token *t, const Token *loc);

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

typedef enum TypeKind {
    TY_VOID = 0,
    TY_BOOL,
    TY_CHAR,
    TY_SHORT,
    TY_INT,
    TY_LONG,
    TY_LLONG,
    TY_PTR,
    TY_ARRAY,
    TY_FUNC,
    TY_STRUCT,
    TY_UNION,
    TY_ENUM,
    TY_FLOAT,       /* IEEE-754 binary32, size 4, align 4 */
    TY_DOUBLE,      /* IEEE-754 binary64, size 8, align 4 (i386 SysV);
                     * `long double` also maps here because the MiniOS x87
                     * FPU runs in 53-bit precision mode (control word 0x027F). */
    TY_NULLPTR      /* C23 `nullptr_t` (ISO C23 6.2.5): size 4, align 4,
                     * complete.  It is a distinct scalar type that converts
                     * implicitly to pointers and bool, never to integers. */
    ,TY_BITINT      /* ISO C23 `_BitInt(N)` bit-precise integer (M10c).
                     * `bitint_width` holds N; size/align follow the i386
                     * System V ABI rules below. */
    ,TY_CFLOAT      /* ISO C23 `float _Complex` (M15d): 8 bytes, align 4,
                     * laid out exactly like `float[2]` = { re, im }. */
    ,TY_CDOUBLE     /* ISO C23 `double _Complex` / `long double _Complex`
                     * (M15d): 16 bytes, align 4, laid out exactly like
                     * `double[2]` = { re, im }.  `long double` maps to double
                     * because MiniOS runs the x87 in 53-bit precision. */
} TypeKind;

typedef struct Type Type;
typedef struct Member Member;

struct Member {
    char *name;
    Type *type;
    int offset;         /* byte offset from the aggregate base */
    int index;
    Member *next;
    /* C99 bit-fields (M7c).  `bf_unit_size` is the storage-unit width in
     * bytes (1/2/4/8) taken from the declared type; the field occupies
     * `bit_width` bits starting at `bit_offset` inside that unit. */
    unsigned is_bitfield : 1;
    int bit_offset;
    int bit_width;
    int bf_unit_size;
    int explicit_align; /* C11 `_Alignas` on this member (M8b); 0 = none.
                         * The member offset is aligned to
                         * max(cc_type_align(type), explicit_align) and the
                         * enclosing aggregate's alignment is raised to match. */
    unsigned is_packed : 1; /* M17a: GNU `__attribute__((packed))` on this
                             * field gives it alignment 1. */
};

struct Type {
    TypeKind kind;
    int size;           /* sizeof; 0 for incomplete/void/function */
    int align;
    unsigned is_unsigned : 1;
    unsigned is_const    : 1;
    unsigned is_atomic   : 1;   /* C11 `_Atomic` qualified type (M8d): the
                                 * object has atomic semantics.  Lvalue
                                 * conversion strips this top-level flag. */
    unsigned is_complete : 1;
    unsigned is_packed   : 1;   /* GNU `__attribute__((packed))` on a
                                 * struct/union (M17a): members are laid out
                                 * with alignment 1 and no tail padding. */
    unsigned is_variadic : 1;
    unsigned is_unsized  : 1;   /* array created with an incomplete length */
    unsigned is_vla      : 1;   /* C99 variable-length array (M7d): the byte
                                 * size is only known at run time */
    unsigned is_plain_char : 1; /* plain `char` is a distinct type from
                                 * `signed char` / `unsigned char`
                                 * (C11 6.2.5p15; used by _Generic, M8b) */
    unsigned is_nodiscard : 1;  /* C23 `[[nodiscard]]` attribute on a
                                 * struct/union/enum type (M9c): discarding a
                                 * function result of this type warns. */
    unsigned has_fixed_under : 1; /* C23 `enum E : T` fixed underlying type
                                   * (M10a).  `enum_under` is T and the enum's
                                   * size/align/signedness mirror it. */
    unsigned enum_defined : 1;  /* C23 enum has seen its `{ ... }` body.
                                 * A fixed-underlying forward declaration is
                                 * complete but may still be defined later. */
    Type *enum_under;   /* C23 fixed underlying integer type (M10a) */
    Type *base;         /* pointer/array element, function return type */
    int array_len;      /* -1 = incomplete array */
    int bitint_width;   /* TY_BITINT: declared width N (ISO C23 6.2.5) */
    /* ISO C 6.3.1.1(2) integer promotions need the declared width of a
     * bit-field.  A bit-field member access expression carries a shallow
     * clone of the declared type with this set to the member's width so
     * `promote_int` can apply the "as restricted by the width" rule.
     * 0 marks an ordinary (non-bit-field) type. */
    int bitfield_width;
    /* C99 VLA bookkeeping (M7d).  `vla_len` is the run-time length expression
     * of this array dimension (NULL for a fixed-length outer array whose
     * element type is itself a VLA).  `vla_size_off` is the EBP-relative
     * hidden frame slot holding the run-time byte size of this type and
     * `vla_dim_off` the slot holding its run-time element count. */
    struct Node *vla_len;
    int vla_size_off;
    int vla_dim_off;
    Member *members;    /* struct/union members */
    int n_members;
    Type **params;      /* function parameter types */
    int nparams;
    char *tag_name;     /* struct/union/enum tag, if any */
    Type *tag_next;     /* next tag in the current namespace */
    /* Qualifier clones of an aggregate tag.  `const struct S *` is represented
     * by a shallow copy carrying is_const, so a later definition of the tag
     * must publish its completed member list to every such copy. */
    Type *qual_owner;   /* canonical tagged type this clone belongs to */
    Type *qual_clones;  /* clones linked from the canonical type */
    Type *qual_clone_next;
};

/* ------------------------------------------------------------------ */
/* Symbols                                                             */
/* ------------------------------------------------------------------ */

typedef enum SymKind {
    SYM_VAR = 0,
    SYM_FUNC,
    SYM_TYPEDEF,
    SYM_ENUM_CONST
} SymKind;

typedef struct InitItem InitItem;
typedef struct StrLit StrLit;
typedef struct Node Node;
typedef struct Sym Sym;

struct StrLit {
    char *data;         /* decoded bytes, always NUL-terminated */
    int len;            /* including the 1/2/4-byte terminating NUL */
    int elem_size;      /* 1 (char/u8), 2 (char16_t) or 4 (char32_t/wchar_t) */
    StrEnc enc;         /* originating string literal prefix (M8c) */
    int label_id;
    StrLit *next;
};

typedef enum InitItemKind {
    INIT_EXPR = 0,
    INIT_LIST,
    INIT_STR
} InitItemKind;

struct InitItem {
    InitItemKind kind;
    Node *expr;
    InitItem *children; /* first child for INIT_LIST */
    InitItem *children_tail; /* last child; keeps appends O(1) (M13c) */
    InitItem *next;     /* sibling */
    int index;          /* array index or member index */
    int offset;         /* absolute byte offset from the root object */
    StrLit *str;        /* INIT_STR */
    int str_len;        /* bytes to copy for INIT_STR */
    Member *bf_member;  /* M7c: non-NULL when this item initializes a bit-field
                         * subobject; carries the exact bit_offset/bit_width/
                         * bf_unit_size for both .data and ND_INIT emission. */
};

struct Sym {
    char *name;
    Type *type;
    SymKind kind;

    unsigned is_local   : 1;
    unsigned is_param   : 1;
    unsigned is_static  : 1;
    unsigned is_extern  : 1;
    unsigned is_defined : 1;
    unsigned is_rt      : 1;
    unsigned has_init   : 1;
    unsigned is_tentative : 1;
    unsigned is_inline  : 1;    /* C99 `inline` function specifier (M7d) */
    unsigned is_noreturn : 1;   /* C11 `_Noreturn` function specifier (M8a)
                                 * and C23 `[[noreturn]]` (M9c) */
    unsigned is_deprecated : 1; /* C23 `[[deprecated]]` (M9c) */
    unsigned is_nodiscard : 1;  /* C23 `[[nodiscard]]` (M9c) */
    unsigned is_thread_local : 1; /* C11 `_Thread_local` (M8a; single-threaded
                                   * MiniOS gives it static storage duration) */
    unsigned is_overaligned : 1; /* C11 `_Alignas` / over-aligned aggregate
                                  * local (M8b): the object lives in an
                                  * aligned stack buffer and `offset` holds
                                  * the EBP-relative pointer slot. */
    unsigned is_constexpr : 1;  /* C23 `constexpr` object (M10b): the object
                                 * also has a compile-time byte image in
                                 * `ce_data` for constant expressions. */
    unsigned tu_hidden : 1;     /* M13a: file-scope name belonging to an
                                 * earlier translation unit (a `static`
                                 * object/function, a typedef or an enum
                                 * constant).  Name lookup skips it, but it
                                 * stays on the CcState global list so code
                                 * generation still lays it out and emits it. */

    int offset;         /* local: EBP-relative; param: positive; global: 0 */
    int raw_offset;     /* over-aligned local: EBP-relative unaligned buffer */
    int explicit_align; /* C11 `_Alignas` requested value (M8b); 0 = none.
                         * Effective alignment is
                         * max(cc_type_align(type), explicit_align). */
    int param_index;    /* 0..n-1, or -1 */
    int64_t enum_val;   /* enumerator value (M10a: full 64-bit precision) */
    unsigned int rt_addr;
    int tu_decl;        /* M13a: CcState tu_id of the translation unit that
                         * last declared this name.  A declaration from an
                         * earlier unit is a fresh declaration as far as ISO C
                         * 6.2.7 is concerned: the types are never compared
                         * across translation units, the name is simply
                         * linked. */

    InitItem *init;     /* global/local scalar or aggregate initializer */
    StrLit *str_init;   /* char[] = "..." shortcut */
    /* C23 `constexpr` object storage (M10b).  `ce_data` is a zero-filled
     * little-endian i386 byte image of exactly `ce_size` bytes, built once
     * at declaration time; constant-expression evaluation and .data emission
     * both read it. */
    unsigned char *ce_data;
    int ce_size;
    Node *body;         /* function body */
    Sym *params;        /* first parameter (linked via next_local) */
    Sym *locals;        /* all params + locals (linked via next_local) */
    int frame_size;
    int defined_line;

    char *asm_label;    /* optional unique label for static locals */
    char *deprecated_msg; /* optional [[deprecated("reason")]] text (M9c) */
    char *nodiscard_msg;  /* optional [[nodiscard("reason")]] text (M9c) */

    Sym *next;          /* current lexical scope chain */
    Sym *next_global;   /* CcState global list */
    Sym *next_local;    /* function locals list */
    Sym *next_param;    /* function parameter list */
};

/* ------------------------------------------------------------------ */
/* AST                                                                 */
/* ------------------------------------------------------------------ */

typedef enum NodeKind {
    ND_NULL = 0,
    ND_NUM,
    ND_FNUM,        /* floating-point literal (M6d) */
    ND_STR,
    ND_VAR,
    ND_BIN,
    ND_UN,
    ND_ASSIGN,
    ND_COND,
    ND_COMMA,
    ND_CALL,
    ND_MEMBER,
    ND_CAST,
    ND_SIZEOF,
    ND_INDEX,
    ND_INIT,        /* local declaration initializer */
    ND_BLOCK,
    ND_IF,
    ND_WHILE,
    ND_FOR,
    ND_DO,
    ND_SWITCH,
    ND_CASE,
    ND_BREAK,
    ND_CONTINUE,
    ND_RETURN,
    ND_GOTO,
    ND_LABEL,
    ND_EXPR_STMT,
    ND_COMPOUND,    /* C99 compound literal: an anonymous lvalue object (M7b) */
    ND_VLA_DECL,    /* C99 VLA: evaluate dimensions / allocate stack (M7d) */
    ND_ATOMIC,      /* C11 <stdatomic.h> compiler builtin (M8d) */
    ND_UNREACHABLE, /* ISO C23 `unreachable()`: emits `ud2` (M10d) */
    ND_CKD_OP,      /* ISO C23 <stdckdint.h> checked arithmetic (M10d) */
    ND_VA_START,    /* ISO C23 `__builtin_va_start(ap)` (M15a):
                     * `ival` is the EBP-relative offset of the first
                     * variadic argument; `lhs` is the `ap` lvalue. */
    ND_COMPLEX      /* ISO C23 `__builtin_complex(re, im)` (M15d):
                     * `lhs` is the real part, `rhs` the imaginary part. */
    ,ND_ASM         /* GNU extended inline assembly (M17b).  `asm_text` is the
                     * decoded template; `asm_ops[0..asm_nouts-1]` are output
                     * operands and the rest are inputs. */
} NodeKind;

/* One GCC extended-inline-assembly operand (M17b/M19a).  `name` is the
 * optional symbolic `[name]` operand, `cons` the decoded constraint string
 * ("=&r", "+m", "0", "Nd", "i", ...).  The parser records the operand
 * expression and a private frame slot; the backend fills in `reg`, `is_mem`
 * and `width` when it lowers the statement. */
typedef struct AsmOperand {
    char name[32];          /* optional `[name]` symbolic operand */
    char cons[16];          /* constraint string */
    Node *expr;
    int is_out;
    int is_rw;              /* `+` read-write constraint */
    int is_earlyclobber;    /* `&` modifier */
    int is_mem;
    int is_imm;             /* i/n/I/J/K/M/N immediate operand */
    int is_x87;             /* M19b: `t` / `f` x87 stack operand */
    int match_op;           /* `"0".."9"` / `"[name]"` match index, or -1 */
    int reg;
    int reg_hi;             /* 64-bit `"A"`: high half (edx), or -1 */
    int slot;
    int slot_hi;            /* extra 4-byte slot for a 64-bit operand */
    int width;
    int64_t imm_val;
    Sym *imm_sym;
    int imm_has_val;
} AsmOperand;

/* One of the ISO C23 <stdckdint.h> checked integer operations (M10d). */
typedef enum CkdOp {
    CKD_ADD = 0,
    CKD_SUB,
    CKD_MUL
} CkdOp;

/* One of the C11 atomic compiler builtins implemented under the
 * `__c11_atomic_*` spelling (M8d). */
typedef enum AtomicOp {
    AT_INIT = 0,
    AT_LOAD,
    AT_STORE,
    AT_XCHG,
    AT_CMPXCHG,
    AT_FETCH_ADD,
    AT_FETCH_SUB,
    AT_FETCH_OR,
    AT_FETCH_XOR,
    AT_FETCH_AND,
    AT_THREAD_FENCE,
    AT_SIGNAL_FENCE,
    AT_IS_LOCK_FREE
} AtomicOp;

typedef enum Op {
    OP_NONE = 0,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_MOD,
    OP_AND,
    OP_OR,
    OP_XOR,
    OP_SHL,
    OP_SHR,
    OP_EQ,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE,
    OP_LAND,
    OP_LOR,
    OP_NOT,
    OP_BITNOT,
    OP_NEG,
    OP_POS,
    OP_REAL,        /* ISO C23/C99 `__real__` (M15d): real part of a complex
                     * value, or the value itself for a real operand. */
    OP_IMAG,        /* `__imag__`: imaginary part (0 for a real operand). */
    OP_DEREF,
    OP_ADDR,
    OP_PRE_INC,
    OP_PRE_DEC,
    OP_POST_INC,
    OP_POST_DEC,
    OP_ASSIGN,
    OP_ADD_ASSIGN,
    OP_SUB_ASSIGN,
    OP_MUL_ASSIGN,
    OP_DIV_ASSIGN,
    OP_MOD_ASSIGN,
    OP_AND_ASSIGN,
    OP_OR_ASSIGN,
    OP_XOR_ASSIGN,
    OP_SHL_ASSIGN,
    OP_SHR_ASSIGN
} Op;

struct Node {
    NodeKind kind;
    Op op;
    Type *type;
    const char *file;
    int line;
    int col;

    Node *lhs;
    Node *rhs;
    Node *cond;
    Node *then;
    Node *els;
    Node *init;
    Node *inc;
    Node *body;
    Node *args;      /* call arguments, linked via next */
    Node *next;      /* statement/argument list link */
    Node *link;      /* label/goto bookkeeping link */

    Sym *sym;
    Member *member;
    StrLit *strlit;
    InitItem *init_items;
    Type *cast_ty;

    char *name;      /* identifier, label name */
    int64_t ival;
    uint64_t uval;
    double fval;     /* ND_FNUM value */
    int is_unsigned;
    int label_id;
    int64_t case_value;  /* full width: an ordinary C23 enum may need 64 bits */
    int is_default;
    int scale;       /* pointer arithmetic element size */
    int atomic_op;   /* ND_ATOMIC: one of AtomicOp */
    int ckd_op;      /* ND_CKD_OP: one of CkdOp (M10d) */
    int sret_off;    /* ND_CALL returning struct/union: EBP-relative slot
                      * holding the hidden return-value temporary (M7a) */
    int assign_off;  /* ND_ASSIGN: EBP-relative slot holding the destination
                      * address so it survives a setjmp()/longjmp() on the
                      * right-hand side (M11b) */
    /* C99 VLA support (M7d). */
    int scale_off;   /* non-zero: pointer arithmetic/stride comes from the
                      * run-time value in [ebp+scale_off] (a VLA size slot) */
    int saved_esp_off; /* ND_BLOCK: hidden frame slot holding the ESP value
                        * captured on block entry (stack restoration) */
    int vla_depth;   /* ND_LABEL/ND_GOTO: number of enclosing VLA blocks */
    unsigned has_vla : 1; /* ND_BLOCK declares at least one VLA */
    unsigned vla_zero_init : 1; /* C23 ND_VLA_DECL: `int v[n] = {};` (M9c) */
    /* ISO C23 wide `_BitInt` (N > 64) value storage (M10c).  Wide values are
     * materialized in EBP-relative frame temporaries; these slots are
     * allocated by the parser. */
    int bi_off;      /* result / old-value temporary, EBP-relative */
    int bi_tmp1;     /* converted left operand / source temporary */
    int bi_tmp2;     /* converted right operand temporary */
    uint32_t big_words[CC_BITINT_MAXWORDS]; /* ND_NUM wide literal payload */
    int is_big_lit;  /* ND_NUM: big_words is valid (value > 64 bits) */
    /* ISO C23 `_Complex` frame temporaries (M15d).  Complex values use the
     * aggregate address-valued convention exactly like wide `_BitInt`:
     * every complex expression leaves its address in EAX.  `cx_off` is the
     * result slot; `cx_tmp1` / `cx_tmp2` hold converted operands. */
    int cx_off;
    int cx_tmp1;
    int cx_tmp2;
    /* M17b/M19a GNU extended inline assembly. */
    char *asm_text;         /* raw decoded template (%% kept for M19a) */
    AsmOperand *asm_ops;    /* outputs[0..asm_nouts-1], then inputs */
    int asm_nops;
    int asm_nouts;
    unsigned int asm_clobber_mask; /* bits 0..7 GPRs, 8 cc, 9 memory, 10 x87 */
    char **asm_goto_labels; /* `asm goto` C label names */
    int asm_ngoto;
    unsigned asm_extended : 1;    /* at least one `:` operand section */
    unsigned asm_is_volatile : 1;
    unsigned asm_is_goto : 1;
    int asm_dialect;        /* -1 = global -masm, 0 = AT&T, 1 = Intel */
};

/* One file-scope GNU top-level `asm("...")` block (M19a), including the
 * contents of a separately supplied `.s` / `.S` source file.  Blocks keep
 * their source order through `top_asms_tail`. */
typedef struct TopAsm {
    char *text;
    const char *file;
    int line;
    int dialect;            /* -1 = inherit -masm, 0 = AT&T, 1 = Intel */
    struct TopAsm *next;
} TopAsm;

/* ------------------------------------------------------------------ */
/* Macros (preprocessor)                                               */
/* ------------------------------------------------------------------ */

typedef struct MacroParam {
    char *name;
    struct MacroParam *next;
} MacroParam;

typedef struct Macro {
    char *name;
    int is_function;
    int is_variadic;
    int nparams;
    MacroParam *params;
    TokenVec body;
    int expanding;
    struct Macro *next;
} Macro;

/* M13a: one recorded "initial" macro definition (predefined macro or a
 * command-line `-D` option).  Each translation unit starts from exactly this
 * set, so `#define`s made by one `.c` file never leak into the next one. */
typedef struct MacroBase {
    char *name;
    char *value;        /* replacement text, "" for a bare -DNAME */
    struct MacroBase *next;
} MacroBase;

/* ------------------------------------------------------------------ */
/* Compiler state                                                      */
/* ------------------------------------------------------------------ */

typedef struct ArenaBlock {
    struct ArenaBlock *next;
    int cap;
    int used;
    char *data;
} ArenaBlock;

typedef struct CcState {
    /* Memory management */
    ArenaBlock *arena;

    /* Diagnostics */
    int error_count;
    void (*diag_fn)(void *ud, const char *msg);
    void *diag_ud;

    /* Preprocessor */
    Macro *macros;
    MacroBase *macro_base;  /* predefined + `-D` definitions (M13a) */
    char *include_dirs[CC_MAX_INCLUDE_DIRS];
    int n_include_dirs;
    int include_depth;

    /* Namespaces */
    Sym *globals;      /* file-scope symbols */
    Type *tags;        /* file-scope struct/union/enum tags */

    /* String literals */
    StrLit *strlits;
    int next_str_label;
    int next_static_label;

    /* Primitive types */
    Type *ty_void;
    Type *ty_bool;
    Type *ty_char;
    Type *ty_uchar;
    Type *ty_short;
    Type *ty_ushort;
    Type *ty_int;
    Type *ty_uint;
    Type *ty_long;
    Type *ty_ulong;
    Type *ty_llong;
    Type *ty_ullong;
    Type *ty_float;
    Type *ty_double;
    Type *ty_cfloat;    /* ISO C23 `float _Complex` (M15d) */
    Type *ty_cdouble;   /* ISO C23 `double _Complex` (M15d) */
    Type *ty_nullptr;   /* C23 nullptr_t (M9a) */

    /* Per-file scratch (diagnostics) */
    const char *cur_file;
    int cur_line;
    int cur_col;

    /* M13a: translation-unit counter.  Incremented by `cc_reset_tu`; used to
     * tell a fresh declaration from a redeclaration inside one unit. */
    int tu_id;

    /* ISO C23 6.10.10.2 `__DATE__` / `__TIME__` snapshots (M15a).  They are
     * filled once per translation unit by cc_init_datetime(): a 11-character
     * "Mmm dd yyyy" spelling and an 8-character "hh:mm:ss" spelling, both
     * without the surrounding quotes, plus their terminating NUL. */
    char date_str[12];
    char time_str[9];

    /* M19a: file-scope top-level assembly + -masm=intel|att selection. */
    TopAsm *top_asms;
    TopAsm *top_asms_tail;
    int asm_intel;
} CcState;

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

CcState *cc_new(void);
void cc_free(CcState *cc);

int cc_add_include_dir(CcState *cc, const char *dir);
int cc_define_macro(CcState *cc, const char *name, const char *value);
/* ISO C17/C11 predefined feature-test macros (M8c/M8e). */
void cc_predefine_std_macros(CcState *cc);

/* ISO C23 6.10.10.2 `__DATE__` / `__TIME__` snapshots (M15a).  Called by
 * cc_new() and again by cc_reset_tu() so each translation unit sees one fixed
 * compile date/time. */
void cc_init_datetime(CcState *cc);

/* Parse one source file (or in-memory text) into the shared translation unit.
 * Returns 0 on success, non-zero if diagnostics were emitted. */
int cc_parse_file(CcState *cc, const char *path, const char *display_name);
int cc_parse_text(CcState *cc, const char *name, const char *text);

/* M19a: append one file-scope assembly block (preserving source order).
 * `text` is copied into the CcState arena. */
int cc_add_top_asm(CcState *cc, const char *text, const char *file, int line,
                   int dialect);

/* M19a: read a `.s` (preprocess == 0) or `.S` (preprocess != 0) assembly
 * source file into the top-level assembly list.  The `.S` path performs its
 * own line-oriented preprocessor so assembly spelling ($0x80, %eax, ...) is
 * preserved verbatim. */
int cc_parse_asm_file(CcState *cc, const char *path, const char *display_name,
                      int preprocess);

/* M13a: translation-unit isolation for multi-file compilation.
 *
 * `cc_parse_text` / `cc_parse_file` keep appending to one shared translation
 * unit (deliberate frontend-test behaviour).  `cc_reset_tu` starts a fresh
 * translation unit inside the same CcState:
 *   - the macro table is restored to the predefined + command-line `-D` set,
 *     dropping every macro the previous file defined or `#undef`ed;
 *   - file-scope tags (struct/union/enum) are detached from the active tag
 *     namespace;
 *   - file-scope `static` functions/objects, typedefs and enum constants stay
 *     on the CcState global list (so they are still emitted by the code
 *     generator) but are flagged `tu_hidden`, which makes name lookup skip
 *     them.  Distinct Sym objects therefore give two files' identically named
 *     `static` functions/objects independent .text/.data/.bss locations.
 * External-linkage declarations and definitions are untouched, so `extern`
 * references in one file still bind to definitions in another (and tentative
 * definitions merge).
 *
 * `cc_parse_tu_file` = `cc_reset_tu` + `cc_parse_file`. */
void cc_reset_tu(CcState *cc);
int cc_parse_tu_file(CcState *cc, const char *path, const char *display_name);
int cc_error_count(const CcState *cc);
void cc_set_diag(CcState *cc, void (*fn)(void *ud, const char *msg), void *ud);

Sym *cc_find_global(CcState *cc, const char *name);
Type *cc_find_tag(CcState *cc, const char *name);

/* Memory */
void *cc_alloc(CcState *cc, int size);
char *cc_strdup(CcState *cc, const char *s);
char *cc_strndup(CcState *cc, const char *s, int len);

/* Diagnostics: prints "file:line:col: error: message". */
void cc_error(CcState *cc, const char *file, int line, int col,
              const char *fmt, ...);
/* Non-fatal diagnostics (M9b #warning): prints
 * "file:line:col: warning: message" and does NOT bump cc->error_count. */
void cc_warn(CcState *cc, const char *file, int line, int col,
             const char *fmt, ...);

/* Type helpers */
Type *cc_type_ptr(CcState *cc, Type *base);
Type *cc_type_array(CcState *cc, Type *base, int len);
Type *cc_type_func(CcState *cc, Type *ret, Type **params, int nparams,
                   int variadic);
Type *cc_type_qual(CcState *cc, Type *base, int is_const);
Type *cc_type_atomic(CcState *cc, Type *base);
Type *cc_decay(CcState *cc, Type *ty);
Type *cc_type_member(Type *ty, const char *name);
int cc_type_size(Type *ty);
int cc_type_align(Type *ty);
int cc_is_integer(Type *ty);
int cc_is_pointer(Type *ty);
int cc_is_float(Type *ty);
int cc_is_complex(Type *ty);   /* TY_CFLOAT / TY_CDOUBLE (M15d) */
int cc_is_arith(Type *ty);
int cc_is_scalar(Type *ty);
int cc_align_up(int v, int align);

/* ISO C23 `_BitInt(N)` (M10c).  cc_type_bitint creates a distinct bit-precise
 * integer type with the i386 SysV size/alignment; cc_is_bitint tests the kind
 * and cc_bitint_wide reports widths above 64 (the stack/sret value class). */
Type *cc_type_bitint(CcState *cc, int width, int is_unsigned);
int cc_is_bitint(Type *ty);
int cc_bitint_wide(Type *ty);

/* Constant expression evaluation.  Returns 1 on success. */
int cc_eval_const(CcState *cc, Node *n, int64_t *out, int *is_unsigned);
/* ISO C23 `_BitInt` constant expressions wider than 64 bits (M10c).  Fills
 * eight little-endian 32-bit words (bits above 256 are dropped) and reports
 * the signedness of the result. */
int cc_eval_const_wide(CcState *cc, Node *n, uint32_t *words, int *is_unsigned);
/* Compile-time floating-point constant folding (global/static initializers).
 * Returns 1 and stores the value in *out on success. */
int cc_eval_const_fp(CcState *cc, Node *n, double *out);
/* ISO C23 `_Complex` constant folding (M15d).  Returns the real and
 * imaginary components of a constant complex expression; a real operand is
 * reported as (value, 0.0). */
int cc_eval_const_complex(CcState *cc, Node *n, double *re, double *im);

/* C23 `constexpr` compile-time constant evaluator (M10b).
 *
 * `cc_ce_eval_int` / `cc_ce_eval_fp` read a `constexpr` scalar or an
 * arbitrarily nested aggregate subobject chain (`ND_MEMBER` / `ND_INDEX`)
 * out of the object's `ce_data` image.  `cc_ce_build` materializes the
 * complete initializer (InitItem tree or string literal) into `sym->ce_data`
 * and emits diagnostics for non-constant, non-representable or non-null
 * pointer initializers.  All three live in c/minicc/src/consteval.c. */
int cc_ce_eval_int(CcState *cc, Node *n, int64_t *out, int *is_unsigned);
int cc_ce_eval_fp(CcState *cc, Node *n, double *out);
int cc_ce_build(CcState *cc, Sym *s, const char *file, int line, int col);

/* Embedded standard headers and runtime symbol table. */
const char *cc_builtin_header(const char *name, int *len_out);
unsigned int rt_find_export(const char *name);
unsigned int rt_blob_size(void);
const unsigned char *rt_blob_data(void);
/* M20: select the compact `--slim` runtime export table / blob. */
void rt_set_slim(int on);
int rt_is_slim(void);
unsigned int rt_slim_blob_size(void);
const unsigned char *rt_slim_blob_data(void);

/* Lexer (used by the preprocessor and by tests). */
int cc_lex(CcState *cc, const char *file, const char *src, int len,
           TokenVec *out);
const char *cc_tok_text(TokKind kind);
/* Freestanding decimal/hexadecimal floating-point literal conversion. */
double cc_parse_double(const char *s, int len);

#ifdef __cplusplus
}
#endif

#endif /* MINICC_MINICC_H */
