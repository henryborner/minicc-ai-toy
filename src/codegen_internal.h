/* MiniCC i386 code generator - internal shared state (Milestone M6e).
 *
 * 100% original MIT code.  This header is private to the code generator
 * implementation: codegen_x86.c owns the 32-bit paths and the section/
 * relocation machinery, codegen_i64.c implements the 64-bit (EDX:EAX)
 * operations and codegen_fp.c implements the x87 floating-point backend.
 * Keeping the shared CgGen state here lets all files cooperate without
 * exposing it through the public interface.
 */
#ifndef MINICC_CODEGEN_INTERNAL_H
#define MINICC_CODEGEN_INTERNAL_H

#include "minicc.h"
#include "codegen_x86.h"

typedef struct CgLabelFix {
    int patch_off;
    int label;
    struct CgLabelFix *next;
} CgLabelFix;

typedef struct CgStr {
    int id;
    int off;
    struct CgStr *next;
} CgStr;

typedef struct CgVlaBlock CgVlaBlock;

typedef struct CgBreak {
    int label;
    struct CgBreak *prev;
    CgVlaBlock *vla_mark;       /* active VLA blocks outside the loop (M7d) */
} CgBreak;

typedef struct CgLoop {
    int cont_label;
    struct CgLoop *prev;
    CgVlaBlock *vla_mark;       /* active VLA blocks outside the loop (M7d) */
} CgLoop;

/* Active C99 VLA block (M7d).  Every ND_BLOCK that declares a VLA records the
 * ESP value captured on entry so `break`, `continue` and `goto` can unwind the
 * dynamic stack allocation before leaving the block. */
struct CgVlaBlock {
    int saved_esp_off;
    struct CgVlaBlock *next;
};

/* Deduplicated floating-point constant pool entry (.rodata, 8-byte aligned).
 * `bits` holds the little-endian IEEE-754 payload (4 or 8 bytes). */
typedef struct CgFpConst {
    uint64_t bits;
    int size;
    int off;
    struct CgFpConst *next;
} CgFpConst;

typedef struct CgGen CgGen;

typedef struct CgFunc {
    CgGen *g;
    Sym *sym;
    CgBreak *breaks;
    CgLoop *loops;
    CgVlaBlock *vla_blocks;     /* innermost active VLA block (M7d) */
    struct CgName *names;       /* label table for goto depth lookups (M7d) */
} CgFunc;

struct CgGen {
    CcState *cc;
    CgOutput *out;
    CgFunc *fn;
    int *lab_pos;
    int lab_cap;
    int next_label;
    CgLabelFix *labfix;
    CgStr *strs;
    CgFpConst *fp_consts;
    int next_asm_id;    /* M19b: unique number for inline `asm` blocks */
    int failed;
};

/* Raw byte emission (owned by codegen_x86.c). */
void emit8(CgGen *g, unsigned int v);
void emit32(CgGen *g, unsigned int v);

/* Small register helpers shared with codegen_bitint.c (M10c). */
void emit_mov_eax_imm(CgGen *g, unsigned int v);
void emit_mov_ecx_eax(CgGen *g);
void emit_mov_eax_ecx(CgGen *g);
void emit_xor_eax_eax(CgGen *g);
void emit_add_eax_imm(CgGen *g, unsigned int v);
void emit_lea_eax_ebp(CgGen *g, int disp);
void emit_mov_eax_ebp_disp(CgGen *g, int disp);
void emit_mov_ebp_disp_eax(CgGen *g, int disp);
void emit_push_eax(CgGen *g);
void emit_pop_eax(CgGen *g);

/* Relocation records (owned by codegen_x86.c). */
void cg_add_fix(CgGen *g, int patch_sec, int patch_off, int kind,
                int target_kind, int target_off, unsigned int abs_addr,
                Sym *sym, int addend);

/* Core 32-bit generator entry points shared with codegen_i64.c / fp. */
void cg_gen_expr(CgGen *g, Node *n);
/* Phase 2 lvalue abstraction: the destination address is evaluated once into
 * an EBP-relative slot; load/store helpers never re-evaluate the lvalue. */
typedef struct {
    Node   *expr;
    Type   *type;
    Member *member;    /* non-NULL for a bit-field lvalue */
} CgLValue;

typedef struct {
    CgLValue lv;
    int addr_off;      /* [ebp+addr_off] holds the evaluated address */
} CgLvRef;

void cg_lv_ref_init(CgGen *g, CgLvRef *ref, Node *assign);
void cg_lv_addr(CgGen *g, const CgLvRef *ref);
void cg_lv_load_int(CgGen *g, const CgLvRef *ref, Type *as);
void cg_lv_store_int(CgGen *g, const CgLvRef *ref, Type *from);
void cg_lv_load_fp(CgGen *g, const CgLvRef *ref, Type *as);
void cg_lv_store_fp(CgGen *g, const CgLvRef *ref, Type *from);

/* Address-in-EAX variants used by the lvalue helpers (never evaluate a Node
 * for the destination). */
void cg_bi_load_addr_to_scalar(CgGen *g, Type *src, Type *target);
void cg_bi_store_int_to_ptr(CgGen *g, Type *src, Type *target);
void cg_fp_store_keep_ecx(CgGen *g, Type *t);

/* Phase 1 assignment facade: the single non-atomic ND_ASSIGN entry. */
void cg_gen_assign_unified(CgGen *g, Node *n);
/* Legacy assign implementations called by the facade (Phase 1 only). */
void i64_gen_assign(CgGen *g, Node *n);
void i64_gen_bf_assign(CgGen *g, Node *n);
void bi_gen_assign(CgGen *g, Node *n);
void cg_gen_addr(CgGen *g, Node *n);
void cg_gen_call(CgGen *g, Node *n);
void cg_load(CgGen *g, Type *t);
void cg_load_ecx(CgGen *g, Type *t);
void cg_store_ecx(CgGen *g, Type *t);
void cg_convert_to(CgGen *g, Type *t, Type *from);
void cg_emit_call_addr(CgGen *g, unsigned int addr, Node *n);
/* M17a: call a named runtime helper by symbol.  In UMP1 mode this resolves the
 * rt_blob export to an absolute address; in object mode it emits an extern
 * CG_TGT_SYM relocation that ld.lld binds. */
void cg_emit_call_name(CgGen *g, const char *name, Node *n);
void cg_err(CgGen *g, Node *n, const char *fmt, ...);

/* Labels (owned by codegen_x86.c). */
int cg_new_label(CgGen *g);
void cg_place_label(CgGen *g, int id);
void emit_jcc_label(CgGen *g, int cc, int label);
void emit_jmp_label(CgGen *g, int label);

/* M19a: C labels used by `asm goto`, and section emission helpers shared with
 * asm_x86.c (top-level asm and the inline-asm encoder). */
int cg_lookup_c_label(CgGen *g, const char *name);
void cg_emit_sec8(CgGen *g, int sec, unsigned int v);
int cg_sec_len(CgGen *g, int sec);
CgSymLoc *cg_define_sym(CgGen *g, Sym *sym, int sec, int off, int size);

/* M19a: GNU inline / top-level assembly backend (asm_x86.c). */
void cg_gen_asm(CgGen *g, Node *n);
void cg_gen_top_asms(CgGen *g);

/* 64-bit (long long / unsigned long long) interface. */
int cg_i64_type(Type *t);
void cg_i64_gen_expr(CgGen *g, Node *n);
void cg_i64_eval_to(CgGen *g, Node *n, Type *target);
void cg_i64_eval_any(CgGen *g, Node *n);
void cg_i64_gen_compare(CgGen *g, Node *n);
void cg_i64_gen_not(CgGen *g, Node *n);
void cg_test_truth(CgGen *g, Type *t);

/* C99 bit-fields (M7c), owned by codegen_x86.c. */
int cg_bf_lvalue(Node *n);
void cg_gen_bf_load(CgGen *g, Node *n);
void cg_bf_read_unit(CgGen *g, Member *m);
void cg_bf_store_unit(CgGen *g, Member *m);
/* Sign/zero-extend EAX into EDX for a packed bit-field whose storage unit is
 * wider than 32 bits (5..8 bytes).  No-op for 1..4-byte units and for i64
 * member types, which already produce EDX:EAX. */
void cg_bf_extend_value(CgGen *g, Member *m);

/* x87 floating-point (float / double / long double) interface, M6e.
 * Value invariant: every TY_FLOAT/TY_DOUBLE expression leaves exactly one
 * result on x87 ST(0) (depth +1) and never keeps intermediates on the x87
 * stack across sub-expressions or calls. */
int cg_fp_type(Type *t);void cg_fp_gen_expr(CgGen *g, Node *n);
void cg_fp_gen_cast(CgGen *g, Node *n);
void cg_fp_gen_compare(CgGen *g, Node *n);
void cg_fp_gen_assign(CgGen *g, Node *n);
void cg_fp_gen_incdec(CgGen *g, Node *n);
void cg_fp_test_truth(CgGen *g, Type *t);
void cg_fp_discard(CgGen *g, Type *t);
void cg_fp_convert(CgGen *g, Type *t, Type *from);
void cg_fp_load_eax(CgGen *g, Type *t);
void cg_fp_load_ecx(CgGen *g, Type *t);
void cg_fp_store_ecx(CgGen *g, Type *t);
void cg_fp_push_arg(CgGen *g, Type *t);
void cg_fp_cleanup(CgGen *g);

/* ISO C23 `_Complex` backend (M15d), implemented in codegen_fp.c alongside
 * the x87 real floating-point code.  A complex expression leaves the
 * address of its value in EAX, exactly like a wide `_BitInt` or a
 * struct/union value. */
int cg_cx_type(Type *t);
void cg_cx_gen_expr(CgGen *g, Node *n);
void cg_cx_test_truth(CgGen *g, Type *t);
void cg_cx_eval_to(CgGen *g, Node *n, Type *target, int off);
void cg_cx_eval_to_ptr(CgGen *g, Node *n, Type *target);
void cg_cx_to_scalar(CgGen *g, Node *n, Type *target);
void cg_cx_gen_assign(CgGen *g, Node *n);
/* Complex RHS assigned/compound-assigned to a bit-field lvalue. */
void cg_cx_gen_bf_assign(CgGen *g, Node *n);
void cg_cx_gen_compare(CgGen *g, Node *n);

/* C11 _Atomic operations (M8d), owned by codegen_atomic.c.  These helpers are
 * shared with codegen_x86.c and codegen_i64.c so direct reads, assignments and
 * ++/-- of atomic lvalues always take the atomic path. */
int cg_atomic_lvalue(Node *n);
int cg_atomic_load_needed(Node *n);
void cg_gen_atomic_expr(CgGen *g, Node *n);
void cg_gen_atomic_load(CgGen *g, Node *n);
void cg_gen_atomic_assign(CgGen *g, Node *n);
void cg_gen_atomic_incdec(CgGen *g, Node *n);

/* ISO C23 wide `_BitInt(N > 64)` values (M10c), owned by codegen_bitint.c.
 * A wide expression evaluates to an address in EAX (the same convention used
 * for aggregates); by-value arguments and hidden sret returns reuse the
 * struct conventions. */
void cg_bitint_norm(CgGen *g, Type *t);
void cg_bi_gen_expr(CgGen *g, Node *n);
void cg_bi_gen_compare(CgGen *g, Node *n);
void cg_bi_test_truth(CgGen *g, Type *t);
void cg_bi_gen_cast(CgGen *g, Node *n);
/* Convert `n` to `target` and store it through the destination pointer that
 * must be on top of the stack ([esp]); leaves the destination in EAX. */
void cg_bi_eval_to_ptr(CgGen *g, Node *n, Type *target);
/* Convert a wide `n` to a narrow scalar target, leaving the value in
 * EAX (and EDX for a 64-bit target). */
void cg_bi_to_scalar(CgGen *g, Node *n, Type *target);
/* Load a wide value whose address is in EAX into an FP target. */
void cg_bi_load_addr_to_fp(CgGen *g, Type *src, Type *target);
/* Store ST(0) to the wide destination pointer at [esp]; leaves it in EAX. */
void cg_bi_store_fp_to_ptr(CgGen *g, Type *target);
/* Complex RHS assigned/compound-assigned to a wide _BitInt lvalue. */
void cg_cx_gen_bi_assign(CgGen *g, Node *n);
/* Narrow integer LHS combined with a wide _BitInt(>64) RHS: perform `/=` or
 * `%=` in the wide common type and store the truncated result back. */
void cg_bi_gen_narrow_assign(CgGen *g, Node *n);
/* Same, for a bit-field lvalue (read/store through the bit-field unit). */
void cg_bi_gen_bf_narrow_assign(CgGen *g, Node *n);
void cg_bi_push_arg(CgGen *g, Node *arg, Type *ty);

#endif /* MINICC_CODEGEN_INTERNAL_H */
