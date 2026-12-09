/* MiniCC direct i386 machine-code generator - Milestone M4.
 *
 * 100% original MIT code.  The generator walks the M3 AST and emits raw
 * i386 bytes using the standard 32-bit cdecl convention:
 *
 *   caller:  push args right-to-left, call, add esp, 4*nargs
 *   callee:  push ebp; mov ebp, esp; sub esp, frame_size ... leave; ret
 *
 * Expressions are evaluated into EAX with ECX/EDX as scratch.  EBX is never
 * touched; ESI/EDI are only used around byte-copy helpers and are always
 * saved/restored.  All section-relative addresses become relocation records
 * that emit_ump1.c resolves once the final section bases are known.
 */
#include "minicc.h"
#include "codegen_x86.h"
#include "codegen_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Internal bookkeeping                                                */
/* ------------------------------------------------------------------ */

typedef struct CgName {
    const char *name;
    int label;
    int depth;          /* enclosing VLA-block depth (M7d) */
    struct CgName *next;
} CgName;

typedef struct CgAddr {
    int kind;           /* CG_TGT_ABS / CG_TGT_SYM / CG_TGT_RODATA, -1 = none */
    Sym *sym;
    int ro_off;
    unsigned int abs_addr;
    int addend;
} CgAddr;

typedef struct CgCase {
    Node *node;
    int label;
    struct CgCase *next;
} CgCase;

static void cg_gen_stmt(CgGen *g, Node *n);
static void cg_gen_stmt_list(CgGen *g, Node *n);
static void cg_gen_compound(CgGen *g, Node *n);
static void cg_gen_bf_assign32(CgGen *g, Node *n);
static void cg_gen_bf_incdec32(CgGen *g, Node *n);

/* ------------------------------------------------------------------ */
/* Raw byte emission helpers                                           */
/* ------------------------------------------------------------------ */

void emit8(CgGen *g, unsigned int v)
{
    buf_putc(&g->out->text, (int)(v & 0xFFu));
}

void emit32(CgGen *g, unsigned int v)
{
    emit8(g, v & 0xFFu);
    emit8(g, (v >> 8) & 0xFFu);
    emit8(g, (v >> 16) & 0xFFu);
    emit8(g, (v >> 24) & 0xFFu);
}

/* M19a: emit one byte into an arbitrary output section.  `.bss` only advances
 * its logical size; the other sections append to their Buf. */
void cg_emit_sec8(CgGen *g, int sec, unsigned int v)
{
    if (!g || !g->out)
        return;
    switch (sec) {
    case CG_SEC_RODATA:
        buf_putc(&g->out->rodata, (int)(v & 0xFFu));
        break;
    case CG_SEC_DATA:
        buf_putc(&g->out->data, (int)(v & 0xFFu));
        break;
    case CG_SEC_BSS:
        g->out->bss_size++;
        break;
    case CG_SEC_TEXT:
    default:
        buf_putc(&g->out->text, (int)(v & 0xFFu));
        break;
    }
}

int cg_sec_len(CgGen *g, int sec)
{
    if (!g || !g->out)
        return 0;
    switch (sec) {
    case CG_SEC_RODATA: return g->out->rodata.len;
    case CG_SEC_DATA:   return g->out->data.len;
    case CG_SEC_BSS:    return g->out->bss_size;
    case CG_SEC_TEXT:
    default:            return g->out->text.len;
    }
}

static void write32_at(char *p, unsigned int v)
{
    p[0] = (char)(v & 0xFFu);
    p[1] = (char)((v >> 8) & 0xFFu);
    p[2] = (char)((v >> 16) & 0xFFu);
    p[3] = (char)((v >> 24) & 0xFFu);
}

void emit_mov_eax_imm(CgGen *g, unsigned int v)
{
    emit8(g, 0xB8);
    emit32(g, v);
}

/* M18: `[ebp+disp]` ModRM byte (and displacement) for register `reg`. */
static void cg_modrm_ebp(CgGen *g, int reg, int off)
{
    if (g->out->opt_level > 0 && off >= -128 && off <= 127) {
        emit8(g, (unsigned int)(0x40 | ((reg & 7) << 3) | 5));
        emit8(g, (unsigned int)off);
        return;
    }
    emit8(g, (unsigned int)(0x80 | ((reg & 7) << 3) | 5));
    emit32(g, (unsigned int)off);
}

/* M18: `[eax+disp]` ModRM byte (and displacement) for register `reg`. */
static void cg_modrm_eax(CgGen *g, int reg, int off)
{
    if (g->out->opt_level > 0 && off >= -128 && off <= 127) {
        emit8(g, (unsigned int)((off ? 0x40 : 0x00) | ((reg & 7) << 3)));
        if (off)
            emit8(g, (unsigned int)off);
        return;
    }
    emit8(g, (unsigned int)(0x80 | ((reg & 7) << 3)));
    emit32(g, (unsigned int)off);
}

/* M18: `[esp+disp]` ModRM byte + SIB byte (+ displacement). */
static void cg_modrm_esp(CgGen *g, int reg, int off)
{
    if (g->out->opt_level > 0 && off >= -128 && off <= 127) {
        emit8(g, (unsigned int)((off ? 0x40 : 0x00) | ((reg & 7) << 3) | 4));
        emit8(g, 0x24);
        if (off)
            emit8(g, (unsigned int)off);
        return;
    }
    emit8(g, (unsigned int)(0x80 | ((reg & 7) << 3) | 4));
    emit8(g, 0x24);
    emit32(g, (unsigned int)off);
}

/* `add/or/and/sub/xor/cmp eax, imm8/imm32` (sub selects group-1 /digit). */
static void cg_alu_eax_imm(CgGen *g, unsigned int sub, unsigned int full,
                           unsigned int v)
{
    if (g->out->opt_level > 0 && (int)v >= -128 && (int)v <= 127) {
        emit8(g, 0x83);
        emit8(g, 0xC0u | (sub << 3));
        emit8(g, v);
        return;
    }
    emit8(g, full);
    emit32(g, v);
}

/* `add-or-sub esp, imm8/imm32` (sub = 0 for add, 5 for sub). */
static void cg_esp_imm(CgGen *g, unsigned int sub, int v)
{
    unsigned int rm = 0xC4u | (sub << 3);

    if (g->out->opt_level > 0 && v >= -128 && v <= 127) {
        emit8(g, 0x83);
        emit8(g, rm);
        emit8(g, (unsigned int)v);
        return;
    }
    emit8(g, 0x81);
    emit8(g, rm);
    emit32(g, (unsigned int)v);
}

/* M18: loading 0 with `xor eax, eax` is 2 bytes instead of 5.  Only use this
 * where EFLAGS is provably dead, i.e. as the first instruction of a value
 * computation (no condition flags are ever carried across emissions). */
static void emit_mov_eax_zero(CgGen *g)
{
    if (g->out->opt_level > 0)
        emit_xor_eax_eax(g);
    else
        emit_mov_eax_imm(g, 0);
}

/* M18: `mov eax, imm32` with the compact zero form where it is safe. */

/* `mov eax, [ebp+8]`: the first stack argument / hidden sret pointer. */
static void emit_mov_eax_arg0(CgGen *g)
{
    emit8(g, 0x8B);
    emit8(g, 0x45);
    emit8(g, 0x08);
}

static void emit_mov_ecx_imm(CgGen *g, unsigned int v)
{
    emit8(g, 0xB9);
    emit32(g, v);
}

void emit_mov_eax_ecx(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xC8);
}

static void emit_mov_eax_edx(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xD0);
}

void emit_mov_ecx_eax(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xC1);
}

static void emit_mov_ecx_edx(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xD1);
}

static void emit_mov_edx_eax(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xC2);
}

static void emit_mov_esi_eax(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xC6);
}

static void emit_mov_edi_eax(CgGen *g)
{
    emit8(g, 0x89);
    emit8(g, 0xC7);
}

static void emit_xchg_eax_ecx(CgGen *g)
{
    emit8(g, 0x91);
}

void emit_push_eax(CgGen *g)  { emit8(g, 0x50); }
void emit_pop_eax(CgGen *g)   { emit8(g, 0x58); }
static void emit_push_esi(CgGen *g)  { emit8(g, 0x56); }
static void emit_pop_esi(CgGen *g)   { emit8(g, 0x5E); }
static void emit_push_edi(CgGen *g)  { emit8(g, 0x57); }
static void emit_pop_edi(CgGen *g)   { emit8(g, 0x5F); }
static void emit_pop_ecx(CgGen *g)   { emit8(g, 0x59); }
static void emit_pop_edx(CgGen *g)   { emit8(g, 0x5A); }

/* push imm32 (M18: `push imm8` sign-extends to the same value when it fits) */
static void emit_push_imm32(CgGen *g, unsigned int v)
{
    if (g->out->opt_level > 0 && (int)v >= -128 && (int)v <= 127) {
        emit8(g, 0x6A);
        emit8(g, v);
        return;
    }
    emit8(g, 0x68);
    emit32(g, v);
}

void emit_xor_eax_eax(CgGen *g)
{
    emit8(g, 0x31);
    emit8(g, 0xC0);
}

static void emit_test_eax_eax(CgGen *g)
{
    emit8(g, 0x85);
    emit8(g, 0xC0);
}

static void emit_cdq(CgGen *g) { emit8(g, 0x99); }

static void emit_add_eax_ecx(CgGen *g)
{
    emit8(g, 0x01);
    emit8(g, 0xC8);
}

void emit_add_eax_imm(CgGen *g, unsigned int v)
{
    cg_alu_eax_imm(g, 0, 0x05, v);
}

static void emit_sub_eax_imm(CgGen *g, unsigned int v)
{
    cg_alu_eax_imm(g, 5, 0x2D, v);
}

static void emit_imul_eax_ecx(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xAF);
    emit8(g, 0xC1);
}

static void emit_imul_eax_eax_imm(CgGen *g, unsigned int v)
{
    unsigned int t = v;
    unsigned int k = 0;

    if (v == 1)
        return;
    if (g->out->opt_level > 0 && v == 0) {
        emit_mov_eax_zero(g);
        return;
    }
    if (g->out->opt_level > 0) {
        while ((t & 1u) == 0) {
            t >>= 1;
            k++;
        }
        if (t == 1) {
            emit8(g, 0xC1);
            emit8(g, 0xE0);
            emit8(g, k);            /* shl eax, k */
            return;
        }
        if ((int)v >= -128 && (int)v <= 127) {
            emit8(g, 0x6B);
            emit8(g, 0xC0);
            emit8(g, v);            /* imul eax, eax, imm8 */
            return;
        }
    }
    emit8(g, 0x69);
    emit8(g, 0xC0);
    emit32(g, v);
}

static void emit_neg_eax(CgGen *g)
{
    emit8(g, 0xF7);
    emit8(g, 0xD8);
}

static void emit_not_eax(CgGen *g)
{
    emit8(g, 0xF7);
    emit8(g, 0xD0);
}

static void emit_movzx_al(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xB6);
    emit8(g, 0xC0);
}

static void emit_movsx_al(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xBE);
    emit8(g, 0xC0);
}

static void emit_movzx_ax(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xB7);
    emit8(g, 0xC0);
}

static void emit_movsx_ax(CgGen *g)
{
    emit8(g, 0x0F);
    emit8(g, 0xBF);
    emit8(g, 0xC0);
}

void emit_lea_eax_ebp(CgGen *g, int disp)
{
    emit8(g, 0x8D);
    cg_modrm_ebp(g, 0, disp);
}

static void emit_sub_esp_imm(CgGen *g, int v)
{
    cg_esp_imm(g, 5, v);
}

static void emit_add_esp_imm(CgGen *g, int v)
{
    if (v != 0)
        cg_esp_imm(g, 0, v);
}

static void emit_rep_movsb(CgGen *g)
{
    emit8(g, 0xF3);
    emit8(g, 0xA4);
}

static void emit_rep_stosb(CgGen *g)
{
    emit8(g, 0xF3);
    emit8(g, 0xAA);
}

static void emit_call_esp_disp(CgGen *g, int disp)
{
    emit8(g, 0xFF);
    emit8(g, 0x94);
    emit8(g, 0x24);
    emit32(g, (unsigned int)disp);
}

static void emit_mov_ecx_eax_disp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    cg_modrm_eax(g, 1, disp);
}

static void emit_mov_cl_eax_disp(CgGen *g, int disp)
{
    emit8(g, 0x8A);
    cg_modrm_eax(g, 1, disp);
}

static void emit_mov_esp_disp_ecx(CgGen *g, int disp)
{
    emit8(g, 0x89);
    cg_modrm_esp(g, 1, disp);
}

static void emit_mov_esp_disp_cl(CgGen *g, int disp)
{
    emit8(g, 0x88);
    cg_modrm_esp(g, 1, disp);
}

static void emit_mov_esp_disp_zero(CgGen *g, int disp)
{
    emit8(g, 0xC6);
    cg_modrm_esp(g, 0, disp);
    emit8(g, 0x00);
}

/* M7d VLA helpers: EBP-relative hidden frame slots and dynamic ESP moves. */

void emit_mov_eax_ebp_disp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    cg_modrm_ebp(g, 0, disp);
}

static void emit_mov_ecx_ebp_disp(CgGen *g, int disp)
{
    emit8(g, 0x8B);
    cg_modrm_ebp(g, 1, disp);
}

void emit_mov_ebp_disp_eax(CgGen *g, int disp)
{
    emit8(g, 0x89);
    cg_modrm_ebp(g, 0, disp);
}

static void emit_store_esp_ebp(CgGen *g, int disp)
{
    /* mov [ebp+disp], esp */
    emit8(g, 0x89);
    emit8(g, 0xA5);
    emit32(g, (unsigned int)disp);
}

static void emit_load_esp_ebp(CgGen *g, int disp)
{
    /* mov esp, [ebp+disp] */
    emit8(g, 0x8B);
    emit8(g, 0xA5);
    emit32(g, (unsigned int)disp);
}

static void emit_sub_esp_eax(CgGen *g)
{
    /* sub esp, eax */
    emit8(g, 0x29);
    emit8(g, 0xC4);
}

/* ------------------------------------------------------------------ */
/* Diagnostics                                                         */
/* ------------------------------------------------------------------ */

void cg_err(CgGen *g, Node *n, const char *fmt, ...)
{
    char msg[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    msg[sizeof(msg) - 1] = '\0';
    cc_error(g->cc, n ? n->file : NULL, n ? n->line : 0, n ? n->col : 0,
             "%s", msg);
    g->failed = 1;
}

/* ------------------------------------------------------------------ */
/* Labels and relocations                                              */
/* ------------------------------------------------------------------ */

static void cg_ensure_label(CgGen *g, int id)
{
    int old;
    int cap;
    int *p;
    int i;

    if (id < 0)
        return;
    if (id < g->lab_cap)
        return;
    old = g->lab_cap;
    cap = old ? old : 64;
    while (cap <= id)
        cap *= 2;
    p = (int *)realloc(g->lab_pos, (size_t)cap * sizeof(int));
    if (!p) {
        g->failed = 1;
        return;
    }
    for (i = old; i < cap; i++)
        p[i] = -1;
    g->lab_pos = p;
    g->lab_cap = cap;
}

int cg_new_label(CgGen *g)
{
    int id = g->next_label++;
    cg_ensure_label(g, id);
    return id;
}

void cg_place_label(CgGen *g, int id)
{
    cg_ensure_label(g, id);
    if (id >= 0 && id < g->lab_cap)
        g->lab_pos[id] = g->out->text.len;
}

static void cg_add_labfix(CgGen *g, int label, int patch_off)
{
    CgLabelFix *f = (CgLabelFix *)malloc(sizeof(CgLabelFix));
    if (!f) {
        g->failed = 1;
        return;
    }
    f->label = label;
    f->patch_off = patch_off;
    f->next = g->labfix;
    g->labfix = f;
}

void emit_jmp_label(CgGen *g, int label)
{
    int off;
    emit8(g, 0xE9);
    off = g->out->text.len;
    emit32(g, 0);
    cg_add_labfix(g, label, off);
}

void emit_jcc_label(CgGen *g, int cc, int label)
{
    int off;
    emit8(g, 0x0F);
    emit8(g, (unsigned int)(0x80 | (cc & 0x0F)));
    off = g->out->text.len;
    emit32(g, 0);
    cg_add_labfix(g, label, off);
}

static void cg_patch_labels(CgGen *g)
{
    CgLabelFix *f;
    for (f = g->labfix; f; f = f->next) {
        int target = -1;
        if (f->label >= 0 && f->label < g->lab_cap)
            target = g->lab_pos[f->label];
        if (target < 0) {
            cg_err(g, NULL, "internal error: unresolved label %d", f->label);
            continue;
        }
        if (f->patch_off >= 0 && f->patch_off + 4 <= g->out->text.len &&
            g->out->text.data) {
            unsigned int rel = (unsigned int)(target - (f->patch_off + 4));
            write32_at(g->out->text.data + f->patch_off, rel);
        }
    }
}

void cg_add_fix(CgGen *g, int patch_sec, int patch_off, int kind,
                int target_kind, int target_off,
                unsigned int abs_addr, Sym *sym, int addend)
{
    CgFixup *f = (CgFixup *)malloc(sizeof(CgFixup));
    if (!f) {
        g->failed = 1;
        return;
    }
    f->patch_sec = patch_sec;
    f->patch_off = patch_off;
    f->kind = kind;
    f->target_kind = target_kind;
    f->target_off = target_off;
    f->abs_addr = abs_addr;
    f->sym = sym;
    f->addend = addend;
    f->next = g->out->fixups;
    g->out->fixups = f;
}

static int cg_str_offset(CgGen *g, int id)
{
    CgStr *s;
    for (s = g->strs; s; s = s->next) {
        if (s->id == id)
            return s->off;
    }
    return -1;
}

static void cg_mov_str_addr(CgGen *g, Node *n)
{
    int off = n && n->strlit ? cg_str_offset(g, n->strlit->label_id) : -1;
    int patch;

    if (off < 0) {
        cg_err(g, n, "internal error: missing string literal");
        emit_mov_eax_imm(g, 0);
        return;
    }
    emit8(g, 0xB8);
    patch = g->out->text.len;
    emit32(g, 0);
    cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_ABS32, CG_TGT_RODATA,
               off, 0, NULL, 0);
}

static void cg_mov_sym_addr(CgGen *g, Sym *s, int addend, Node *n)
{
    int patch;

    if (!s) {
        cg_err(g, n, "internal error: null symbol");
        emit_mov_eax_imm(g, 0);
        return;
    }
    if (!s->is_rt && !s->is_defined && s->is_local && s->name) {
        Sym *gs = cc_find_global(g->cc, s->name);
        if (gs && gs != s && (gs->is_defined || gs->is_rt))
            s = gs;
    }
    if (s->is_rt && !g->out->obj_mode) {
        emit_mov_eax_imm(g, s->rt_addr + (unsigned int)addend);
        return;
    }
    if (!s->is_defined && !s->is_rt && !g->out->obj_mode) {
        cg_err(g, n, "symbol '%s' is declared but not defined",
               s->name ? s->name : "?");
    }
    emit8(g, 0xB8);
    patch = g->out->text.len;
    emit32(g, 0);
    cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_ABS32, CG_TGT_SYM,
               0, 0, s, addend);
}

static void cg_emit_call_sym(CgGen *g, Sym *s, Node *n)
{
    int patch;

    if (!s) {
        cg_err(g, n, "internal error: missing call target");
        return;
    }
    if (!s->is_rt && !s->is_defined && s->is_local && s->name) {
        Sym *gs = cc_find_global(g->cc, s->name);
        if (gs && gs != s && (gs->is_defined || gs->is_rt))
            s = gs;
    }
    if (!s->is_rt && !s->is_defined && !g->out->obj_mode)
        cg_err(g, n, "call to undefined function '%s'",
               s->name ? s->name : "?");
    emit8(g, 0xE8);
    patch = g->out->text.len;
    emit32(g, 0);
    if (s->is_rt && !g->out->obj_mode)
        cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_REL32, CG_TGT_ABS,
                   0, s->rt_addr, NULL, 0);
    else
        cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_REL32, CG_TGT_SYM,
                   0, 0, s, 0);
}

/* Call a runtime helper by absolute link-time address. */
void cg_emit_call_addr(CgGen *g, unsigned int addr, Node *n)
{
    int patch;

    if (!addr) {
        cg_err(g, n, "internal error: missing runtime helper address");
        return;
    }
    emit8(g, 0xE8);
    patch = g->out->text.len;
    emit32(g, 0);
    cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_REL32, CG_TGT_ABS,
               0, addr, NULL, 0);
}

/* M17a: object mode needs the helper's *name* so ld.lld can bind it.  Find a
 * matching declaration first; otherwise create a synthetic extern Sym (never
 * added to the global namespace) that the ELF emitter turns into SHN_UNDEF. */
static Sym *cg_extern_sym(CgGen *g, const char *name)
{
    Sym *s = cc_find_global(g->cc, name);

    if (s)
        return s;
    s = (Sym *)cc_alloc(g->cc, (int)sizeof(Sym));
    if (!s)
        return NULL;
    s->name = cc_strdup(g->cc, name);
    s->kind = SYM_FUNC;
    s->is_extern = 1;
    s->param_index = -1;
    s->tu_decl = g->cc->tu_id;
    return s;
}

void cg_emit_call_name(CgGen *g, const char *name, Node *n)
{
    unsigned int addr;
    Sym *s;
    int patch;

    if (g->out->obj_mode) {
        s = cg_extern_sym(g, name);
        if (!s) {
            cg_err(g, n, "out of memory resolving helper '%s'", name);
            return;
        }
        emit8(g, 0xE8);
        patch = g->out->text.len;
        emit32(g, 0);
        cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_REL32, CG_TGT_SYM,
                   0, 0, s, 0);
        return;
    }
    addr = rt_find_export(name);
    if (!addr) {
        cg_err(g, n, "missing runtime helper '%s'", name);
        return;
    }
    cg_emit_call_addr(g, addr, n);
}

/* ------------------------------------------------------------------ */
/* Type helpers                                                        */
/* ------------------------------------------------------------------ */

static int type_is_aggregate(Type *t)
{
    if (!t)
        return 0;
    return t->kind == TY_STRUCT || t->kind == TY_UNION ||
           cc_bitint_wide(t) || cc_is_complex(t);
}

static int type_is_pointerish(Type *t)
{
    return t && (t->kind == TY_PTR || t->kind == TY_ARRAY ||
                 t->kind == TY_FUNC);
}

static int type_is_indirect(Type *t)
{
    if (!t)
        return 0;
    return t->kind == TY_ARRAY || t->kind == TY_STRUCT ||
           t->kind == TY_UNION || t->kind == TY_FUNC ||
           cc_bitint_wide(t) || cc_is_complex(t);
}

static Type *member_by_index(Type *t, int index)
{
    Member *m;
    if (!t || (t->kind != TY_STRUCT && t->kind != TY_UNION))
        return NULL;
    for (m = t->members; m; m = m->next) {
        if (m->index == index)
            return m->type;
    }
    return NULL;
}

static Type *child_type(Type *t, int index)
{
    if (!t)
        return NULL;
    if (t->kind == TY_ARRAY)
        return t->base;
    if (t->kind == TY_STRUCT || t->kind == TY_UNION)
        return member_by_index(t, index);
    return NULL;
}

static int cmp_unsigned(Node *n)
{
    Type *ct = n ? n->cast_ty : NULL;
    if (!ct)
        return 0;
    return (type_is_pointerish(ct) || ct->is_unsigned) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Loads, stores and conversions                                       */
/* ------------------------------------------------------------------ */

/* Load `[*base]` (base = EAX or ECX) into EAX (and EDX for a 64-bit value).
 * `rm` is 0 for [eax] and 1 for [ecx]. */
static void cg_load_base(CgGen *g, Type *t, int rm)
{
    int size = t ? t->size : 4;
    unsigned int base = (unsigned int)rm;

    if (cg_fp_type(t)) {
        if (rm)
            cg_fp_load_ecx(g, t);
        else
            cg_fp_load_eax(g, t);
        return;
    }
    if (cc_bitint_wide(t))
        return;                 /* EAX already holds the address */
    if (!t) {
        emit8(g, 0x8B);
        emit8(g, base);
        return;
    }
    switch (t->kind) {
    case TY_ARRAY:
    case TY_STRUCT:
    case TY_UNION:
    case TY_FUNC:
    case TY_VOID:
    case TY_CFLOAT:
    case TY_CDOUBLE:
        return;
    default:
        break;
    }
    if (t->kind == TY_LLONG || size == 8) {
        emit8(g, 0x8B);
        if (rm) {
            emit8(g, 0x01);             /* mov eax, [ecx] */
            emit8(g, 0x8B);
            emit8(g, 0x51);
            emit8(g, 0x04);             /* mov edx, [ecx+4] */
        } else {
            emit8(g, 0x50);
            emit8(g, 0x04);             /* mov edx, [eax+4] */
            emit8(g, 0x8B);
            emit8(g, 0x00);             /* mov eax, [eax] */
        }
    } else if (size == 1) {
        emit8(g, 0x0F);
        emit8(g, t->is_unsigned ? 0xB6 : 0xBE);
        emit8(g, base);
    } else if (size == 2) {
        emit8(g, 0x0F);
        emit8(g, t->is_unsigned ? 0xB7 : 0xBF);
        emit8(g, base);
    } else {
        emit8(g, 0x8B);
        emit8(g, base);
    }
}

void cg_load(CgGen *g, Type *t)
{
    cg_load_base(g, t, 0);
}

void cg_load_ecx(CgGen *g, Type *t)
{
    cg_load_base(g, t, 1);
}

void cg_store_ecx(CgGen *g, Type *t)
{
    int size = t ? t->size : 4;

    if (cg_fp_type(t)) {
        cg_fp_store_ecx(g, t);
        return;
    }
    if (cc_bitint_wide(t))
        return;
    if (!t) {
        emit8(g, 0x89);
        emit8(g, 0x01);
        return;
    }
    if (t->kind == TY_LLONG || size == 8) {
        emit8(g, 0x89);
        emit8(g, 0x01);         /* mov [ecx], eax */
        emit8(g, 0x89);
        emit8(g, 0x51);
        emit8(g, 0x04);         /* mov [ecx+4], edx */
    } else if (size == 1) {
        emit8(g, 0x88);
        emit8(g, 0x01);
    } else if (size == 2) {
        emit8(g, 0x66);
        emit8(g, 0x89);
        emit8(g, 0x01);
    } else {
        emit8(g, 0x89);
        emit8(g, 0x01);
    }
}

static int cg_source_unsigned(Type *from)
{
    if (!from)
        return 0;
    if (from->kind == TY_PTR || from->kind == TY_ARRAY ||
        from->kind == TY_FUNC)
        return 1;
    return from->is_unsigned ? 1 : 0;
}

/* Normalize a bit-precise integer result in registers to its exact width.
 * Widths 1..32 use EAX, widths 33..64 use the EDX:EAX pair. */
void cg_bitint_norm(CgGen *g, Type *t)
{
    int w;
    int sh;

    if (!t || t->kind != TY_BITINT)
        return;
    w = t->bitint_width;
    if (w <= 0 || w > 64)
        return;
    if (w <= 32) {
        if (t->is_unsigned) {
            if (w < 32) {
                emit8(g, 0x25);             /* and eax, imm32 */
                emit32(g, ((unsigned int)1 << w) - 1u);
            }
        } else if (w < 32) {
            sh = 32 - w;
            emit8(g, 0xC1);
            emit8(g, 0xE0);
            emit8(g, (unsigned int)sh);     /* shl eax, 32-N */
            emit8(g, 0xC1);
            emit8(g, 0xF8);
            emit8(g, (unsigned int)sh);     /* sar eax, 32-N */
        }
        return;
    }
    sh = 64 - w;
    if (t->is_unsigned) {
        if (w < 64) {
            emit8(g, 0x81);
            emit8(g, 0xE2);                 /* and edx, imm32 */
            emit32(g, ((unsigned int)1 << (w - 32)) - 1u);
        }
    } else if (sh > 0) {
        emit8(g, 0xC1);
        emit8(g, 0xE2);
        emit8(g, (unsigned int)sh);         /* shl edx, 64-N */
        emit8(g, 0xC1);
        emit8(g, 0xFA);
        emit8(g, (unsigned int)sh);         /* sar edx, 64-N */
    }
}

void cg_convert_to(CgGen *g, Type *t, Type *from)
{
    int from_i64;

    if (!t)
        return;
    /* `_Complex` conversions use the address-valued cg_cx_* helpers. */
    if (cg_cx_type(t) || cg_cx_type(from))
        return;
    if (cg_fp_type(t) || cg_fp_type(from)) {
        cg_fp_convert(g, t, from);
        return;
    }
    if (t->kind == TY_BITINT) {
        if (t->bitint_width > 64)
            return;             /* handled by codegen_bitint.c */
        if (t->bitint_width > 32 && !cg_i64_type(from)) {
            if (cg_source_unsigned(from))
                emit8(g, 0x31), emit8(g, 0xD2);   /* xor edx, edx */
            else
                emit_cdq(g);
        }
        cg_bitint_norm(g, t);
        return;
    }
    from_i64 = cg_i64_type(from);
    switch (t->kind) {
    case TY_LLONG:
        if (from_i64)
            return;             /* already in EDX:EAX */
        if (cg_source_unsigned(from))
            emit8(g, 0x31), emit8(g, 0xD2);   /* xor edx, edx */
        else
            emit_cdq(g);
        return;
    case TY_BOOL:
    case TY_ENUM:
    case TY_CHAR:
    case TY_SHORT:
        /* An enum narrows exactly like its underlying type; a bool-underlying
         * enum and _Bool normalize to 0/1 (M10a). */
        if (t->kind == TY_ENUM) {
            if (t->size == 8) {
                /* Widening a 32-bit source to a 64-bit enum: fill EDX exactly
                 * like a conversion to long long. */
                if (!from_i64) {
                    if (cg_source_unsigned(from))
                        emit8(g, 0x31), emit8(g, 0xD2);   /* xor edx, edx */
                    else
                        emit_cdq(g);
                }
                break;
            }
            if (t->size == 4)
                break;
        }
        if (t->kind == TY_BOOL ||
            (t->enum_under && t->enum_under->kind == TY_BOOL)) {
            if (from_i64)
                emit8(g, 0x09), emit8(g, 0xD0);   /* or eax, edx */
            else
                emit_test_eax_eax(g);
            emit8(g, 0x0F);
            emit8(g, 0x95);
            emit8(g, 0xC0);         /* setne al */
            emit_movzx_al(g);
            break;
        }
        if (t->size == 1) {
            if (t->is_unsigned)
                emit_movzx_al(g);
            else
                emit_movsx_al(g);
        } else {
            if (t->is_unsigned)
                emit_movzx_ax(g);
            else
                emit_movsx_ax(g);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Integer/pointer binary operations (ECX = lhs, EAX = rhs)            */
/* ------------------------------------------------------------------ */

static void cg_emit_binop(CgGen *g, Op op, Type *result_ty, int unsigned_cmp,
                          int scale, int scale_off, int ptr_lhs, int ptr_rhs)
{
    switch (op) {
    case OP_ADD:
        if (ptr_lhs && !ptr_rhs) {
            if (scale_off) {
                emit8(g, 0x51);      /* push ecx (preserve lhs pointer) */
                emit_mov_ecx_ebp_disp(g, scale_off);
                emit_imul_eax_ecx(g);
                emit_pop_ecx(g);
            } else if (scale > 1) {
                emit_imul_eax_eax_imm(g, (unsigned int)scale);
            }
        }
        emit_add_eax_ecx(g);
        break;
    case OP_SUB:
        if (ptr_lhs && ptr_rhs) {
            emit8(g, 0x8B);
            emit8(g, 0xD0);          /* mov edx, eax (rhs) */
            emit_mov_eax_ecx(g);     /* eax = lhs */
            emit8(g, 0x29);
            emit8(g, 0xD0);          /* sub eax, edx */
            emit_cdq(g);
            if (scale_off) {
                emit_mov_ecx_ebp_disp(g, scale_off);
            } else {
                emit_mov_ecx_imm(g, (unsigned int)(scale > 0 ? scale : 1));
            }
            emit8(g, 0xF7);
            emit8(g, 0xF9);          /* idiv ecx */
        } else {
            if (ptr_lhs) {
                if (scale_off) {
                    emit8(g, 0x51);  /* push ecx (preserve lhs pointer) */
                    emit_mov_ecx_ebp_disp(g, scale_off);
                    emit_imul_eax_ecx(g);
                    emit_pop_ecx(g);
                } else if (scale > 1) {
                    emit_imul_eax_eax_imm(g, (unsigned int)scale);
                }
            }
            emit8(g, 0x8B);
            emit8(g, 0xD0);          /* mov edx, eax */
            emit_mov_eax_ecx(g);
            emit8(g, 0x29);
            emit8(g, 0xD0);          /* sub eax, edx */
        }
        break;
    case OP_MUL:
        emit_imul_eax_ecx(g);
        break;
    case OP_DIV:
    case OP_MOD:
        emit_xchg_eax_ecx(g);        /* eax = lhs, ecx = rhs */
        if (result_ty && result_ty->is_unsigned) {
            emit8(g, 0x31);
            emit8(g, 0xD2);          /* xor edx, edx */
            emit8(g, 0xF7);
            emit8(g, 0xF1);          /* div ecx */
        } else {
            emit_cdq(g);
            emit8(g, 0xF7);
            emit8(g, 0xF9);          /* idiv ecx */
        }
        if (op == OP_MOD)
            emit_mov_eax_edx(g);
        break;
    case OP_AND:
        emit8(g, 0x21);
        emit8(g, 0xC8);              /* and eax, ecx */
        break;
    case OP_OR:
        emit8(g, 0x09);
        emit8(g, 0xC8);              /* or eax, ecx */
        break;
    case OP_XOR:
        emit8(g, 0x31);
        emit8(g, 0xC8);              /* xor eax, ecx */
        break;
    case OP_SHL:
        emit_xchg_eax_ecx(g);        /* eax = lhs, cl = count */
        emit8(g, 0xD3);
        emit8(g, 0xE0);              /* shl eax, cl */
        break;
    case OP_SHR:
        emit_xchg_eax_ecx(g);
        if (result_ty && result_ty->is_unsigned) {
            emit8(g, 0xD3);
            emit8(g, 0xE8);          /* shr eax, cl */
        } else {
            emit8(g, 0xD3);
            emit8(g, 0xF8);          /* sar eax, cl */
        }
        break;
    case OP_EQ:
    case OP_NE:
    case OP_LT:
    case OP_LE:
    case OP_GT:
    case OP_GE: {
        int cc;
        emit8(g, 0x39);
        emit8(g, 0xC1);              /* cmp ecx, eax */
        switch (op) {
        case OP_EQ: cc = 0x4; break;
        case OP_NE: cc = 0x5; break;
        case OP_LT: cc = unsigned_cmp ? 0x2 : 0xC; break;
        case OP_LE: cc = unsigned_cmp ? 0x6 : 0xE; break;
        case OP_GT: cc = unsigned_cmp ? 0x7 : 0xF; break;
        default:    cc = unsigned_cmp ? 0x3 : 0xD; break;
        }
        emit8(g, 0x0F);
        emit8(g, (unsigned int)(0x90 | cc));
        emit8(g, 0xC0);
        emit_movzx_al(g);
        break;
    }
    default:
        cg_err(g, NULL, "internal error: unsupported binary operator");
        break;
    }
}

static Op compound_base_op(Op op)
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
    default: return OP_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Struct/union helpers                                                */
/* ------------------------------------------------------------------ */

/* Is `s` an automatic object whose address lives in a pointer slot because
 * its C11 alignment exceeds the 4-byte EBP guarantee?  (M8b) */
static int cg_local_indirect(Sym *s)
{
    return s && s->is_local && !s->is_static && !s->is_param &&
           s->is_overaligned;
}

/* Leave the address of `s + off` in EAX. */
static void cg_emit_local_addr(CgGen *g, Sym *s, int off)
{
    if (!s) {
        cg_err(g, NULL, "internal error: missing local symbol");
        emit_xor_eax_eax(g);
        return;
    }
    if (cg_local_indirect(s)) {
        emit_mov_eax_ebp_disp(g, s->offset);
        if (off)
            emit_add_eax_imm(g, (unsigned int)off);
        return;
    }
    emit_lea_eax_ebp(g, s->offset + off);
}

/* ------------------------------------------------------------------ */
/* M18: -O1 direct-local and constant fast paths                       */
/* ------------------------------------------------------------------ */

/* A scalar that fits one 1/2/4-byte integer register: plain integer, enum or
 * pointer (never _Atomic, floating point, 64-bit, wide _BitInt, _Complex,
 * array/function or aggregate). */
static int cg_scalar_type(Type *t)
{
    static const unsigned char ok[] = {
        0, 1, 1, 1, 1, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0
    };

    return t && !t->is_atomic && t->size <= 4 &&
           (unsigned int)t->kind < sizeof(ok) && ok[t->kind];
}

/* True when `n` is a plain ND_VAR that lives directly at [ebp+offset] and
 * holds a 1/2/4-byte scalar.  Reading such a variable is exactly one memory
 * access, so a direct `[ebp+off]` operand is a faithful volatile load/store. */
static int cg_direct_local(Node *n, int *off_out, Type **type_out)
{
    Sym *s;
    Type *t;

    if (!n || n->kind != ND_VAR)
        return 0;
    s = n->sym;
    if (!s || s->kind != SYM_VAR || !s->is_local || s->is_static || s->is_rt)
        return 0;
    t = n->type ? n->type : s->type;
    if (cg_local_indirect(s) || !cg_scalar_type(t))
        return 0;
    if (off_out)
        *off_out = s->offset;

    if (type_out)
        *type_out = t;
    return 1;
}

/* Load (`store` = 0) or store the 1/2/4-byte scalar at [ebp+off]: exactly one
 * memory access, so `volatile` stays faithful. */
static void cg_direct_xfer(CgGen *g, int off, Type *t, int store)
{
    if (t->size == 4) {
        emit8(g, store ? 0x89 : 0x8B);
        cg_modrm_ebp(g, 0, off);
        return;
    }
    if (store) {
        if (t->size == 2)
            emit8(g, 0x66);
        emit8(g, t->size == 1 ? 0x88 : 0x89);
    } else {
        emit8(g, 0x0F);
        emit8(g, (unsigned int)((t->size == 1 ? 0xB6 : 0xB7) +
                                (t->is_unsigned ? 0 : 8)));
    }
    cg_modrm_ebp(g, 0, off);
}

/* `add/or/and/sub/xor eax-or-[ebp+off], imm8/imm32`.  `mem` selects the
 * memory form (opcode 0x81) instead of the EAX form. */
static void cg_alu_imm(CgGen *g, unsigned int sub, int mem, int off,
                       unsigned int v)
{
    if ((int)v >= -128 && (int)v <= 127) {
        emit8(g, 0x83);
        if (mem)
            cg_modrm_ebp(g, (int)sub, off);
        else
            emit8(g, 0xC0u | (sub << 3));
        emit8(g, v);
        return;
    }
    emit8(g, mem ? 0x81 : (0x05u | (sub << 3)));
    if (mem)
        cg_modrm_ebp(g, (int)sub, off);
    emit32(g, v);
}

/* Group-1 /digit for the simple ALU operators, -1 for everything else.
 * 0 add, 1 or, 4 and, 5 sub, 6 xor, 7 cmp. */
static int cg_alu_sub(Op op)
{
    static const signed char sub[OP_NOT] = {
        -1, 0, 5, -1, -1, -1, 4, 1, 6, -1, -1, 7, 7, 7, 7, 7, 7, -1, -1
    };

    return ((unsigned int)op < (unsigned int)OP_NOT) ? sub[op] : -1;
}

/* Conditional-code value for comparing `n`'s 32-bit operands, or -1 when the
 * comparison cannot be fused into `cmp` + `jcc`. */
static int cg_cmp_cc_for(Node *n)
{
    Type *lt;
    Type *rt;
    int cc;

    if (!n || n->kind != ND_BIN || !n->lhs || !n->rhs)
        return -1;
    lt = n->lhs->type;
    rt = n->rhs->type;
    if (!lt || !rt || lt->size > 4 || rt->size > 4 ||
        cg_fp_type(lt) || cg_fp_type(rt))
        return -1;
    switch (n->op) {
    case OP_EQ: return 0x4;
    case OP_NE: return 0x5;
    case OP_LT: cc = 0xC; break;
    case OP_LE: cc = 0xE; break;
    case OP_GT: cc = 0xF; break;
    case OP_GE: cc = 0xD; break;
    default: return -1;
    }
    if (cmp_unsigned(n))
        cc -= (n->op == OP_LT || n->op == OP_GE) ? 0xA : 0x8;
    return cc;
}

/* Is `n` free of every memory write (calls, assignments, ++/--, atomics,
 * inline asm)?  Reads are allowed: they do not disturb a read-modify-write. */
static int cg_pure_rhs(Node *n)
{
    if (!n)
        return 1;
    switch (n->kind) {
    case ND_NUM:
    case ND_FNUM:
    case ND_STR:
    case ND_VAR:
    case ND_SIZEOF:
        return 1;
    case ND_CAST:
    case ND_MEMBER:
        return cg_pure_rhs(n->lhs);
    case ND_BIN:
    case ND_INDEX:
        return cg_pure_rhs(n->lhs) && cg_pure_rhs(n->rhs);
    case ND_UN:
        return n->op < OP_PRE_INC && cg_pure_rhs(n->lhs);
    default:
        return 0;
    }
}

/* Fold a pure 32-bit integer constant expression.  Never folds anything that
 * touches memory, so no load/store is ever eliminated. */
static int cg_fold_i32(Node *n, unsigned int *out)
{
    unsigned int a;
    unsigned int b;
    int u;
    int r;

    if (!n)
        return 0;
    switch (n->kind) {
    case ND_NUM:
        if (n->is_big_lit || !cg_scalar_type(n->type) || n->type->size != 4)
            return 0;
        *out = (unsigned int)n->ival;
        return 1;
    case ND_CAST:
        if (!n->cast_ty || n->cast_ty->size != 4 ||
            !cg_scalar_type(n->cast_ty) || !cg_fold_i32(n->lhs, &a))
            return 0;
        *out = a;
        return 1;
    case ND_UN:
        if (!cg_fold_i32(n->lhs, &a))
            return 0;
        switch (n->op) {
        case OP_POS:    *out = a; return 1;
        case OP_NEG:    *out = 0u - a; return 1;
        case OP_BITNOT: *out = ~a; return 1;
        case OP_NOT:    *out = !a; return 1;
        default:        return 0;
        }
    case ND_BIN:
        if (!cg_fold_i32(n->lhs, &a) || !cg_fold_i32(n->rhs, &b))
            return 0;
        if (type_is_pointerish(n->lhs->type) ||
            type_is_pointerish(n->rhs->type))
            return 0;               /* pointer scaling is not folded */
        u = n->type ? n->type->is_unsigned : 0;
        switch (n->op) {
        case OP_ADD: *out = a + b; return 1;
        case OP_SUB: *out = a - b; return 1;
        case OP_MUL: *out = a * b; return 1;
        case OP_AND: *out = a & b; return 1;
        case OP_OR:  *out = a | b; return 1;
        case OP_XOR: *out = a ^ b; return 1;
        case OP_SHL: *out = a << (b & 31u); return 1;
        case OP_SHR:
            *out = u ? a >> (b & 31u)
                     : (unsigned int)((int)a >> (b & 31u));
            return 1;
        case OP_DIV:
        case OP_MOD:
            if (b == 0 || (!u && a == 0x80000000u && b == 0xFFFFFFFFu))
                return 0;           /* keep the run-time fault */
            if (u)
                *out = (n->op == OP_DIV) ? a / b : a % b;
            else
                *out = (unsigned int)((n->op == OP_DIV)
                                          ? (int)a / (int)b
                                          : (int)a % (int)b);
            return 1;
        default:
            if (cg_alu_sub(n->op) != 7)
                return 0;
            if (cmp_unsigned(n))
                r = (a < b) ? -1 : (a != b);
            else
                r = ((int)a < (int)b) ? -1 : ((int)a != (int)b);
            *out = (n->op == OP_EQ) ? (r == 0) : (n->op == OP_NE) ? (r != 0)
                 : (n->op == OP_LT) ? (r < 0) : (n->op == OP_LE) ? (r <= 0)
                 : (n->op == OP_GT) ? (r > 0) : (r >= 0);
            return 1;
        }
    default:
        return 0;
    }
}

/* Emit `shl/shr/sar eax, imm8` (sub = 4 / 5 / 7). */
static void cg_shift_eax_imm(CgGen *g, unsigned int sub, unsigned int k)
{
    if ((k & 31u) == 0)
        return;
    emit8(g, 0xC1);
    emit8(g, 0xC0u | (sub << 3));
    emit8(g, k & 31u);
}

/* Direct 4-byte local ++/-- and +=/-=/&=/|=/^=.  `want_value` requests the new
 * value in EAX (the C result of the expression).  Returns 1 when handled. */
static int cg_direct_rmw(CgGen *g, Node *n, int want_value)
{
    static const signed char rmw[10] = {
        0, 5, -1, -1, -1, 4, 1, 6, -1, -1
    };
    Type *t;
    int off;
    int post = 0;
    int inc;
    unsigned int sub;
    unsigned int v = 1;
    unsigned int scale = 1;

    if (!n || g->out->opt_level <= 0)
        return 0;
    inc = (n->kind == ND_UN && (unsigned int)(n->op - OP_PRE_INC) <= 3);
    if (inc) {
        post = (n->op >= OP_POST_INC);
        sub = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC) ? 5 : 0;
    } else if (n->kind == ND_ASSIGN &&
               (unsigned int)(n->op - OP_ADD_ASSIGN) < 10) {
        sub = (unsigned int)rmw[n->op - OP_ADD_ASSIGN];
        if ((int)sub < 0)
            return 0;
    } else {
        return 0;
    }
    if (!n->lhs || !cg_direct_local(n->lhs, &off, &t) ||
        !cg_scalar_type(t) || t->size != 4 ||
        (t->kind == TY_ENUM && t->enum_under &&
         t->enum_under->kind == TY_BOOL))
        return 0;
    if (n->kind == ND_UN) {
        if (t->kind == TY_PTR) {
            if (!t->base || t->base->is_vla)
                return 0;
            if (t->base->size > 0)
                v = (unsigned int)t->base->size;
        }
    } else {
        if (!n->rhs ||
            (n->rhs->type &&
             (cg_fp_type(n->rhs->type) || cg_cx_type(n->rhs->type) ||
              cg_i64_type(n->rhs->type) || cc_bitint_wide(n->rhs->type))))
            return 0;
        if (t->kind == TY_PTR) {
            if (!t->base || t->base->is_vla)
                return 0;
            if (t->base->size > 1)
                scale = (unsigned int)t->base->size;
        }
        if (cg_fold_i32(n->rhs, &v)) {
            v *= scale;
        } else if (cg_pure_rhs(n->rhs)) {
            cg_gen_expr(g, n->rhs);
            if (scale > 1)
                emit_imul_eax_eax_imm(g, scale);
            emit8(g, 0x01u | (sub << 3));       /* op [ebp+off], eax */
            cg_modrm_ebp(g, 0, off);
            if (want_value)
                emit_mov_eax_ebp_disp(g, off);
            return 1;
        } else {
            return 0;
        }
    }
    if (post && want_value)
        emit_mov_eax_ebp_disp(g, off);
    cg_alu_imm(g, sub, 1, off, v);
    if (!post && want_value)
        emit_mov_eax_ebp_disp(g, off);
    return 1;
}

/* Evaluate `n` purely for its side effects. */
static void cg_gen_discard(CgGen *g, Node *n)
{
    if (!n)
        return;
    /* Always go through the unified assignment path; cg_direct_rmw remains an
     * optimization inside cg_gen_assign, not a separate ND_ASSIGN entry. */
    cg_gen_expr(g, n);
    cg_fp_discard(g, n->type);
}

/* Leave the flags set as `cmp lhs, rhs` for the 32-bit comparison `n`. */
static void cg_cmp_eax_rhs(CgGen *g, Node *n)
{
    unsigned int k;
    int off;
    Type *dt;

    cg_gen_expr(g, n->lhs);
    if (cg_fold_i32(n->rhs, &k)) {
        cg_alu_imm(g, 7, 0, 0, k);
        return;
    }
    if (cg_direct_local(n->rhs, &off, &dt) && dt->size == 4) {
        emit8(g, 0x3B);
        cg_modrm_ebp(g, 0, off);
        return;
    }
    emit_push_eax(g);
    cg_gen_expr(g, n->rhs);
    emit_pop_ecx(g);
    emit8(g, 0x39);
    emit8(g, 0xC1);                 /* cmp ecx, eax */
}

/* M18 branch fusion: jump to `lab` when the truth of `cond` equals
 * `jump_if_true`, without materialising 0/1 in EAX. */
static void cg_gen_cond_branch(CgGen *g, Node *n, int lab, int jump_if_true)
{
    if (g->out->opt_level > 0) {
        int is_and;
        int cc;

        if (!n) {
            if (!jump_if_true)
                emit_jmp_label(g, lab);
            return;
        }
        if (n->kind == ND_UN && n->op == OP_NOT && n->lhs) {
            cg_gen_cond_branch(g, n->lhs, lab, !jump_if_true);
            return;
        }
        is_and = (n->kind == ND_BIN && n->op == OP_LAND) ? 1 : 0;
        if (is_and || (n->kind == ND_BIN && n->op == OP_LOR)) {
            if (is_and == !jump_if_true) {
                cg_gen_cond_branch(g, n->lhs, lab, !is_and);
                cg_gen_cond_branch(g, n->rhs, lab, !is_and);
            } else {
                int skip = cg_new_label(g);
                cg_gen_cond_branch(g, n->lhs, skip, !is_and);
                cg_gen_cond_branch(g, n->rhs, lab, is_and);
                cg_place_label(g, skip);
            }
            return;
        }
        if (n->kind == ND_NUM && cg_scalar_type(n->type) && n->type->size == 4) {
            if ((n->ival != 0) == (jump_if_true != 0))
                emit_jmp_label(g, lab);
            return;
        }
        cc = cg_cmp_cc_for(n);
        if (cc >= 0) {
            if (!jump_if_true)
                cc ^= 1;
            cg_cmp_eax_rhs(g, n);
            emit_jcc_label(g, cc, lab);
            return;
        }
    }
    cg_gen_expr(g, n);
    cg_test_truth(g, n ? n->type : NULL);
    emit_jcc_label(g, jump_if_true ? 0x5 : 0x4, lab);
}

/* M18: 32-bit binary fast paths.  Returns 1 when the whole node is emitted. */
static int cg_gen_bin_opt(CgGen *g, Node *n)
{
    Type *nt;
    Type *lt;
    Type *dt;
    unsigned int k = 0;
    int off = 0;
    int sub;

    if (!n || g->out->opt_level <= 0 || n->scale_off || !n->type ||
        !cg_scalar_type(n->type) || n->type->size != 4)
        return 0;
    nt = n->type;
    if (cg_fold_i32(n, &k)) {
        if (k)
            emit_mov_eax_imm(g, k);
        else
            emit_mov_eax_zero(g);
        return 1;
    }
    if (!n->lhs || !n->rhs)
        return 0;
    lt = n->lhs->type;
    sub = cg_alu_sub(n->op);
    if (sub == 7) {
        int cc = cg_cmp_cc_for(n);
        if (cc < 0)
            return 0;
        cg_cmp_eax_rhs(g, n);
        emit8(g, 0x0F);
        emit8(g, 0x90u | (unsigned int)cc);
        emit8(g, 0xC0);             /* setcc al */
        emit_movzx_al(g);
        return 1;
    }
    if (sub < 0) {
        /* mul / div / mod / shift: immediate right operands only. */
        if (!cg_fold_i32(n->rhs, &k))
            return 0;
        if ((n->op == OP_DIV || n->op == OP_MOD) &&
            (k == 0 || !nt->is_unsigned || (k & (k - 1)) != 0))
            return 0;               /* not an unsigned power of two */
        if (n->op != OP_MUL && n->op != OP_DIV && n->op != OP_MOD &&
            n->op != OP_SHL && n->op != OP_SHR)
            return 0;
        cg_gen_expr(g, n->lhs);
        if (n->op == OP_MUL) {
            emit_imul_eax_eax_imm(g, k);
        } else if (n->op == OP_MOD) {
            cg_alu_imm(g, 4, 0, 0, k - 1);        /* x % 2^k */
        } else if (n->op == OP_DIV) {
            unsigned int sh = 0;
            while ((1u << sh) != k)
                sh++;
            cg_shift_eax_imm(g, 5, sh);                 /* x / 2^k */
        } else if (n->op == OP_SHL) {
            cg_shift_eax_imm(g, 4, k);
        } else {
            cg_shift_eax_imm(g, nt->is_unsigned ? 5 : 7, k);
        }
        return 1;
    }
    if (!cg_fold_i32(n->rhs, &k)) {
        if (type_is_pointerish(n->rhs->type) ||
            !cg_direct_local(n->rhs, &off, &dt) || dt->size != 4 ||
            (type_is_pointerish(lt) && n->scale > 1))
            return 0;               /* needs run-time scaling */
        cg_gen_expr(g, n->lhs);
        emit8(g, 0x03u | ((unsigned int)sub << 3));
        cg_modrm_ebp(g, 0, off);
        return 1;
    }
    if (type_is_pointerish(lt) && (n->op == OP_ADD || n->op == OP_SUB))
        k *= (unsigned int)(n->scale > 1 ? n->scale : 1);
    cg_gen_expr(g, n->lhs);
    if (k != 0 || sub == 4)
        cg_alu_imm(g, (unsigned int)sub, 0, 0, k);
    return 1;
}

static void cg_zero_local(CgGen *g, Sym *s, int off, int size)
{
    if (size <= 0)
        return;
    emit_push_edi(g);
    cg_emit_local_addr(g, s, off);
    emit_mov_edi_eax(g);
    emit_xor_eax_eax(g);
    emit_mov_ecx_imm(g, (unsigned int)size);
    emit_rep_stosb(g);
    emit_pop_edi(g);
}

static void cg_copy_str_local(CgGen *g, Sym *s, int off, StrLit *str,
                              int total)
{
    int n = str ? str->len : 0;
    int ro_off;

    if (n > total)
        n = total;
    if (total <= 0)
        return;
    emit_push_esi(g);
    emit_push_edi(g);
    cg_emit_local_addr(g, s, off);
    emit_mov_edi_eax(g);
    ro_off = cg_str_offset(g, str ? str->label_id : -1);
    if (ro_off < 0) {
        cg_err(g, NULL, "internal error: missing string initializer");
        emit_mov_eax_imm(g, 0);
    } else {
        int patch;
        emit8(g, 0xB8);
        patch = g->out->text.len;
        emit32(g, 0);
        cg_add_fix(g, CG_SEC_TEXT, patch, CG_FIX_ABS32, CG_TGT_RODATA,
                   ro_off, 0, NULL, 0);
    }
    emit_mov_esi_eax(g);
    emit_mov_ecx_imm(g, (unsigned int)n);
    emit_rep_movsb(g);
    emit_xor_eax_eax(g);
    emit_mov_ecx_imm(g, (unsigned int)(total - n));
    emit_rep_stosb(g);
    emit_pop_edi(g);
    emit_pop_esi(g);
}

static void cg_struct_arg(CgGen *g, Node *arg)
{
    int size = arg && arg->type ? arg->type->size : 0;
    int padded = cc_align_up(size, 4);
    int off;

    cg_gen_expr(g, arg);
    if (padded <= 0)
        return;
    emit_sub_esp_imm(g, padded);
    off = 0;
    while (off + 4 <= size) {
        emit_mov_ecx_eax_disp(g, off);
        emit_mov_esp_disp_ecx(g, off);
        off += 4;
    }
    while (off < size) {
        emit_mov_cl_eax_disp(g, off);
        emit_mov_esp_disp_cl(g, off);
        off++;
    }
    for (; off < padded; off++)
        emit_mov_esp_disp_zero(g, off);
}

/* ------------------------------------------------------------------ */
/* Address generation                                                  */
/* ------------------------------------------------------------------ */

void cg_gen_addr(CgGen *g, Node *n)
{
    if (!n) {
        cg_err(g, NULL, "internal error: missing lvalue");
        emit_xor_eax_eax(g);
        return;
    }
    switch (n->kind) {
    case ND_VAR: {
        Sym *s = n->sym;
        if (!s) {
            cg_err(g, n, "internal error: variable without symbol");
            emit_xor_eax_eax(g);
            return;
        }
        if (s->is_rt && !g->out->obj_mode) {
            emit_mov_eax_imm(g, s->rt_addr);
            return;
        }
        if (s->kind == SYM_FUNC || !s->is_local || s->is_static) {
            cg_mov_sym_addr(g, s, 0, n);
            return;
        }
        /* A C99 VLA object stores its dynamically allocated base pointer in
         * the frame slot instead of residing there inline. */
        if (s->type && s->type->kind == TY_ARRAY && s->type->is_vla) {
            emit_mov_eax_ebp_disp(g, s->offset);
            return;
        }
        /* C11 over-aligned local: the slot holds the aligned address. */
        if (cg_local_indirect(s)) {
            emit_mov_eax_ebp_disp(g, s->offset);
            return;
        }
        emit_lea_eax_ebp(g, s->offset);
        return;
    }
    case ND_STR:
        cg_mov_str_addr(g, n);
        return;
    case ND_COMPOUND:
        cg_gen_compound(g, n);
        return;
    case ND_UN:
        if (n->op == OP_DEREF) {
            cg_gen_expr(g, n->lhs);
            return;
        }
        break;
    case ND_INDEX: {
        cg_gen_expr(g, n->lhs);
        emit_push_eax(g);
        cg_gen_expr(g, n->rhs);
        if (n->scale_off) {
            /* C99 VLA: stride is a run-time value. */
            emit_mov_ecx_ebp_disp(g, n->scale_off);
            emit_imul_eax_ecx(g);
        } else if (n->scale > 1) {
            emit_imul_eax_eax_imm(g, (unsigned int)n->scale);
        }
        emit_pop_ecx(g);
        emit_add_eax_ecx(g);
        return;
    }
    case ND_MEMBER:
        /* Both . and -> want the base address in EAX. */
        cg_gen_expr(g, n->lhs);
        if (n->member && n->member->offset)
            emit_add_eax_imm(g, (unsigned int)n->member->offset);
        return;
    default:
        break;
    }
    cg_err(g, n, "expression is not an lvalue");
    emit_xor_eax_eax(g);
}

/* ------------------------------------------------------------------ */
/* Assignment, increments and calls                                    */
/* ------------------------------------------------------------------ */

static void cg_struct_assign(CgGen *g, Node *n)
{
    int size = n->lhs && n->lhs->type ? n->lhs->type->size : 0;
    int dst_off = n->assign_off;

    cg_gen_addr(g, n->lhs);
    if (dst_off)
        emit_mov_ebp_disp_eax(g, dst_off);
    else
        emit_push_eax(g);
    cg_gen_expr(g, n->rhs);
    emit_push_esi(g);
    emit_push_edi(g);
    emit_mov_esi_eax(g);
    if (dst_off) {
        emit_mov_eax_ebp_disp(g, dst_off);
        emit_mov_edi_eax(g);         /* mov edi, dst */
    } else {
        emit8(g, 0x8B);
        emit8(g, 0x7C);
        emit8(g, 0x24);
        emit8(g, 0x08);              /* mov edi, [esp+8] */
    }
    emit_mov_ecx_imm(g, (unsigned int)size);
    emit_rep_movsb(g);
    emit_pop_edi(g);
    emit_pop_esi(g);
    if (dst_off)
        emit_mov_eax_ebp_disp(g, dst_off); /* value is the destination */
    else
        emit_pop_eax(g);
}

static void cg_gen_assign(CgGen *g, Node *n)
{
    Type *lt = n->lhs ? n->lhs->type : NULL;

    /* Complex, wide _BitInt and bit-field assignments are routed by
     * cg_gen_assign_unified before this residual scalar/aggregate helper is
     * reached; pointer compound assignment has its own core
     * (cg_gen_pointer_ref). */
    if (n->op == OP_ASSIGN) {
        if (type_is_aggregate(lt)) {
            cg_struct_assign(g, n);
            return;
        }
        if (g->out->opt_level > 0) {
            int doff;
            Type *dt;

            if (cg_direct_local(n->lhs, &doff, &dt)) {
                if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
                    cg_bi_to_scalar(g, n->rhs, lt);
                } else {
                    cg_gen_expr(g, n->rhs);
                    cg_convert_to(g, lt, n->rhs ? n->rhs->type : NULL);
                }
                cg_direct_xfer(g, doff, dt, 1);
                return;
            }
        }
        cg_gen_addr(g, n->lhs);
        if (n->assign_off)
            emit_mov_ebp_disp_eax(g, n->assign_off);
        else
            emit_push_eax(g);
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
            cg_bi_to_scalar(g, n->rhs, lt);
        } else {
            cg_gen_expr(g, n->rhs);
            cg_convert_to(g, lt, n->rhs ? n->rhs->type : NULL);
        }
        if (n->assign_off)
            emit_mov_ecx_ebp_disp(g, n->assign_off);
        else
            emit_pop_ecx(g);
        cg_store_ecx(g, lt);
        return;
    }

    {
        Op bop = compound_base_op(n->op);

        if (cg_direct_rmw(g, n, 1))
            return;

        /* Pointer +=/-= live in cg_gen_pointer_ref; this block only covers the
         * scalar residual (e.g. a wide RHS narrowed into a 32-bit lvalue) and
         * the simple-store / aggregate cases above. */
        if (n->rhs && n->rhs->type && cg_fp_type(n->rhs->type)) {
            /* Integer LHS with floating-point RHS: compute in the RHS float or
             * double type and convert back to LHS integer type (ISO C 6.5.16.2). */
            int is_f32 = (n->rhs->type->kind == TY_FLOAT);
            Type *ft = is_f32 ? g->cc->ty_float : g->cc->ty_double;
            cg_gen_addr(g, n->lhs);
            emit_push_eax(g);
            emit_mov_ecx_eax(g);
            cg_load_ecx(g, lt);
            cg_convert_to(g, lt, lt);
            cg_fp_convert(g, ft, lt);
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
            emit8(g, 0x83); emit8(g, 0xC4); emit8(g, 0x08); /* add esp, 8 */
            cg_fp_convert(g, lt, ft);
            emit_pop_ecx(g);
            cg_store_ecx(g, lt);
            return;
        }
        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);
        emit_mov_ecx_eax(g);
        cg_load_ecx(g, lt);
        cg_convert_to(g, lt, lt);
        emit_push_eax(g);            /* old value */
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type))
            cg_bi_to_scalar(g, n->rhs, lt);
        else if (n->rhs && n->rhs->type && cg_i64_type(n->rhs->type))
            cg_i64_eval_any(g, n->rhs);
        else
            cg_gen_expr(g, n->rhs);  /* rhs in EAX */
        emit_pop_ecx(g);             /* old in ECX */
        cg_emit_binop(g, bop, lt, 0, 1, 0, 0, 0);
        cg_convert_to(g, lt, lt);
        emit_pop_edx(g);             /* address */
        emit_mov_ecx_edx(g);
        cg_store_ecx(g, lt);
    }
}

static void cg_gen_i64_divmod_lv(CgGen *g, Node *n, CgLvRef *ref)
{
    Type *lt = ref->lv.type;
    Type *ct = n->cast_ty;
    Op bop = compound_base_op(n->op);
    const char *fn;

    if (ct->is_unsigned)
        fn = (bop == OP_DIV) ? "__udivdi3" : "__umoddi3";
    else
        fn = (bop == OP_DIV) ? "__divdi3" : "__moddi3";

    cg_lv_load_int(g, ref, ct);     /* old LHS in EDX:EAX */
    emit8(g, 0x52);                 /* push old hi */
    emit_push_eax(g);               /* push old lo */
    cg_i64_eval_to(g, n->rhs, ct);  /* RHS in EDX:EAX */
    emit8(g, 0x52);                 /* push rhs hi */
    emit_push_eax(g);               /* push rhs lo */
    emit8(g, 0x8B);
    emit8(g, 0x44);
    emit8(g, 0x24);
    emit8(g, 0x08);                 /* mov eax, [esp+8] (old lo) */
    emit8(g, 0x8B);
    emit8(g, 0x54);
    emit8(g, 0x24);
    emit8(g, 0x0C);                 /* mov edx, [esp+12] (old hi) */
    emit8(g, 0x52);                 /* push lhs hi */
    emit_push_eax(g);               /* push lhs lo */
    cg_emit_call_name(g, fn, NULL);
    emit8(g, 0x83);
    emit8(g, 0xC4);
    emit8(g, 24);                   /* add esp, 24 (old + rhs + lhs) */
    if (ct->kind == TY_BITINT)
        cg_bitint_norm(g, ct);
    cg_convert_to(g, lt, ct);
    if (lt->kind == TY_BITINT)
        cg_bitint_norm(g, lt);
    cg_lv_store_int(g, ref, lt);
}

static void cg_gen_i64_divmod_ref(CgGen *g, Node *n)
{
    CgLvRef ref;

    cg_lv_ref_init(g, &ref, n);
    cg_gen_i64_divmod_lv(g, n, &ref);
}

static void cg_gen_i32_divmod_lv(CgGen *g, Node *n, CgLvRef *ref)
{
    Type *lt = ref->lv.type;
    Type *ct = n->cast_ty;
    Op bop = compound_base_op(n->op);

    cg_lv_load_int(g, ref, ct);         /* old value in EAX */
    emit_push_eax(g);
    cg_gen_expr(g, n->rhs);
    cg_convert_to(g, ct, n->rhs->type);
    emit_pop_ecx(g);                    /* old value -> ECX */
    cg_emit_binop(g, bop, ct, 0, 0, 0, 0, 0);
    cg_convert_to(g, lt, ct);
    cg_lv_store_int(g, ref, lt);
}

/* Phase 2-B slice: scalar /= and %= with a 64-bit or 32-bit common type. */
static void cg_gen_scalar_divmod_ref(CgGen *g, Node *n)
{
    CgLvRef ref;

    cg_lv_ref_init(g, &ref, n);
    if (cg_i64_type(n->cast_ty))
        cg_gen_i64_divmod_lv(g, n, &ref);
    else
        cg_gen_i32_divmod_lv(g, n, &ref);
}

/* Bit-field /= and %= with a 32/64-bit common type.  Wide-common cases still
 * use the legacy cg_bi_gen_bf_narrow_assign path until Phase 2-C. */
static void cg_gen_bf_divmod_ref(CgGen *g, Node *n)
{
    CgLvRef ref;

    cg_lv_ref_init(g, &ref, n);
    if (cg_i64_type(n->cast_ty))
        cg_gen_i64_divmod_lv(g, n, &ref);
    else
        cg_gen_i32_divmod_lv(g, n, &ref);
}

/* Phase 3: 32-bit bit-field simple/non-div compound assignments through
 * CgLvRef.  FP/complex/64-bit/shift/first-divmod cases keep their paths. */
/* Phase 3: 32-bit bit-field FP RHS (=, +=, -=, *=, /=) through CgLvRef. */
static void cg_gen_bf_fp_ref(CgGen *g, Node *n)
{
    CgLvRef ref;
    Type *lt = n->lhs->type;
    int is_f32 = (n->rhs->type->kind == TY_FLOAT);
    Type *ft = is_f32 ? g->cc->ty_float : g->cc->ty_double;

    cg_lv_ref_init(g, &ref, n);
    if (!ref.addr_off)
        return;
    if (n->op == OP_ASSIGN) {
        cg_gen_expr(g, n->rhs);
        cg_fp_convert(g, lt, n->rhs->type);
        cg_lv_store_int(g, &ref, lt);
        return;
    }
    cg_lv_load_int(g, &ref, lt);
    cg_fp_convert(g, ft, lt);
    emit8(g, 0x83);
    emit8(g, 0xEC);
    emit8(g, 8);                    /* sub esp, 8 */
    emit8(g, is_f32 ? 0xD9 : 0xDD);
    emit8(g, 0x1C);
    emit8(g, 0x24);                 /* fstp dword/qword [esp] */
    cg_gen_expr(g, n->rhs);
    cg_fp_convert(g, ft, n->rhs->type);
    emit8(g, is_f32 ? 0xD8 : 0xDC);
    if (n->op == OP_ADD_ASSIGN)      emit8(g, 0x04);
    else if (n->op == OP_SUB_ASSIGN) emit8(g, 0x2C);
    else if (n->op == OP_MUL_ASSIGN) emit8(g, 0x0C);
    else                             emit8(g, 0x3C); /* fdivr [esp] */
    emit8(g, 0x24);
    emit8(g, 0x83);
    emit8(g, 0xC4);
    emit8(g, 8);                    /* add esp, 8 */
    cg_fp_convert(g, lt, ft);
    cg_lv_store_int(g, &ref, lt);
}

static void cg_gen_i32_binop_lv(CgGen *g, Node *n, CgLvRef *ref)
{
    Type *lt = ref->lv.type;

    if (n->op == OP_ASSIGN) {
        cg_gen_expr(g, n->rhs);
        cg_convert_to(g, lt, n->rhs ? n->rhs->type : NULL);
        cg_lv_store_int(g, ref, lt);
        return;
    }
    {
        Type *ct = n->cast_ty ? n->cast_ty : lt;
        cg_lv_load_int(g, ref, ct);
        emit_push_eax(g);
        cg_gen_expr(g, n->rhs);
        cg_convert_to(g, ct, n->rhs ? n->rhs->type : NULL);
        emit_pop_ecx(g);
        cg_emit_binop(g, compound_base_op(n->op), ct, 0, 0, 0, 0, 0);
        cg_convert_to(g, lt, ct);
        cg_lv_store_int(g, ref, lt);
    }
}

static void cg_gen_bf_binop_ref(CgGen *g, Node *n)
{
    CgLvRef ref;

    cg_lv_ref_init(g, &ref, n);
    if (ref.addr_off)
        cg_gen_i32_binop_lv(g, n, &ref);
}

/* Phase 3: plain 32-bit scalar simple/compound assignments through CgLvRef.
 * The divmod, shift, pointer, FP, i64, wide and complex cases keep their
 * dedicated paths until later slices. */
static void cg_gen_scalar_ref(CgGen *g, Node *n)
{
    CgLvRef ref;

    cg_lv_ref_init(g, &ref, n);
    if (ref.addr_off)
        cg_gen_i32_binop_lv(g, n, &ref);
}

/* Phase 4: FP LHS simple/compound assignments through CgLvRef. */
static void cg_gen_fp_ref(CgGen *g, Node *n)
{
    CgLvRef ref;
    Type *lt = n->lhs->type;

    cg_lv_ref_init(g, &ref, n);
    if (!ref.addr_off)
        return;
    if (n->op == OP_ASSIGN) {
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
            cg_bi_to_scalar(g, n->rhs, lt);
        } else {
            cg_gen_expr(g, n->rhs);
            cg_fp_convert(g, lt, n->rhs ? n->rhs->type : NULL);
        }
        cg_lv_store_fp(g, &ref, lt);
        return;
    }
    {
        Type *ct = (n->cast_ty && cg_fp_type(n->cast_ty))
                       ? n->cast_ty
                       : ((lt->kind == TY_FLOAT) ? g->cc->ty_float
                                                 : g->cc->ty_double);
        int is_f32 = (ct->kind == TY_FLOAT);
        cg_lv_load_fp(g, &ref, ct);
        emit8(g, 0x83);
        emit8(g, 0xEC);
        emit8(g, 8);                    /* sub esp, 8 */
        emit8(g, is_f32 ? 0xD9 : 0xDD);
        emit8(g, 0x1C);
        emit8(g, 0x24);                 /* fstp dword/qword [esp] */
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
            cg_bi_to_scalar(g, n->rhs, ct);
        } else {
            cg_gen_expr(g, n->rhs);
            cg_fp_convert(g, ct, n->rhs ? n->rhs->type : NULL);
        }
        emit8(g, is_f32 ? 0xD8 : 0xDC);
        if (n->op == OP_ADD_ASSIGN)      emit8(g, 0x04);
        else if (n->op == OP_SUB_ASSIGN) emit8(g, 0x2C);
        else if (n->op == OP_MUL_ASSIGN) emit8(g, 0x0C);
        else                             emit8(g, 0x3C); /* fdivr [esp] */
        emit8(g, 0x24);
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 8);                    /* add esp, 8 */
        cg_fp_convert(g, lt, ct);
        cg_lv_store_fp(g, &ref, lt);
    }
}

/* v3 Phase C: pointer compound assignment core.  The lvalue address is
 * evaluated exactly once through CgLvRef; the element stride comes from the
 * pointee size, or from the runtime size slot of a VLA pointee.  `void *`,
 * function and incomplete pointees degrade to stride 1 (never 0).  Simple
 * `=` keeps the generic store path; `*=`/`/=` are rejected by the parser. */
static void cg_gen_pointer_ref(CgGen *g, Node *n)
{
    CgLvRef ref;
    Type *lt = n->lhs->type;
    Type *base = lt->base;
    int scale = (base && base->size > 0) ? base->size : 1;
    int scale_off = (base && base->is_vla) ? base->vla_size_off : 0;
    Op bop = (n->op == OP_SUB_ASSIGN) ? OP_SUB : OP_ADD;

    /* Preserve the -O1 direct-local + pure/folded RHS instruction shapes. */
    if (cg_direct_rmw(g, n, 1))
        return;

    cg_lv_ref_init(g, &ref, n);
    if (!ref.addr_off)
        return;

    cg_lv_load_int(g, &ref, lt);         /* old pointer value in EAX */
    emit_push_eax(g);
    if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
        cg_bi_to_scalar(g, n->rhs, lt);
    } else if (n->rhs && n->rhs->type && cg_i64_type(n->rhs->type)) {
        cg_i64_eval_any(g, n->rhs);      /* low 32 bits in EAX */
    } else {
        cg_gen_expr(g, n->rhs);
        /* The parser stores the pointer type in n->cast_ty, which would be
         * the wrong conversion target; convert against the RHS type instead. */
        cg_convert_to(g, lt, n->rhs ? n->rhs->type : NULL);
    }
    emit_pop_ecx(g);                     /* old pointer in ECX */
    cg_emit_binop(g, bop, lt, 0, scale, scale_off, 1, 0);
    cg_lv_store_int(g, &ref, lt);
}

/* Phase 1 assignment facade.  This is the single non-atomic ND_ASSIGN entry;
 * it routes to the existing implementations without changing their behavior.
 * The routing order mirrors the old cg_gen_expr hijack order:
 *   wide LHS -> complex LHS -> complex RHS -> bitfield -> i64 -> FP -> scalar. */
void cg_gen_assign_unified(CgGen *g, Node *n)
{
    Type *lt = n->lhs ? n->lhs->type : NULL;
    Type *rt = n->rhs ? n->rhs->type : NULL;

    if (!lt) {
        cg_err(g, n, "assignment without a left-hand type");
        return;
    }
    if (cg_atomic_lvalue(n->lhs)) {
        cg_gen_atomic_assign(g, n);
        return;
    }
    if (cc_bitint_wide(lt)) {
        bi_gen_assign(g, n);
        return;
    }
    if (cg_cx_type(lt)) {
        cg_cx_gen_assign(g, n);
        return;
    }
    if (rt && cg_cx_type(rt)) {
        if (cg_bf_lvalue(n->lhs))
            cg_cx_gen_bf_assign(g, n);
        else
            cg_cx_gen_assign(g, n);
        return;
    }
    if ((n->op == OP_DIV_ASSIGN || n->op == OP_MOD_ASSIGN) &&
        n->cast_ty && n->cast_ty->kind == TY_BITINT &&
        n->cast_ty->bitint_width > 64 && !cc_bitint_wide(lt)) {
        cg_gen_wide_divmod_ref(g, n);
        return;
    }
    if ((n->op == OP_DIV_ASSIGN || n->op == OP_MOD_ASSIGN) &&
        !cg_bf_lvalue(n->lhs) &&
        n->cast_ty && cg_i64_type(n->cast_ty) &&
        !cc_bitint_wide(lt) && !cg_fp_type(lt) &&
        rt && !cc_bitint_wide(rt) && !cg_fp_type(rt)) {
        cg_gen_i64_divmod_ref(g, n);
        return;
    }
    if ((n->op == OP_DIV_ASSIGN || n->op == OP_MOD_ASSIGN) &&
        !cg_bf_lvalue(n->lhs) &&
        !cg_i64_type(lt) && !cc_bitint_wide(lt) && !cg_fp_type(lt) &&
        rt && !cg_i64_type(rt) && !cc_bitint_wide(rt) && !cg_fp_type(rt) &&
        n->cast_ty && !cg_i64_type(n->cast_ty) &&
        !cc_bitint_wide(n->cast_ty) && !cg_fp_type(n->cast_ty)) {
        cg_gen_scalar_divmod_ref(g, n);
        return;
    }
    if (cg_bf_lvalue(n->lhs)) {
        if ((n->op == OP_DIV_ASSIGN || n->op == OP_MOD_ASSIGN) &&
            n->cast_ty && !cc_bitint_wide(n->cast_ty) &&
            !cg_fp_type(n->cast_ty) && !cg_cx_type(n->cast_ty)) {
            cg_gen_bf_divmod_ref(g, n);
            return;
        }
        if (n->rhs && n->rhs->type && cg_fp_type(n->rhs->type) &&
            !cg_i64_type(lt)) {
            cg_gen_bf_fp_ref(g, n);
            return;
        }
        if (n->rhs && n->rhs->type && cg_fp_type(n->rhs->type) &&
            cg_i64_type(lt)) {
            cg_gen_bf_i64_fp_ref(g, n);
            return;
        }
        if (rt && !cg_i64_type(rt) && !cc_bitint_wide(rt) &&
            !cg_fp_type(rt) && !cg_cx_type(rt) &&
            (n->op == OP_ASSIGN ||
             (n->cast_ty && !cg_i64_type(n->cast_ty) &&
              !cc_bitint_wide(n->cast_ty) && !cg_fp_type(n->cast_ty) &&
              !cg_cx_type(n->cast_ty)))) {
            cg_gen_bf_binop_ref(g, n);
            return;
        }
        if (n->op != OP_SHL_ASSIGN && n->op != OP_SHR_ASSIGN &&
            cg_i64_type(lt) &&
            rt && !cc_bitint_wide(rt) && !cg_fp_type(rt) && !cg_cx_type(rt) &&
            (n->op == OP_ASSIGN ||
             (n->cast_ty && cg_i64_type(n->cast_ty)))) {
            cg_gen_bf_i64_binop_ref(g, n);
            return;
        }
        if (cg_i64_type(lt)) {
            i64_gen_bf_assign(g, n);
            /* Old path went through cg_i64_gen_expr, whose public wrapper
             * normalizes _BitInt(33..64) results after the assignment. */
            cg_bitint_norm(g, lt);
        } else {
            cg_gen_bf_assign32(g, n);
        }
        return;
    }
    if (cg_i64_type(lt)) {
        i64_gen_assign(g, n);
        /* Preserve the cg_i64_gen_expr post-normalization for assignment
         * expressions: int64 s = (bi40 = ...); */
        cg_bitint_norm(g, lt);
        return;
    }
    if (cg_fp_type(lt)) {
        cg_gen_fp_ref(g, n);
        return;
    }
    if (lt->kind == TY_PTR &&
        (n->op == OP_ADD_ASSIGN || n->op == OP_SUB_ASSIGN)) {
        cg_gen_pointer_ref(g, n);
        return;
    }
    if (!type_is_pointerish(lt) && !type_is_aggregate(lt) &&
        (lt->size == 1 || lt->size == 2 || lt->size == 4) &&
        rt && !cg_i64_type(rt) && !cc_bitint_wide(rt) &&
        !cg_fp_type(rt) && !cg_cx_type(rt) && !type_is_aggregate(rt) &&
        (!n->cast_ty ||
         (!cg_i64_type(n->cast_ty) && !cc_bitint_wide(n->cast_ty) &&
          !cg_fp_type(n->cast_ty) && !cg_cx_type(n->cast_ty)))) {
        int doff;
        Type *dt;
        /* Keep the -O1 direct-local/direct-rmw fast paths: they are optimized
         * instruction forms, not a separate assignment semantics. */
        if (cg_direct_local(n->lhs, &doff, &dt)) {
            cg_gen_assign(g, n);
            return;
        }
        cg_gen_scalar_ref(g, n);
        return;
    }
    cg_gen_assign(g, n);
}

static Type *cg_call_func_type(Node *callee)
{
    Type *t;

    if (!callee)
        return NULL;
    if (callee->kind == ND_VAR && callee->sym &&
        callee->sym->kind == SYM_FUNC)
        return callee->sym->type;
    t = callee->type;
    if (!t)
        return NULL;
    if (t->kind == TY_FUNC)
        return t;
    if (t->kind == TY_PTR && t->base && t->base->kind == TY_FUNC)
        return t->base;
    return NULL;
}

/* Expected type of argument `index`, or NULL for variadic / old-style. */
static Type *cg_call_param_type(Node *callee, int index)
{
    Type *ft = cg_call_func_type(callee);

    if (!ft)
        return NULL;
    if (ft->nparams == 0 && ft->is_variadic)
        return NULL;
    if (index >= 0 && index < ft->nparams)
        return ft->params[index];
    return NULL;
}

static int cg_arg_bytes(Node *arg, Type *param)
{
    Type *ty = param ? param : (arg ? arg->type : NULL);

    if (type_is_aggregate(ty))
        return cc_align_up(ty->size, 4);
    if (cg_fp_type(ty))
        return ty->kind == TY_DOUBLE ? 8 : 4;
    if (cg_i64_type(ty))
        return 8;
    return 4;
}

static int cg_args_total(Node *arg, Node *callee)
{
    int total = 0;
    int index = 0;

    for (; arg; arg = arg->next, index++)
        total += cg_arg_bytes(arg, cg_call_param_type(callee, index));
    return total;
}

static void cg_push_args_rev(CgGen *g, Node *arg, Node *callee, int index)
{
    Type *param;
    Type *ty;

    if (!arg)
        return;
    cg_push_args_rev(g, arg->next, callee, index + 1);
    param = cg_call_param_type(callee, index);
    ty = param ? param : arg->type;

    if (cc_bitint_wide(ty)) {
        cg_bi_push_arg(g, arg, ty);
    } else if (arg->type && cc_bitint_wide(arg->type) && !cg_cx_type(ty)) {
        cg_bi_to_scalar(g, arg, ty);
        if (cg_fp_type(ty)) {
            cg_fp_push_arg(g, ty);
        } else if (cg_i64_type(ty)) {
            emit8(g, 0x52);         /* push edx (high half) */
            emit8(g, 0x50);         /* push eax (low half) */
        } else {
            emit_push_eax(g);
        }
    } else if (arg->type && cg_cx_type(arg->type) && !cg_cx_type(ty)) {
        cg_cx_to_scalar(g, arg, ty);
        if (cg_fp_type(ty)) {
            cg_fp_push_arg(g, ty);
        } else if (cg_i64_type(ty)) {
            emit8(g, 0x52);         /* push edx (high half) */
            emit8(g, 0x50);         /* push eax (low half) */
        } else {
            emit_push_eax(g);
        }
    } else if (type_is_aggregate(ty) || type_is_aggregate(arg->type)) {
        cg_struct_arg(g, arg);
    } else if (cg_fp_type(ty)) {
        cg_gen_expr(g, arg);
        cg_fp_convert(g, ty, arg->type);
        cg_fp_push_arg(g, ty);
    } else if (cg_i64_type(ty)) {
        cg_i64_eval_to(g, arg, ty);
        emit8(g, 0x52);         /* push edx (high half) */
        emit8(g, 0x50);         /* push eax (low half) */
    } else {
        cg_gen_expr(g, arg);
        cg_convert_to(g, ty, arg->type);
        emit_push_eax(g);
    }
}

void cg_gen_call(CgGen *g, Node *n)
{
    Node *callee = n->lhs;
    Node *arg = n->args;
    int total = cg_args_total(arg, callee);
    int sret = type_is_aggregate(n->type);
    int sret_off = n->sret_off;
    Sym *direct = NULL;

    if (sret && sret_off == 0) {
        cg_err(g, n, "internal error: structure return without a temporary slot");
        sret = 0;
    }

    if (callee && callee->kind == ND_VAR && callee->sym &&
        callee->sym->kind == SYM_FUNC)
        direct = callee->sym;

    if (direct) {
        cg_push_args_rev(g, arg, callee, 0);
        if (sret) {
            /* Hidden sret argument 0 is pushed last (cdecl right-to-left). */
            emit_lea_eax_ebp(g, sret_off);
            emit_push_eax(g);
            total += 4;
        }
        cg_emit_call_sym(g, direct, n);
        emit_add_esp_imm(g, total);
        if (sret)
            emit_lea_eax_ebp(g, sret_off);
        return;
    }

    /* Indirect call: the target sits just above the argument list. */
    cg_gen_expr(g, callee);
    emit_push_eax(g);
    cg_push_args_rev(g, arg, callee, 0);
    if (sret) {
        emit_lea_eax_ebp(g, sret_off);
        emit_push_eax(g);
        total += 4;
    }
    emit_call_esp_disp(g, total);
    emit_add_esp_imm(g, total + 4);
    if (sret)
        emit_lea_eax_ebp(g, sret_off);
}

/* ------------------------------------------------------------------ */
/* Increment/decrement                                                 */
/* ------------------------------------------------------------------ */

static void cg_gen_incdec(CgGen *g, Node *n)
{
    Type *t = n->lhs ? n->lhs->type : NULL;
    int delta = 1;
    int scale_off = 0;
    int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);

    if (cg_direct_rmw(g, n, 1))
        return;
    if (cg_bf_lvalue(n->lhs)) {
        cg_gen_bf_incdec32(g, n);
        return;
    }
    if (cc_bitint_wide(t)) {
        cg_bi_gen_expr(g, n);
        return;
    }
    if (cg_fp_type(t)) {
        cg_fp_gen_incdec(g, n);
        return;
    }
    if (type_is_pointerish(t) && t && t->base) {
        if (t->base->is_vla)
            scale_off = t->base->vla_size_off;
        else if (t->base->size > 0)
            delta = t->base->size;
    }

    cg_gen_addr(g, n->lhs);
    emit_push_eax(g);
    emit_mov_ecx_eax(g);
    cg_load_ecx(g, t);
    cg_convert_to(g, t, t);
    if (post)
        emit_mov_edx_eax(g);
    if (scale_off) {
        emit_mov_ecx_ebp_disp(g, scale_off);
        if (n->op == OP_PRE_DEC || n->op == OP_POST_DEC) {
            emit8(g, 0x29);
            emit8(g, 0xC8);         /* sub eax, ecx */
        } else {
            emit8(g, 0x01);
            emit8(g, 0xC8);         /* add eax, ecx */
        }
    } else if (n->op == OP_PRE_DEC || n->op == OP_POST_DEC) {
        emit_sub_eax_imm(g, (unsigned int)delta);
    } else {
        emit_add_eax_imm(g, (unsigned int)delta);
    }
    cg_convert_to(g, t, t);
    emit_pop_ecx(g);
    cg_store_ecx(g, t);
    if (post)
        emit_mov_eax_edx(g);
}

/* ------------------------------------------------------------------ */
/* C99 bit-fields (M7c)                                                */
/* ------------------------------------------------------------------ */

int cg_bf_lvalue(Node *n)
{
    return n && n->kind == ND_MEMBER && n->member && n->member->is_bitfield;
}

static int cg_bf_unit_size(Member *m)
{
    int ub = m ? m->bf_unit_size : 4;
    if (ub < 1)
        ub = 1;
    if (ub > 8)
        ub = 8;
    return ub;
}

/* C99: a bit-field declared without `unsigned` is signed unless its type is
 * explicitly unsigned (including _Bool, which only has values 0/1). */
static int cg_bf_signed(Member *m)
{
    if (!m || !m->type)
        return 0;
    if (m->type->kind == TY_BOOL)
        return 0;
    return m->type->is_unsigned ? 0 : 1;
}

static unsigned int cg_bf_mask(int width)
{
    if (width >= 32)
        return 0xFFFFFFFFu;
    if (width <= 0)
        return 0;
    return (1u << width) - 1u;
}

/* Shift EAX by a constant amount; ext = 4 (shl), 5 (shr), 7 (sar). */
static void cg_bf_shift_eax(CgGen *g, unsigned int ext, int n)
{
    if (n <= 0)
        return;
    emit8(g, 0xC1);
    emit8(g, (0xC0u | (ext << 3)));
    emit8(g, (unsigned int)(n & 31));
}

/* Call a 64-bit shift helper with the value already in EDX:EAX. */
static void cg_bf_shift64(CgGen *g, const char *name, int n)
{
    if (n <= 0)
        return;
    if (!g->out->obj_mode && !rt_find_export(name)) {
        cg_err(g, NULL, "missing 64-bit runtime helper '%s'", name);
        return;
    }
    emit8(g, 0x68);                 /* push imm32 (count) */
    emit32(g, (unsigned int)n);
    emit8(g, 0x52);                 /* push edx (value hi) */
    emit8(g, 0x50);                 /* push eax (value lo) */
    cg_emit_call_name(g, name, NULL);
    emit8(g, 0x83);
    emit8(g, 0xC4);
    emit8(g, 12);                   /* add esp, 12 */
}

/* Read the storage unit at [EAX] and extract the bit-field value:
 * 1/2/4-byte units leave the sign/zero-extended value in EAX, 8-byte units
 * (long long) leave it in EDX:EAX. */
void cg_bf_read_unit(CgGen *g, Member *m)
{
    int ub = cg_bf_unit_size(m);
    int off = m->bit_offset;
    int w = m->bit_width;
    int sgn = cg_bf_signed(m);

    if (ub > 4) {
        uint64_t mask;

        if (ub == 5) {
            emit8(g, 0x0F); emit8(g, 0xB6); emit8(g, 0x50); emit8(g, 0x04); /* movzx edx, byte [eax+4] */
        } else if (ub == 6) {
            emit8(g, 0x0F); emit8(g, 0xB7); emit8(g, 0x50); emit8(g, 0x04); /* movzx edx, word [eax+4] */
        } else if (ub == 7) {
            emit8(g, 0x0F); emit8(g, 0xB6); emit8(g, 0x50); emit8(g, 0x06); /* movzx edx, byte [eax+6] */
            emit8(g, 0xC1); emit8(g, 0xE2); emit8(g, 16);                   /* shl edx, 16 */
            emit8(g, 0x66); emit8(g, 0x8B); emit8(g, 0x50); emit8(g, 0x04); /* mov dx, [eax+4] */
        } else {
            emit8(g, 0x8B); emit8(g, 0x50); emit8(g, 0x04);                 /* mov edx, [eax+4] */
        }
        emit8(g, 0x8B);
        emit8(g, 0x00);             /* mov eax, [eax] */
        if (off)
            cg_bf_shift64(g, "__lshrdi3", off);
        if (sgn) {
            if (w < 64) {
                cg_bf_shift64(g, "__ashldi3", 64 - w);
                cg_bf_shift64(g, "__ashrdi3", 64 - w);
            }
        } else if (w < 64) {
            mask = ((uint64_t)1 << w) - 1;
            emit8(g, 0x25);         /* and eax, imm32 */
            emit32(g, (unsigned int)mask);
            emit8(g, 0x81);
            emit8(g, 0xE2);         /* and edx, imm32 */
            emit32(g, (unsigned int)(mask >> 32));
        }
        return;
    }

    if (ub == 1) {
        emit8(g, 0x0F);
        emit8(g, 0xB6);
        emit8(g, 0x00);             /* movzx eax, byte [eax] */
    } else if (ub == 2) {
        emit8(g, 0x0F);
        emit8(g, 0xB7);
        emit8(g, 0x00);             /* movzx eax, word [eax] */
    } else if (ub == 3) {
        emit8(g, 0x0F); emit8(g, 0xB7); emit8(g, 0x08);                 /* movzx ecx, word [eax] */
        emit8(g, 0x0F); emit8(g, 0xB6); emit8(g, 0x40); emit8(g, 0x02); /* movzx eax, byte [eax+2] */
        emit8(g, 0xC1); emit8(g, 0xE0); emit8(g, 16);                   /* shl eax, 16 */
        emit8(g, 0x09); emit8(g, 0xC8);                                 /* or eax, ecx */
    } else {
        emit8(g, 0x8B);
        emit8(g, 0x00);             /* mov eax, [eax] */
    }

    if (sgn) {
        cg_bf_shift_eax(g, 4, 32 - off - w);   /* shl eax, ... */
        cg_bf_shift_eax(g, 7, 32 - w);         /* sar eax, ... */
    } else {
        cg_bf_shift_eax(g, 5, off);            /* shr eax, off */
        if (w < 32)
            emit8(g, 0x25), emit32(g, cg_bf_mask(w)); /* and eax, mask */
    }
    if (cg_i64_type(m->type)) {
        if (sgn)
            emit_cdq(g);
        else {
            emit8(g, 0x31);
            emit8(g, 0xD2);                    /* xor edx, edx */
        }
    }
}

/* Store the value in EAX (1/2/4-byte unit) or EDX:EAX (8-byte unit) into the
 * bit-field whose unit base is in ECX.  Masks/normalizes to `bit_width`,
 * preserves all neighbouring bits, and leaves the resulting member value
 * (sign/zero extended) in EAX / EDX:EAX. */
void cg_bf_store_unit(CgGen *g, Member *m)
{
    int ub = cg_bf_unit_size(m);
    int off = m->bit_offset;
    int w = m->bit_width;
    int sgn = cg_bf_signed(m);
    unsigned int mask = cg_bf_mask(w);

    if (ub > 4) {
        uint64_t mask64 = (w >= 64) ? ~(uint64_t)0
                                    : (((uint64_t)1 << w) - 1);
        uint64_t shifted = mask64 << off;

        emit8(g, 0x51);             /* push ecx (unit address) */
        if (off)
            cg_bf_shift64(g, "__ashldi3", off);
        if (mask64 != ~(uint64_t)0) {
            emit8(g, 0x25);
            emit32(g, (unsigned int)shifted);
            emit8(g, 0x81);
            emit8(g, 0xE2);
            emit32(g, (unsigned int)(shifted >> 32));
        }
        emit8(g, 0x52);             /* push edx (field hi) */
        emit8(g, 0x50);             /* push eax (field lo) */
        emit8(g, 0x8B);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, 0x08);             /* mov ecx, [esp+8] (address) */
        if (ub == 5) {
            emit8(g, 0x0F); emit8(g, 0xB6); emit8(g, 0x51); emit8(g, 0x04); /* movzx edx, byte [ecx+4] */
        } else if (ub == 6) {
            emit8(g, 0x0F); emit8(g, 0xB7); emit8(g, 0x51); emit8(g, 0x04); /* movzx edx, word [ecx+4] */
        } else if (ub == 7) {
            emit8(g, 0x0F); emit8(g, 0xB6); emit8(g, 0x51); emit8(g, 0x06); /* movzx edx, byte [ecx+6] */
            emit8(g, 0xC1); emit8(g, 0xE2); emit8(g, 16);                   /* shl edx, 16 */
            emit8(g, 0x66); emit8(g, 0x8B); emit8(g, 0x51); emit8(g, 0x04); /* mov dx, [ecx+4] */
        } else {
            emit8(g, 0x8B); emit8(g, 0x51); emit8(g, 0x04);                 /* mov edx, [ecx+4] (old hi) */
        }
        emit8(g, 0x8B);
        emit8(g, 0x01);             /* mov eax, [ecx] (old lo) */
        emit8(g, 0x25);
        emit32(g, (unsigned int)~shifted);
        emit8(g, 0x81);
        emit8(g, 0xE2);
        emit32(g, (unsigned int)(~shifted >> 32));
        emit8(g, 0x0B);
        emit8(g, 0x04);
        emit8(g, 0x24);             /* or eax, [esp] */
        emit8(g, 0x0B);
        emit8(g, 0x54);
        emit8(g, 0x24);
        emit8(g, 0x04);             /* or edx, [esp+4] */
        emit8(g, 0x89);
        emit8(g, 0x01);             /* mov [ecx], eax */
        if (ub == 5) {
            emit8(g, 0x88); emit8(g, 0x51); emit8(g, 0x04);                 /* mov [ecx+4], dl */
        } else if (ub == 6) {
            emit8(g, 0x66); emit8(g, 0x89); emit8(g, 0x51); emit8(g, 0x04); /* mov [ecx+4], dx */
        } else if (ub == 7) {
            emit8(g, 0x66); emit8(g, 0x89); emit8(g, 0x51); emit8(g, 0x04); /* mov [ecx+4], dx */
            emit8(g, 0xC1); emit8(g, 0xEA); emit8(g, 16);                   /* shr edx, 16 */
            emit8(g, 0x88); emit8(g, 0x51); emit8(g, 0x06);                 /* mov [ecx+6], dl */
        } else {
            emit8(g, 0x89); emit8(g, 0x51); emit8(g, 0x04);                 /* mov [ecx+4], edx */
        }
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 8);                /* add esp, 8 */
        emit8(g, 0x59);             /* pop ecx (address) */
        emit8(g, 0x89);
        emit8(g, 0xC8);             /* mov eax, ecx */
        cg_bf_read_unit(g, m);
        return;
    }

    /* C99 6.3.1.2: any conversion to _Bool keeps only 0/1, which matters for
     * compound assignments and ++/-- as well as plain `=`. */
    if (m->type && m->type->kind == TY_BOOL) {
        emit8(g, 0x85);
        emit8(g, 0xC0);             /* test eax, eax */
        emit8(g, 0x0F);
        emit8(g, 0x95);
        emit8(g, 0xC0);             /* setne al */
        emit8(g, 0x0F);
        emit8(g, 0xB6);
        emit8(g, 0xC0);             /* movzx eax, al */
    }
    if (w < 32)
        emit8(g, 0x25), emit32(g, mask);    /* and eax, mask */
    if (off)
        cg_bf_shift_eax(g, 4, off);         /* shl eax, bit_offset */
    emit8(g, 0x89);
    emit8(g, 0xC2);                         /* mov edx, eax */
    if (ub == 1) {
        emit8(g, 0x0F);
        emit8(g, 0xB6);
        emit8(g, 0x01);                     /* movzx eax, byte [ecx] */
    } else if (ub == 2) {
        emit8(g, 0x0F);
        emit8(g, 0xB7);
        emit8(g, 0x01);                     /* movzx eax, word [ecx] */
    } else if (ub == 3) {
        emit8(g, 0x0F); emit8(g, 0xB6); emit8(g, 0x41); emit8(g, 0x02); /* movzx eax, byte [ecx+2] */
        emit8(g, 0xC1); emit8(g, 0xE0); emit8(g, 16);                   /* shl eax, 16 */
        emit8(g, 0x66); emit8(g, 0x8B); emit8(g, 0x01);                 /* mov ax, [ecx] */
    } else {
        emit8(g, 0x8B);
        emit8(g, 0x01);                     /* mov eax, [ecx] (old) */
    }
    emit8(g, 0x25);                         /* and eax, ~field */
    emit32(g, ~(mask << off));
    emit8(g, 0x09);
    emit8(g, 0xD0);                         /* or eax, edx */
    if (ub == 1) {
        emit8(g, 0x88);
        emit8(g, 0x01);                     /* mov [ecx], al */
    } else if (ub == 2) {
        emit8(g, 0x66);
        emit8(g, 0x89);
        emit8(g, 0x01);                     /* mov [ecx], ax */
    } else if (ub == 3) {
        emit8(g, 0x66); emit8(g, 0x89); emit8(g, 0x01);                 /* mov [ecx], ax */
        emit_push_eax(g);
        emit8(g, 0xC1); emit8(g, 0xE8); emit8(g, 16);                   /* shr eax, 16 */
        emit8(g, 0x88); emit8(g, 0x41); emit8(g, 0x02);                 /* mov [ecx+2], al */
        emit_pop_eax(g);
    } else {
        emit8(g, 0x89);
        emit8(g, 0x01);                     /* mov [ecx], eax */
    }

    cg_bf_shift_eax(g, 5, off);             /* shr eax, bit_offset */
    if (w < 32)
        emit8(g, 0x25), emit32(g, mask);    /* and eax, mask */
    if (sgn && w < 32) {
        cg_bf_shift_eax(g, 4, 32 - w);      /* shl eax, 32-width */
        cg_bf_shift_eax(g, 7, 32 - w);      /* sar eax, 32-width */
    }
    if (cg_i64_type(m->type)) {
        if (sgn)
            emit_cdq(g);
        else {
            emit8(g, 0x31);
            emit8(g, 0xD2);                 /* xor edx, edx */
        }
    }
}

void cg_bf_extend_value(CgGen *g, Member *m)
{
    if (!m || cg_bf_unit_size(m) <= 4)
        return;
    if (cg_i64_type(m->type))
        return;                 /* already EDX:EAX */
    if (cg_bf_signed(m))
        emit_cdq(g);
    else {
        emit8(g, 0x31);
        emit8(g, 0xD2);         /* xor edx, edx */
    }
}

void cg_lv_ref_init(CgGen *g, CgLvRef *ref, Node *assign)
{
    Node *lhs = assign ? assign->lhs : NULL;

    ref->lv.expr = lhs;
    ref->lv.type = lhs ? lhs->type : NULL;
    ref->lv.member = (lhs && cg_bf_lvalue(lhs)) ? lhs->member : NULL;
    ref->addr_off = assign ? assign->assign_off : 0;
    if (!lhs || !ref->addr_off) {
        cg_err(g, lhs, "internal error: assignment lvalue has no address slot");
        return;
    }
    cg_gen_addr(g, lhs);            /* evaluate the lvalue exactly once */
    emit_mov_ebp_disp_eax(g, ref->addr_off);
}

void cg_lv_addr(CgGen *g, const CgLvRef *ref)
{
    emit_mov_eax_ebp_disp(g, ref->addr_off);
}

void cg_lv_load_int(CgGen *g, const CgLvRef *ref, Type *as)
{
    cg_lv_addr(g, ref);
    if (ref->lv.member) {
        cg_bf_read_unit(g, ref->lv.member);
        if (as)
            cg_convert_to(g, as, ref->lv.member->type);
    } else {
        cg_load(g, ref->lv.type);
        if (as)
            cg_convert_to(g, as, ref->lv.type);
    }
}

void cg_lv_store_int(CgGen *g, const CgLvRef *ref, Type *from)
{
    if (!from)
        return;
    if (ref->lv.member) {
        if (cg_i64_type(from)) {
            emit8(g, 0x52);         /* push edx */
            emit_push_eax(g);
        } else {
            emit_push_eax(g);
        }
        cg_lv_addr(g, ref);
        emit_mov_ecx_eax(g);
        if (cg_i64_type(from)) {
            emit_pop_eax(g);
            emit8(g, 0x5A);         /* pop edx */
        } else {
            emit_pop_eax(g);
        }
        cg_bf_extend_value(g, ref->lv.member);
        cg_bf_store_unit(g, ref->lv.member);
        return;
    }
    if (cg_i64_type(from)) {
        emit8(g, 0x52);             /* push edx */
        emit_push_eax(g);
    } else {
        emit_push_eax(g);
    }
    cg_lv_addr(g, ref);
    emit_mov_ecx_eax(g);
    if (cg_i64_type(from)) {
        emit_pop_eax(g);
        emit8(g, 0x5A);             /* pop edx */
    } else {
        emit_pop_eax(g);
    }
    cg_store_ecx(g, from);
}

void cg_lv_load_fp(CgGen *g, const CgLvRef *ref, Type *as)
{
    cg_lv_addr(g, ref);
    cg_fp_load_eax(g, ref->lv.type);
    if (as)
        cg_fp_convert(g, as, ref->lv.type);
}

void cg_lv_store_fp(CgGen *g, const CgLvRef *ref, Type *from)
{
    cg_fp_convert(g, ref->lv.type, from);
    cg_lv_addr(g, ref);
    emit_mov_ecx_eax(g);
    cg_fp_store_keep_ecx(g, ref->lv.type);
}

void cg_gen_bf_load(CgGen *g, Node *n)
{
    cg_gen_addr(g, n);
    cg_bf_read_unit(g, n->member);
}

/* Read-modify-write forms for the 32-bit path (unit bytes <= 4). */
static void cg_gen_bf_assign32(CgGen *g, Node *n)
{
    Member *m = n->lhs->member;

    if (n->op == OP_ASSIGN) {
        cg_gen_addr(g, n->lhs);
        if (n->assign_off)
            emit_mov_ebp_disp_eax(g, n->assign_off);
        else
            emit_push_eax(g);
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type)) {
            cg_bi_to_scalar(g, n->rhs, m->type);
        } else {
            cg_gen_expr(g, n->rhs);
            cg_convert_to(g, m->type, n->rhs ? n->rhs->type : NULL);
        }
        cg_bf_extend_value(g, m);
        if (n->assign_off)
            emit_mov_ecx_ebp_disp(g, n->assign_off);
        else
            emit_pop_ecx(g);
        cg_bf_store_unit(g, m);
        return;
    }
    if (n->op == OP_PRE_INC || n->op == OP_PRE_DEC ||
        n->op == OP_POST_INC || n->op == OP_POST_DEC) {
        cg_gen_bf_incdec32(g, n);
        return;
    }

    {
        Op bop = compound_base_op(n->op);

        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);
        emit8(g, 0x8B);
        emit8(g, 0x04);
        emit8(g, 0x24);              /* mov eax, [esp] (unit address) */
        cg_bf_read_unit(g, m);
        emit_push_eax(g);            /* old member value */
        if (n->rhs && n->rhs->type && cc_bitint_wide(n->rhs->type))
            cg_bi_to_scalar(g, n->rhs, m->type);
        else
            cg_gen_expr(g, n->rhs);
        emit_pop_ecx(g);             /* old -> ECX */
        cg_emit_binop(g, bop, m->type, 0, 1, 0, 0, 0);
        cg_bf_extend_value(g, m);
        emit_pop_ecx(g);             /* address -> ECX */
        cg_bf_store_unit(g, m);
    }
}

static void cg_gen_bf_incdec32(CgGen *g, Node *n)
{
    Member *m = n->lhs->member;
    int post = (n->op == OP_POST_INC || n->op == OP_POST_DEC);
    int dec = (n->op == OP_PRE_DEC || n->op == OP_POST_DEC);

    cg_gen_addr(g, n->lhs);
    emit_push_eax(g);
    emit8(g, 0x8B);
    emit8(g, 0x04);
    emit8(g, 0x24);                  /* mov eax, [esp] */
    cg_bf_read_unit(g, m);           /* old member value in EAX */
    if (post)
        emit_push_eax(g);            /* keep old; address at [esp+4] */
    if (dec)
        emit_sub_eax_imm(g, 1);
    else
        emit_add_eax_imm(g, 1);
    if (cg_bf_unit_size(m) > 4) {
        if (cg_bf_signed(m))
            emit_cdq(g);
        else {
            emit8(g, 0x31);
            emit8(g, 0xD2);
        }
    }
    if (post) {
        emit8(g, 0x8B);
        emit8(g, 0x4C);
        emit8(g, 0x24);
        emit8(g, 0x04);              /* mov ecx, [esp+4] (address) */
        cg_bf_store_unit(g, m);
        emit_pop_eax(g);             /* result = old value */
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 4);                 /* discard saved address */
    } else {
        emit_pop_ecx(g);             /* address */
        cg_bf_store_unit(g, m);
    }
}

/* ------------------------------------------------------------------ */
/* Local initializers                                                  */
/* ------------------------------------------------------------------ */

static void cg_store_local_expr(CgGen *g, Sym *s, int off, Type *t,
                                Node *expr)
{
    if (cc_bitint_wide(t)) {
        cg_emit_local_addr(g, s, off);
        emit_push_eax(g);
        cg_bi_eval_to_ptr(g, expr, t, 0);
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 0x04);             /* add esp, 4 */
        return;
    }
    if (cg_cx_type(t)) {
        cg_emit_local_addr(g, s, off);
        emit_push_eax(g);
        cg_cx_eval_to_ptr(g, expr, t, 0);
        emit8(g, 0x83);
        emit8(g, 0xC4);
        emit8(g, 0x04);
        return;
    }
    if (type_is_aggregate(t)) {
        cg_gen_expr(g, expr);
        emit_push_esi(g);
        emit_push_edi(g);
        emit_mov_esi_eax(g);
        cg_emit_local_addr(g, s, off);
        emit_mov_edi_eax(g);
        emit_mov_ecx_imm(g, (unsigned int)t->size);
        emit_rep_movsb(g);
        emit_pop_edi(g);
        emit_pop_esi(g);
        return;
    }
    /* M12a: evaluate the scalar initializer BEFORE taking the destination
     * address.  `volatile int r = setjmp(env);` resumes through longjmp()
     * with ESP restored, so a destination address left on the stack by the
     * old push/addressing order would be overwritten by longjmp's own call
     * frame.  The value is pushed instead and the EBP-relative address is
     * recomputed after the RHS has returned. */
    if (cg_i64_type(t)) {
        cg_i64_eval_to(g, expr, t);
        cg_bitint_norm(g, t);
        emit8(g, 0x52);             /* push edx */
        emit_push_eax(g);           /* push eax */
        cg_emit_local_addr(g, s, off);
        emit_mov_ecx_eax(g);        /* ecx = destination */
        emit_pop_eax(g);            /* eax = low word */
        emit8(g, 0x5A);             /* pop edx */
    } else {
        if (expr && cg_cx_type(expr->type))
            cg_cx_to_scalar(g, expr, t);
        else if (expr && expr->type && cc_bitint_wide(expr->type))
            cg_bi_to_scalar(g, expr, t);
        else {
            cg_gen_expr(g, expr);
            cg_convert_to(g, t, expr ? expr->type : NULL);
        }
        emit_push_eax(g);           /* value */
        cg_emit_local_addr(g, s, off);
        emit_mov_ecx_eax(g);        /* ecx = destination */
        emit_pop_eax(g);            /* eax = value */
    }
    cg_store_ecx(g, t);
}

static void cg_walk_local_init(CgGen *g, Sym *sym, InitItem *it, Type *t)
{
    if (!it || !sym)
        return;
    if (it->kind == INIT_LIST) {
        InitItem *c;
        for (c = it->children; c; c = c->next) {
            Type *ct = child_type(t, c->index);
            if (ct)
                cg_walk_local_init(g, sym, c, ct);
        }
        return;
    }
    if (it->kind == INIT_STR) {
        cg_copy_str_local(g, sym, it->offset, it->str,
                          t && t->size > 0 ? t->size : it->str_len);
        return;
    }
    if (it->kind == INIT_EXPR) {
        if (it->bf_member) {
            Member *m = it->bf_member;
            cg_emit_local_addr(g, sym, it->offset);
            emit_push_eax(g);
            if (cg_bf_unit_size(m) > 4)
                cg_i64_eval_to(g, it->expr, m->type);
            else {
                cg_gen_expr(g, it->expr);
                cg_convert_to(g, m->type, it->expr ? it->expr->type : NULL);
            }
            emit_pop_ecx(g);
            cg_bf_store_unit(g, m);
            return;
        }
        if (t && (cc_is_scalar(t) || t->kind == TY_PTR ||
                  type_is_aggregate(t)))
            cg_store_local_expr(g, sym, it->offset, t, it->expr);
        else
            cg_err(g, it->expr, "invalid initializer");
        return;
    }
}

static void cg_gen_local_init(CgGen *g, Node *n)
{
    Sym *s = n->sym;
    if (!s)
        return;
    if (n->strlit) {
        cg_copy_str_local(g, s, 0, n->strlit,
                          s->type && s->type->size > 0
                              ? s->type->size : n->strlit->len);
        return;
    }
    if (!n->init_items)
        return;
    if (n->init_items->kind == INIT_LIST && s->type && s->type->size > 0)
        cg_zero_local(g, s, 0, s->type->size);
    cg_walk_local_init(g, s, n->init_items, s->type);
}

/* M7b: evaluate a compound literal and leave its address in EAX.  A
 * function-scope object is zeroed and re-initialized on every evaluation;
 * a file-scope one already lives in .data and only needs its address. */
static void cg_gen_compound(CgGen *g, Node *n)
{
    Sym *s = n ? n->sym : NULL;

    if (!s) {
        cg_err(g, n, "internal error: compound literal without storage");
        emit_xor_eax_eax(g);
        return;
    }
    if (s->is_local && !s->is_static) {
        if (s->type && s->type->size > 0)
            cg_zero_local(g, s, 0, s->type->size);
        if (n->init_items)
            cg_walk_local_init(g, s, n->init_items, s->type);
        cg_emit_local_addr(g, s, 0);
        return;
    }
    cg_mov_sym_addr(g, s, 0, n);
}

/* C99 VLA (M7d): evaluate the run-time dimensions of a VLA type chain
 * innermost-first, caching each dimension count and byte size in the hidden
 * frame slots reserved by the parser. */
static void cg_gen_vla_dims(CgGen *g, Type *t)
{
    if (!t)
        return;
    if (t->kind == TY_PTR) {
        cg_gen_vla_dims(g, t->base);
        return;
    }
    if (t->kind != TY_ARRAY)
        return;
    cg_gen_vla_dims(g, t->base);
    if (!t->is_vla)
        return;

    if (t->vla_len) {
        cg_gen_expr(g, t->vla_len);
    } else {
        emit_mov_eax_imm(g, (unsigned int)(t->array_len > 0 ? t->array_len : 0));
    }
    if (t->vla_dim_off)
        emit_mov_ebp_disp_eax(g, t->vla_dim_off);

    /* Element stride: a VLA element uses its cached run-time size. */
    if (t->base && t->base->is_vla)
        emit_mov_ecx_ebp_disp(g, t->base->vla_size_off);
    else
        emit_mov_ecx_imm(g, (unsigned int)(t->base ? t->base->size : 1));
    emit_imul_eax_ecx(g);
    if (t->vla_size_off)
        emit_mov_ebp_disp_eax(g, t->vla_size_off);
}

static int cg_vla_depth(CgGen *g)
{
    CgVlaBlock *b;
    int n = 0;
    for (b = g->fn ? g->fn->vla_blocks : NULL; b; b = b->next)
        n++;
    return n;
}

/* Restore ESP to the entry value of the outermost VLA block above `mark`. */
static void cg_vla_unwind_to(CgGen *g, CgVlaBlock *mark)
{
    CgVlaBlock *b = g->fn ? g->fn->vla_blocks : NULL;
    CgVlaBlock *outer = NULL;

    while (b && b != mark) {
        outer = b;
        b = b->next;
    }
    if (outer)
        emit_load_esp_ebp(g, outer->saved_esp_off);
}

/* ISO C23 <stdckdint.h> checked arithmetic (M10d).  Exact infinite-precision
 * two's-complement semantics live in the `__ckd_op` runtime helper; codegen
 * only evaluates the three operands and passes their 64-bit sign- or
 * zero-extended values together with the target type's width and signedness.
 *
 * Runtime signature:
 *   int __ckd_op(int op, void *res, int rbytes, int runs,
 *                uint32_t alo, uint32_t ahi, int auns,
 *                uint32_t blo, uint32_t bhi, int buns);
 */
static void cg_gen_ckd(CgGen *g, Node *n)
{
    Node *res = n->lhs;
    Node *a = n->cond;
    Node *b = n->rhs;
    Type *target = n->cast_ty;
    int auns;
    int buns;

    if (!target || !res || !a || !b) {
        cg_err(g, n, "internal error: incomplete checked-arithmetic node");
        emit_xor_eax_eax(g);
        return;
    }
    if (!g->out->obj_mode && !rt_find_export("__ckd_op")) {
        cg_err(g, n, "missing <stdckdint.h> runtime helper '__ckd_op'");
        emit_xor_eax_eax(g);
        return;
    }
    auns = (a->type && a->type->is_unsigned) ? 1 : 0;
    buns = (b->type && b->type->is_unsigned) ? 1 : 0;

    /* Push the ten cdecl arguments right-to-left.  Operand evaluation order
     * is unspecified in ISO C, but every operand is fully evaluated before
     * the helper stores through `res`, so aliasing (`ckd_add(&x, x, 1)`) is
     * safe. */
    emit_push_imm32(g, (unsigned int)buns);
    cg_i64_eval_any(g, b);
    emit8(g, 0x52);             /* push edx: bhi */
    emit_push_eax(g);           /* push eax: blo */
    emit_push_imm32(g, (unsigned int)auns);
    cg_i64_eval_any(g, a);
    emit8(g, 0x52);             /* push edx: ahi */
    emit_push_eax(g);           /* push eax: alo */
    emit_push_imm32(g, (unsigned int)(target->is_unsigned ? 1 : 0));
    emit_push_imm32(g, (unsigned int)target->size);
    cg_gen_expr(g, res);
    emit_push_eax(g);           /* res */
    emit_push_imm32(g, (unsigned int)n->ckd_op);
    cg_emit_call_name(g, "__ckd_op", n);
    emit_add_esp_imm(g, 40);
}

/* ------------------------------------------------------------------ */
/* Expression generation                                               */
/* ------------------------------------------------------------------ */

void cg_gen_expr(CgGen *g, Node *n)
{
    if (!n) {
        emit_xor_eax_eax(g);
        return;
    }
    /* ISO C23 <stddef.h> unreachable() and <stdckdint.h> (M10d). */
    if (n->kind == ND_UNREACHABLE) {
        emit8(g, 0x0F);
        emit8(g, 0x0B);         /* ud2 */
        emit_xor_eax_eax(g);
        return;
    }
    if (n->kind == ND_CKD_OP) {
        cg_gen_ckd(g, n);
        return;
    }
    /* C11 atomic builtins and direct operations on _Atomic lvalues (M8d). */
    if (n->kind == ND_ATOMIC) {
        cg_gen_atomic_expr(g, n);
        return;
    }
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
    /* Phase 1: every non-atomic assignment enters the unified facade before
     * the wide/complex/FP/i64 type hijacks. */
    if (n->kind == ND_ASSIGN) {
        cg_gen_assign_unified(g, n);
        return;
    }
    /* Wide `_BitInt` values are address-valued (M10c). */
    if (n->type && cc_bitint_wide(n->type)) {
        cg_bi_gen_expr(g, n);
        return;
    }
    /* ISO C23 `_Complex` values are address-valued too (M15d). */
    if (n->kind == ND_UN && (n->op == OP_REAL || n->op == OP_IMAG)) {
        cg_cx_gen_expr(g, n);
        return;
    }
    if (n->kind == ND_CAST && n->cast_ty &&
        (cg_cx_type(n->cast_ty) ||
         cg_cx_type(n->lhs ? n->lhs->type : NULL))) {
        cg_cx_gen_expr(g, n);
        return;
    }
    if ((n->kind == ND_BIN) &&
        (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
         n->op == OP_LE || n->op == OP_GT || n->op == OP_GE) &&
        (cg_cx_type(n->lhs ? n->lhs->type : NULL) ||
         cg_cx_type(n->rhs ? n->rhs->type : NULL))) {
        cg_cx_gen_compare(g, n);
        return;
    }
    if (cg_cx_type(n->type)) {
        cg_cx_gen_expr(g, n);
        return;
    }
    /* A cast is routed through the floating-point backend whenever either
     * side is float/double, so fp <-> long long pairs also work. */
    if (n->kind == ND_CAST && n->cast_ty &&
        (cg_fp_type(n->cast_ty) ||
         cg_fp_type(n->lhs ? n->lhs->type : NULL))) {
        cg_fp_gen_cast(g, n);
        return;
    }
    if (cg_fp_type(n->type)) {
        cg_fp_gen_expr(g, n);
        return;
    }
    if (cg_i64_type(n->type)) {
        cg_i64_gen_expr(g, n);
        return;
    }

    switch (n->kind) {
    case ND_NUM:
        if (n->ival == 0)
            emit_mov_eax_zero(g);
        else
            emit_mov_eax_imm(g, (unsigned int)n->ival);
        return;

    case ND_STR:
        cg_mov_str_addr(g, n);
        return;

    case ND_COMPOUND:
        cg_gen_addr(g, n);
        if (!type_is_indirect(n->type))
            cg_load(g, n->type);
        return;

    case ND_VA_START:
        /* ISO C23 6.7.7.4 / 7.16.1.4: store the address of the first
         * variadic argument into the `ap` lvalue.  `n->ival` already includes
         * the hidden sret slot and every fixed parameter's cdecl footprint. */
        cg_gen_addr(g, n->lhs);
        emit_push_eax(g);
        emit_lea_eax_ebp(g, (int)n->ival);
        emit_pop_ecx(g);
        cg_store_ecx(g, n->lhs ? n->lhs->type : NULL);
        return;

    case ND_VAR: {
        int doff;
        Type *dt;

        if (n->sym && n->sym->kind == SYM_FUNC) {
            cg_mov_sym_addr(g, n->sym, 0, n);
            return;
        }
        if (g->out->opt_level > 0 && cg_direct_local(n, &doff, &dt)) {
            cg_direct_xfer(g, doff, dt, 0);
            return;
        }
        cg_gen_addr(g, n);
        cg_load(g, n->type);
        return;
    }

    case ND_MEMBER:
        if (n->member && n->member->is_bitfield) {
            cg_gen_bf_load(g, n);
            return;
        }
        /* fall through */
    case ND_INDEX:
    case ND_UN:
        if (n->kind == ND_UN && n->op == OP_NOT && n->lhs &&
            cg_i64_type(n->lhs->type)) {
            cg_i64_gen_not(g, n);
            return;
        }
        if (n->kind == ND_UN && n->op != OP_DEREF) {
            switch (n->op) {
            case OP_ADDR:
                cg_gen_addr(g, n->lhs);
                return;
            case OP_NEG:
                cg_gen_expr(g, n->lhs);
                emit_neg_eax(g);
                cg_convert_to(g, n->type, n->lhs ? n->lhs->type : NULL);
                return;
            case OP_POS:
                cg_gen_expr(g, n->lhs);
                cg_convert_to(g, n->type, n->lhs ? n->lhs->type : NULL);
                return;
            case OP_BITNOT:
                cg_gen_expr(g, n->lhs);
                emit_not_eax(g);
                cg_convert_to(g, n->type, n->lhs ? n->lhs->type : NULL);
                return;
            case OP_NOT:
                cg_gen_expr(g, n->lhs);
                cg_test_truth(g, n->lhs ? n->lhs->type : NULL);
                emit8(g, 0x0F);
                emit8(g, 0x94);
                emit8(g, 0xC0);     /* sete al */
                emit_movzx_al(g);
                return;
            case OP_PRE_INC:
            case OP_PRE_DEC:
            case OP_POST_INC:
            case OP_POST_DEC:
                cg_gen_incdec(g, n);
                return;
            default:
                cg_err(g, n, "unsupported unary operator");
                emit_xor_eax_eax(g);
                return;
            }
        }
        cg_gen_addr(g, n);
        if (!type_is_indirect(n->type))
            cg_load(g, n->type);
        return;

    case ND_ASSIGN:
        cg_gen_assign_unified(g, n);
        return;

    case ND_BIN:
        if (n->op == OP_EQ || n->op == OP_NE || n->op == OP_LT ||
            n->op == OP_LE || n->op == OP_GT || n->op == OP_GE) {
            Type *ct = n->cast_ty;
            if (ct && cg_cx_type(ct)) {
                cg_cx_gen_compare(g, n);
                return;
            }
            if (ct && cc_bitint_wide(ct)) {
                cg_bi_gen_compare(g, n);
                return;
            }
            if (ct && cg_fp_type(ct)) {
                cg_fp_gen_compare(g, n);
                return;
            }
            if (ct && cg_i64_type(ct)) {
                cg_i64_gen_compare(g, n);
                return;
            }
        }
        if (n->op == OP_LAND || n->op == OP_LOR) {
            int short_lab = cg_new_label(g);
            int end_lab = cg_new_label(g);
            int is_and = (n->op == OP_LAND);

            if (is_and) {
                cg_gen_cond_branch(g, n->lhs, short_lab, 0);
                cg_gen_cond_branch(g, n->rhs, short_lab, 0);
                emit_mov_eax_imm(g, 1);
            } else {
                cg_gen_cond_branch(g, n->lhs, short_lab, 1);
                cg_gen_cond_branch(g, n->rhs, short_lab, 1);
                emit_xor_eax_eax(g);
            }
            emit_jmp_label(g, end_lab);
            cg_place_label(g, short_lab);
            if (is_and)
                emit_xor_eax_eax(g);
            else
                emit_mov_eax_imm(g, 1);
            cg_place_label(g, end_lab);
            return;
        }
        if (cg_gen_bin_opt(g, n))
            return;
        cg_gen_expr(g, n->lhs);
        emit_push_eax(g);
        cg_gen_expr(g, n->rhs);
        emit_pop_ecx(g);
        cg_emit_binop(g, n->op, n->type, cmp_unsigned(n), n->scale,
                      n->scale_off,
                      type_is_pointerish(n->lhs ? n->lhs->type : NULL),
                      type_is_pointerish(n->rhs ? n->rhs->type : NULL));
        cg_bitint_norm(g, n->type);
        return;

    case ND_COND: {
        int else_lab = cg_new_label(g);
        int end_lab = cg_new_label(g);
        cg_gen_cond_branch(g, n->cond, else_lab, 0);
        if (n->then && n->then->type && cc_bitint_wide(n->then->type))
            cg_bi_to_scalar(g, n->then, n->type);
        else {
            cg_gen_expr(g, n->then);
            cg_convert_to(g, n->type, n->then ? n->then->type : NULL);
        }
        emit_jmp_label(g, end_lab);
        cg_place_label(g, else_lab);
        if (n->els && n->els->type && cc_bitint_wide(n->els->type))
            cg_bi_to_scalar(g, n->els, n->type);
        else {
            cg_gen_expr(g, n->els);
            cg_convert_to(g, n->type, n->els ? n->els->type : NULL);
        }
        cg_place_label(g, end_lab);
        return;
    }

    case ND_COMMA:
        cg_gen_discard(g, n->lhs);
        cg_gen_expr(g, n->rhs);
        return;

    case ND_CALL:
        cg_gen_call(g, n);
        return;

    case ND_CAST:
        if ((n->cast_ty && cc_bitint_wide(n->cast_ty)) ||
            (n->lhs && n->lhs->type && cc_bitint_wide(n->lhs->type))) {
            cg_bi_gen_cast(g, n);
            return;
        }
        cg_gen_expr(g, n->lhs);
        if (n->cast_ty && n->cast_ty->kind != TY_VOID)
            cg_convert_to(g, n->cast_ty, n->lhs ? n->lhs->type : NULL);
        else
            cg_fp_discard(g, n->lhs ? n->lhs->type : NULL);
        return;

    case ND_SIZEOF: {
        Type *st = n->cast_ty ? n->cast_ty : n->type;
        if (st && st->is_vla && st->vla_size_off) {
            /* C99: size of a VLA is the run-time byte count. */
            cg_gen_vla_dims(g, st);
            emit_mov_eax_ebp_disp(g, st->vla_size_off);
            return;
        }
        emit_mov_eax_imm(g, st ? (unsigned int)st->size : 0);
        return;
    }

    default:
        cg_err(g, n, "unsupported expression node");
        emit_xor_eax_eax(g);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Labels and goto bookkeeping                                         */
/* ------------------------------------------------------------------ */

static int cg_name_label(CgName **head, const char *name, int *next_id)
{
    CgName *p;
    for (p = *head; p; p = p->next) {
        if (p->name && name && strcmp(p->name, name) == 0)
            return p->label;
    }
    p = (CgName *)malloc(sizeof(CgName));
    if (!p)
        return -1;
    p->name = name;
    p->label = (*next_id)++;
    p->next = *head;
    *head = p;
    return p->label;
}

static void cg_name_set_depth(CgName *head, int label, int depth)
{
    for (; head; head = head->next) {
        if (head->label == label) {
            head->depth = depth;
            return;
        }
    }
}

static int cg_name_depth(CgName *head, int label)
{
    for (; head; head = head->next) {
        if (head->label == label)
            return head->depth;
    }
    return 0;
}

/* M19a: resolve a C label name used by `asm goto` (or a top-level asm jump)
 * to the same per-function label id that ND_GOTO / ND_LABEL use. */
int cg_lookup_c_label(CgGen *g, const char *name)
{
    int id;

    if (!g || !g->fn || !name)
        return -1;
    id = cg_name_label(&g->fn->names, name, &g->next_label);
    return id;
}

/* Track how many VLA-declaring blocks enclose each label so a `goto` can
 * unwind the dynamic stack allocations it jumps out of (M7d). */
static void cg_assign_labels_node(CgName **names, Node *n, int *next_id,
                                  int depth);

static void cg_assign_labels_list(CgName **names, Node *n, int *next_id,
                                  int depth)
{
    for (; n; n = n->next)
        cg_assign_labels_node(names, n, next_id, depth);
}

static void cg_assign_labels_node(CgName **names, Node *n, int *next_id,
                                  int depth)
{
    if (!n)
        return;
    switch (n->kind) {
    case ND_LABEL:
        n->label_id = cg_name_label(names, n->name, next_id);
        cg_name_set_depth(*names, n->label_id, depth);
        n->vla_depth = depth;
        cg_assign_labels_node(names, n->body, next_id, depth);
        break;
    case ND_GOTO:
        n->label_id = cg_name_label(names, n->name, next_id);
        n->vla_depth = depth;
        break;
    case ND_BLOCK:
        if (n->has_vla) {
            cg_assign_labels_list(names, n->body, next_id, depth + 1);
        } else {
            cg_assign_labels_list(names, n->body, next_id, depth);
        }
        break;
    case ND_IF:
        cg_assign_labels_node(names, n->then, next_id, depth);
        cg_assign_labels_node(names, n->els, next_id, depth);
        break;
    case ND_WHILE:
    case ND_DO:
        cg_assign_labels_node(names, n->body, next_id, depth);
        break;
    case ND_FOR:
        cg_assign_labels_list(names, n->init, next_id, depth);
        cg_assign_labels_node(names, n->body, next_id, depth);
        break;
    case ND_SWITCH:
        cg_assign_labels_node(names, n->body, next_id, depth);
        break;
    case ND_CASE:
        cg_assign_labels_node(names, n->body, next_id, depth);
        break;
    default:
        break;
    }
}

static void cg_free_names(CgName *p)
{
    while (p) {
        CgName *next = p->next;
        free(p);
        p = next;
    }
}

/* ------------------------------------------------------------------ */
/* Switch case collection                                              */
/* ------------------------------------------------------------------ */

static void collect_cases(CgGen *g, Node *n, CgCase **head, CgCase **tail,
                          Node **def);

static void collect_cases_list(CgGen *g, Node *n, CgCase **head, CgCase **tail,
                               Node **def)
{
    for (; n; n = n->next)
        collect_cases(g, n, head, tail, def);
}

static void collect_cases(CgGen *g, Node *n, CgCase **head, CgCase **tail,
                          Node **def)
{
    if (!n)
        return;
    switch (n->kind) {
    case ND_CASE: {
        CgCase *c = (CgCase *)malloc(sizeof(CgCase));
        n->label_id = cg_new_label(g);
        if (c) {
            c->node = n;
            c->label = n->label_id;
            c->next = NULL;
            if (*tail)
                (*tail)->next = c;
            else
                *head = c;
            *tail = c;
        }
        if (n->is_default && def)
            *def = n;
        collect_cases(g, n->body, head, tail, def);
        break;
    }
    case ND_BLOCK:
        collect_cases_list(g, n->body, head, tail, def);
        break;
    case ND_IF:
        collect_cases(g, n->then, head, tail, def);
        collect_cases(g, n->els, head, tail, def);
        break;
    case ND_WHILE:
    case ND_DO:
        collect_cases(g, n->body, head, tail, def);
        break;
    case ND_FOR:
        collect_cases(g, n->body, head, tail, def);
        break;
    case ND_LABEL:
        collect_cases(g, n->body, head, tail, def);
        break;
    default:
        break;
    }
}

static void free_cases(CgCase *c)
{
    while (c) {
        CgCase *next = c->next;
        free(c);
        c = next;
    }
}

/* ------------------------------------------------------------------ */
/* Statement generation                                                */
/* ------------------------------------------------------------------ */

static void cg_gen_switch(CgGen *g, Node *n)
{
    CgCase *cases = NULL;
    CgCase *tail = NULL;
    CgCase *c;
    Node *def = NULL;
    int end_lab = cg_new_label(g);
    CgBreak br;

    collect_cases_list(g, n->body, &cases, &tail, &def);
    cg_gen_expr(g, n->cond);
    if (cg_i64_type(n->cond ? n->cond->type : NULL)) {
        /* C23 ordinary enums may be 64-bit (M15a): compare EDX:EAX against
         * the low/high halves of every case value. */
        for (c = cases; c; c = c->next) {
            int skip = cg_new_label(g);
            uint64_t cv = (uint64_t)c->node->case_value;
            emit8(g, 0x3D);         /* cmp eax, imm32 (low) */
            emit32(g, (unsigned int)cv);
            emit_jcc_label(g, 0x5, skip); /* jne skip */
            emit8(g, 0x81);         /* cmp edx, imm32 (high) */
            emit8(g, 0xFA);
            emit32(g, (unsigned int)(cv >> 32));
            emit_jcc_label(g, 0x4, c->label);
            cg_place_label(g, skip);
        }
    } else {
        for (c = cases; c; c = c->next) {
            emit8(g, 0x3D);         /* cmp eax, imm32 */
            emit32(g, (unsigned int)c->node->case_value);
            emit_jcc_label(g, 0x4, c->label);
        }
    }
    emit_jmp_label(g, def ? def->label_id : end_lab);

    br.label = end_lab;
    br.prev = g->fn->breaks;
    br.vla_mark = g->fn->vla_blocks;
    g->fn->breaks = &br;
    cg_gen_stmt(g, n->body);
    g->fn->breaks = br.prev;
    cg_place_label(g, end_lab);
    free_cases(cases);
}

static void cg_gen_stmt(CgGen *g, Node *n)
{
    if (!n)
        return;

    switch (n->kind) {
    case ND_NULL:
        return;

    case ND_BLOCK: {
        CgVlaBlock vb;
        int has = n->has_vla && n->saved_esp_off != 0;

        if (has) {
            emit_store_esp_ebp(g, n->saved_esp_off);
            vb.saved_esp_off = n->saved_esp_off;
            vb.next = g->fn->vla_blocks;
            g->fn->vla_blocks = &vb;
        }
        cg_gen_stmt_list(g, n->body);
        if (has) {
            g->fn->vla_blocks = vb.next;
            emit_load_esp_ebp(g, n->saved_esp_off);
        }
        return;
    }

    case ND_VLA_DECL: {
        Sym *s = n->sym;
        if (!s)
            return;
        cg_gen_vla_dims(g, s->type);
        if (s->type && s->type->kind == TY_ARRAY && s->type->is_vla) {
            /* C99 VLA: allocate align16(byte size) on the stack and remember
             * the base pointer in the variable's frame slot. */
            if (s->type->vla_size_off)
                emit_mov_eax_ebp_disp(g, s->type->vla_size_off);
            else
                emit_xor_eax_eax(g);
            emit_add_eax_imm(g, 15u);
            emit8(g, 0x25);
            emit32(g, 0xFFFFFFF0u);     /* and eax, -16 */
            emit_sub_esp_eax(g);
            emit_store_esp_ebp(g, s->offset);
            if (n->vla_zero_init) {
                /* C23 `int v[n] = {};`: zero-fill the whole allocated
                 * object after the base pointer has been cached. */
                emit_push_edi(g);
                emit_mov_eax_ebp_disp(g, s->offset);
                emit_mov_edi_eax(g);
                if (s->type->vla_size_off)
                    emit_mov_ecx_ebp_disp(g, s->type->vla_size_off);
                else
                    emit_mov_ecx_imm(g, 0);
                emit_xor_eax_eax(g);
                emit8(g, 0xFC);         /* cld */
                emit_rep_stosb(g);
                emit_pop_edi(g);
            }
        }
        return;
    }

    case ND_ASM:
        cg_gen_asm(g, n);
        return;

    case ND_EXPR_STMT:
        if (n->lhs)
            cg_gen_discard(g, n->lhs);
        return;

    case ND_INIT:
        cg_gen_local_init(g, n);
        return;

    case ND_IF: {
        int else_lab = cg_new_label(g);
        int end_lab = cg_new_label(g);
        cg_gen_cond_branch(g, n->cond, else_lab, 0);
        cg_gen_stmt(g, n->then);
        if (n->els) {
            emit_jmp_label(g, end_lab);
            cg_place_label(g, else_lab);
            cg_gen_stmt(g, n->els);
            cg_place_label(g, end_lab);
        } else {
            cg_place_label(g, else_lab);
        }
        return;
    }

    case ND_WHILE: {
        int start_lab = cg_new_label(g);
        int end_lab = cg_new_label(g);
        CgBreak br;
        CgLoop lp;
        cg_place_label(g, start_lab);
        cg_gen_cond_branch(g, n->cond, end_lab, 0);
        br.label = end_lab;
        br.prev = g->fn->breaks;
        br.vla_mark = g->fn->vla_blocks;
        g->fn->breaks = &br;
        lp.cont_label = start_lab;
        lp.prev = g->fn->loops;
        lp.vla_mark = g->fn->vla_blocks;
        g->fn->loops = &lp;
        cg_gen_stmt(g, n->body);
        g->fn->breaks = br.prev;
        g->fn->loops = lp.prev;
        emit_jmp_label(g, start_lab);
        cg_place_label(g, end_lab);
        return;
    }

    case ND_DO: {
        int start_lab = cg_new_label(g);
        int cont_lab = cg_new_label(g);
        int end_lab = cg_new_label(g);
        CgBreak br;
        CgLoop lp;
        cg_place_label(g, start_lab);
        br.label = end_lab;
        br.prev = g->fn->breaks;
        br.vla_mark = g->fn->vla_blocks;
        g->fn->breaks = &br;
        lp.cont_label = cont_lab;
        lp.prev = g->fn->loops;
        lp.vla_mark = g->fn->vla_blocks;
        g->fn->loops = &lp;
        cg_gen_stmt(g, n->body);
        g->fn->breaks = br.prev;
        g->fn->loops = lp.prev;
        cg_place_label(g, cont_lab);
        cg_gen_cond_branch(g, n->cond, start_lab, 1);
        cg_place_label(g, end_lab);
        return;
    }

    case ND_FOR: {
        int start_lab = cg_new_label(g);
        int cont_lab = cg_new_label(g);
        int end_lab = cg_new_label(g);
        CgBreak br;
        CgLoop lp;
        if (n->init)
            cg_gen_stmt_list(g, n->init);
        cg_place_label(g, start_lab);
        if (n->cond)
            cg_gen_cond_branch(g, n->cond, end_lab, 0);
        br.label = end_lab;
        br.prev = g->fn->breaks;
        br.vla_mark = g->fn->vla_blocks;
        g->fn->breaks = &br;
        lp.cont_label = cont_lab;
        lp.prev = g->fn->loops;
        lp.vla_mark = g->fn->vla_blocks;
        g->fn->loops = &lp;
        cg_gen_stmt(g, n->body);
        g->fn->breaks = br.prev;
        g->fn->loops = lp.prev;
        cg_place_label(g, cont_lab);
        if (n->inc)
            cg_gen_discard(g, n->inc);
        emit_jmp_label(g, start_lab);
        cg_place_label(g, end_lab);
        return;
    }

    case ND_SWITCH:
        cg_gen_switch(g, n);
        return;

    case ND_CASE:
        cg_place_label(g, n->label_id);
        if (n->body)
            cg_gen_stmt(g, n->body);
        return;

    case ND_BREAK:
        if (g->fn->breaks) {
            /* `break` must also unwind dynamic VLA stack allocations. */
            cg_vla_unwind_to(g, g->fn->breaks->vla_mark);
            emit_jmp_label(g, g->fn->breaks->label);
        } else {
            cg_err(g, n, "internal error: break without target");
        }
        return;

    case ND_CONTINUE:
        if (g->fn->loops) {
            cg_vla_unwind_to(g, g->fn->loops->vla_mark);
            emit_jmp_label(g, g->fn->loops->cont_label);
        } else {
            cg_err(g, n, "internal error: continue without loop");
        }
        return;

    case ND_RETURN:
        if (n->lhs) {
            Type *rt = g->fn->sym && g->fn->sym->type
                           ? g->fn->sym->type->base : NULL;
            if (rt && cc_bitint_wide(rt)) {
                emit_mov_eax_arg0(g);
                emit_push_eax(g);
                cg_bi_eval_to_ptr(g, n->lhs, rt, 0);
                emit8(g, 0x83);
                emit8(g, 0xC4);
                emit8(g, 0x04);                 /* add esp, 4 */
                emit_mov_eax_arg0(g);
            } else if (rt && (rt->kind == TY_STRUCT || rt->kind == TY_UNION ||
                              cg_cx_type(rt))) {
                /* M7a/M15d: copy the aggregate or complex value into *sret
                 * ([ebp+8]) and hand the destination back in EAX. */
                if (cg_cx_type(rt)) {
                    emit_mov_eax_arg0(g);
                    emit_push_eax(g);
                    cg_cx_eval_to_ptr(g, n->lhs, rt, 0);
                    emit8(g, 0x83);
                    emit8(g, 0xC4);
                    emit8(g, 0x04);             /* add esp, 4 */
                } else {
                    cg_gen_expr(g, n->lhs);     /* source address in EAX */
                    emit_push_esi(g);
                    emit_push_edi(g);
                    emit_mov_esi_eax(g);
                    emit8(g, 0x8B);
                    emit8(g, 0x7D);
                    emit8(g, 0x08);             /* mov edi, [ebp+8] */
                    emit_mov_ecx_imm(g, (unsigned int)rt->size);
                    emit_rep_movsb(g);
                    emit_pop_edi(g);
                    emit_pop_esi(g);
                }
                emit_mov_eax_arg0(g);
            } else {
                if (n->lhs && n->lhs->type && cc_bitint_wide(n->lhs->type) &&
                    rt && rt->kind != TY_VOID) {
                    cg_bi_to_scalar(g, n->lhs, rt);
                } else if (n->lhs && n->lhs->type &&
                           cg_cx_type(n->lhs->type) &&
                           rt && rt->kind != TY_VOID) {
                    cg_cx_to_scalar(g, n->lhs, rt);
                } else {
                    cg_gen_expr(g, n->lhs);
                    if (rt && rt->kind != TY_VOID)
                        cg_convert_to(g, rt, n->lhs ? n->lhs->type : NULL);
                    else
                        cg_fp_discard(g, n->lhs->type);
                }
            }
        }
        emit8(g, 0xC9);             /* leave */
        emit8(g, 0xC3);             /* ret */
        return;

    case ND_GOTO: {
        int cur_depth = cg_vla_depth(g);
        int target_depth = g->fn->names
                               ? cg_name_depth(g->fn->names, n->label_id) : 0;
        if (cur_depth > target_depth) {
            CgVlaBlock *mark = g->fn->vla_blocks;
            int k = cur_depth - target_depth;
            while (k-- > 0 && mark)
                mark = mark->next;
            cg_vla_unwind_to(g, mark);
        }
        emit_jmp_label(g, n->label_id);
        return;
    }

    case ND_LABEL:
        cg_place_label(g, n->label_id);
        if (n->body)
            cg_gen_stmt(g, n->body);
        return;

    default:
        cg_err(g, n, "unsupported statement node");
        return;
    }
}

static void cg_gen_stmt_list(CgGen *g, Node *n)
{
    for (; n; n = n->next)
        cg_gen_stmt(g, n);
}

/* ------------------------------------------------------------------ */
/* Constant address evaluation for static initializers                 */
/* ------------------------------------------------------------------ */

static int cg_addr_of_lvalue(CgGen *g, Node *n, CgAddr *out);
static int cg_addr_const(CgGen *g, Node *n, CgAddr *out);

static int cg_eval_int_const(CgGen *g, Node *n, int64_t *v)
{
    int uns = 0;
    return n && cc_eval_const(g->cc, n, v, &uns) ? 1 : 0;
}

static int cg_addr_const(CgGen *g, Node *n, CgAddr *out)
{
    if (!n)
        return 0;
    out->kind = -1;
    out->sym = NULL;
    out->ro_off = 0;
    out->abs_addr = 0;
    out->addend = 0;

    switch (n->kind) {
    case ND_VAR:
        if (n->sym && (n->sym->kind == SYM_FUNC ||
                       (n->type && n->type->kind == TY_ARRAY)))
            return cg_addr_of_lvalue(g, n, out);
        return 0;

    case ND_STR:
        if (!n->strlit)
            return 0;
        out->kind = CG_TGT_RODATA;
        out->ro_off = cg_str_offset(g, n->strlit->label_id);
        return out->ro_off >= 0;

    case ND_CAST: {
        CgAddr inner;
        int64_t v;

        if (cg_addr_const(g, n->lhs, &inner)) {
            *out = inner;
            return 1;
        }
        /* An integer constant cast to a pointer is an address constant.
         * SQLite's portable `SQLITE_INT_TO_PTR(X)` uses exactly
         * `((void*)&((char*)0)[X])`, whose base is `(char*)0`. */
        if (n->cast_ty &&
            (n->cast_ty->kind == TY_PTR || n->cast_ty->kind == TY_NULLPTR ||
             cc_is_integer(n->cast_ty)) &&
            cg_eval_int_const(g, n->lhs, &v)) {
            out->kind = CG_TGT_ABS;
            out->abs_addr = (unsigned int)(uint32_t)v;
            return 1;
        }
        return 0;
    }

    case ND_COMPOUND:
        return cg_addr_of_lvalue(g, n, out);

    case ND_UN:
        if (n->op == OP_ADDR)
            return cg_addr_of_lvalue(g, n->lhs, out);
        /* `(*p)[i]` / `(*fp)(...)`: dereferencing a pointer to an array or
         * function yields an lvalue whose address is an address constant. */
        if (n->op == OP_DEREF && n->type &&
            (n->type->kind == TY_ARRAY || n->type->kind == TY_FUNC))
            return cg_addr_of_lvalue(g, n, out);
        return 0;

    case ND_INDEX:
        /* `&arr[i][j]` / `&g_715[0][7][6]`: a subobject index whose result
         * type is still an array (or a function) is an address constant. */
        if (n->type && (n->type->kind == TY_ARRAY ||
                        n->type->kind == TY_FUNC))
            return cg_addr_of_lvalue(g, n, out);
        return 0;

    case ND_BIN: {
        CgAddr a;
        int64_t v;
        if (n->op != OP_ADD && n->op != OP_SUB)
            return 0;
        if (cg_addr_const(g, n->lhs, &a)) {
            if (!cg_eval_int_const(g, n->rhs, &v))
                return 0;
            *out = a;
            /* ISO C 6.5.6: `p - n` moves backwards by n elements. */
            if (n->op == OP_SUB)
                out->addend -= (int)v * (n->scale > 0 ? n->scale : 1);
            else
                out->addend += (int)v * (n->scale > 0 ? n->scale : 1);
            return 1;
        }
        if (n->op == OP_ADD && cg_addr_const(g, n->rhs, &a)) {
            if (!cg_eval_int_const(g, n->lhs, &v))
                return 0;
            *out = a;
            out->addend += (int)v * (n->scale > 0 ? n->scale : 1);
            return 1;
        }
        return 0;
    }

    case ND_MEMBER:
        if (n->type && (n->type->kind == TY_ARRAY ||
                        n->type->kind == TY_FUNC))
            return cg_addr_of_lvalue(g, n, out);
        return 0;

    default:
        return 0;
    }
}

static int cg_addr_of_lvalue(CgGen *g, Node *n, CgAddr *out)
{
    if (!n)
        return 0;
    out->kind = -1;
    out->sym = NULL;
    out->ro_off = 0;
    out->abs_addr = 0;
    out->addend = 0;

    switch (n->kind) {
    case ND_COMPOUND:
        if (!n->sym || !n->sym->is_defined || n->sym->is_local)
            return 0;
        out->kind = CG_TGT_SYM;
        out->sym = n->sym;
        return 1;

    case ND_VAR:
        if (!n->sym)
            return 0;
        if (n->sym->is_rt && !g->out->obj_mode) {
            out->kind = CG_TGT_ABS;
            out->abs_addr = n->sym->rt_addr;
        } else {
            if (!n->sym->is_defined && !n->sym->is_rt && !g->out->obj_mode)
                return 0;
            out->kind = CG_TGT_SYM;
            out->sym = n->sym;
        }
        return 1;

    case ND_STR:
        if (!n->strlit)
            return 0;
        out->kind = CG_TGT_RODATA;
        out->ro_off = cg_str_offset(g, n->strlit->label_id);
        return out->ro_off >= 0;

    case ND_MEMBER: {
        CgAddr base;
        if (type_is_pointerish(n->lhs ? n->lhs->type : NULL)) {
            if (!cg_addr_const(g, n->lhs, &base))
                return 0;
        } else {
            if (!cg_addr_of_lvalue(g, n->lhs, &base))
                return 0;
        }
        *out = base;
        out->addend += n->member ? n->member->offset : 0;
        return 1;
    }

    case ND_INDEX: {
        CgAddr base;
        int64_t v;
        if (!cg_addr_const(g, n->lhs, &base))
            return 0;
        if (!cg_eval_int_const(g, n->rhs, &v))
            return 0;
        *out = base;
        out->addend += (int)v * (n->scale > 0 ? n->scale : 1);
        return 1;
    }

    case ND_UN:
        if (n->op == OP_DEREF)
            return cg_addr_const(g, n->lhs, out);
        return 0;

    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Global/static storage layout and initializers                        */
/* ------------------------------------------------------------------ */

static void cg_put_zero(Buf *b, int n)
{
    while (n-- > 0)
        buf_putc(b, 0);
}

/* M13c: mix a Sym pointer into a bucket index.  The index never influences
 * emitted bytes; it only makes symbol/relocation resolution O(1). */
static unsigned int cg_sym_hash(const Sym *s)
{
    unsigned int v = (unsigned int)(size_t)s;
    v ^= v >> 16;
    v *= 0x7feb352du;
    v ^= v >> 15;
    v *= 0x846ca68bu;
    v ^= v >> 16;
    return v;
}

/* M13c: keep `cg_find_sym` O(1).  `loc` has already been pushed onto
 * out->syms, so a rebuild simply rehashes the whole list. */
static void cg_sym_index_insert(CgOutput *out, CgSymLoc *loc)
{
    unsigned int mask;
    unsigned int h;
    CgSymLoc *it;

    if (!out->sym_slots || (out->sym_count + 1) * 2 > out->sym_cap) {
        int cap = out->sym_cap ? out->sym_cap * 2 : 64;
        CgSymLoc **slots = (CgSymLoc **)calloc((size_t)cap,
                                               sizeof(CgSymLoc *));
        int count = 0;
        if (!slots) {
            /* No index memory: lookups fall back to the plain list walk. */
            free(out->sym_slots);
            out->sym_slots = NULL;
            out->sym_cap = 0;
            out->sym_count = 0;
            return;
        }
        mask = (unsigned int)(cap - 1);
        for (it = out->syms; it; it = it->next) {
            h = cg_sym_hash(it->sym) & mask;
            while (slots[h])
                h = (h + 1) & mask;
            slots[h] = it;
            count++;
        }
        free(out->sym_slots);
        out->sym_slots = slots;
        out->sym_cap = cap;
        out->sym_count = count;
        return;
    }
    mask = (unsigned int)(out->sym_cap - 1);
    h = cg_sym_hash(loc->sym) & mask;
    while (out->sym_slots[h])
        h = (h + 1) & mask;
    out->sym_slots[h] = loc;
    out->sym_count++;
}

static CgSymLoc *cg_add_sym_loc(CgGen *g, Sym *s, int sec, int off)
{
    CgSymLoc *loc = (CgSymLoc *)malloc(sizeof(CgSymLoc));
    if (!loc) {
        g->failed = 1;
        return NULL;
    }
    loc->sym = s;
    loc->sec = sec;
    loc->off = off;
    loc->size = 0;
    loc->next = g->out->syms;
    g->out->syms = loc;
    cg_sym_index_insert(g->out, loc);
    return loc;
}

/* M19a: register (or update) a symbol definition from top-level assembly. */
CgSymLoc *cg_define_sym(CgGen *g, Sym *sym, int sec, int off, int size)
{
    CgSymLoc *loc;

    if (!g || !g->out || !sym)
        return NULL;
    loc = cg_find_sym(g->out, sym);
    if (!loc)
        loc = cg_add_sym_loc(g, sym, sec, off);
    if (!loc)
        return NULL;
    loc->sec = sec;
    loc->off = off;
    if (size > 0)
        loc->size = size;
    return loc;
}

static CgSymLoc *cg_lookup_sym(CgGen *g, Sym *s)
{
    if (!g || !g->out)
        return NULL;
    return cg_find_sym(g->out, s);
}

static int cg_str_is_zero(StrLit *s)
{
    int i;
    if (!s || !s->data)
        return 1;
    for (i = 0; i < s->len; i++) {
        if (s->data[i] != 0)
            return 0;
    }
    return 1;
}

static int cg_init_is_zero(CgGen *g, InitItem *it, Type *t)
{
    if (!it)
        return 1;
    if (it->kind == INIT_EXPR) {
        int64_t v = 0;
        int uns = 0;
        if (t && cc_bitint_wide(t)) {
            uint32_t w[CC_BITINT_MAXWORDS];
            int wuns = 0;
            int i;
            if (it->expr &&
                cc_eval_const_wide(g->cc, it->expr, w, &wuns)) {
                for (i = 0; i < CC_BITINT_MAXWORDS; i++) {
                    if (w[i])
                        return 0;
                }
                return 1;
            }
            return 0;
        }
        if (t && cg_cx_type(t)) {
            double cre = 0.0;
            double cim = 0.0;
            if (it->expr && cc_eval_const_complex(g->cc, it->expr, &cre, &cim))
                return cre == 0.0 && cim == 0.0;
            return 0;
        }
        if (t && cg_fp_type(t)) {
            double dv = 0.0;
            if (it->expr && cc_eval_const_fp(g->cc, it->expr, &dv))
                return dv == 0.0;
            return 0;
        }
        if (it->expr && cc_eval_const(g->cc, it->expr, &v, &uns))
            return v == 0;
        return 0;
    }
    if (it->kind == INIT_STR)
        return cg_str_is_zero(it->str);
    if (it->kind == INIT_LIST) {
        InitItem *c;
        for (c = it->children; c; c = c->next) {
            Type *ct = child_type(t, c->index);
            if (ct && !cg_init_is_zero(g, c, ct))
                return 0;
        }
        return 1;
    }
    return 0;
}

static void cg_layout_storage(CgGen *g, Sym *s, int *bss_off)
{
    int size;
    int align;
    int has_data;
    int initialized;
    CgSymLoc *existing;

    if (!s || s->kind != SYM_VAR)
        return;
    existing = cg_lookup_sym(g, s);
    if (existing)
        return;
    if (!s->is_defined)
        return;
    size = s->type ? s->type->size : 0;
    align = cc_type_align(s->type);
    if (s->explicit_align > align)
        align = s->explicit_align;
    if (align > 4096)
        align = 4096;
    /* GNU C (and C23 6.7.2.1p8 for unnamed empty aggregates) accepts a
     * complete zero-sized struct/union object.  Only genuinely incomplete
     * types are rejected here. */
    if (!s->type || !s->type->is_complete || size < 0) {
        cg_err(g, NULL, "symbol '%s' has incomplete type",
               s->name ? s->name : "?");
        return;
    }
    initialized = (s->has_init || s->init || s->str_init ||
                   s->is_constexpr) ? 1 : 0;
    has_data = initialized;
    if (initialized) {
        if (s->is_constexpr) {
            /* C23 constexpr objects always materialize their constant bytes
             * in .data (M10b). */
            has_data = 1;
        } else if (s->str_init) {
            if (cg_str_is_zero(s->str_init))
                has_data = 0;
        } else if (!s->init || cg_init_is_zero(g, s->init, s->type)) {
            has_data = 0;
        }
    }
    if (has_data) {
        int off = cc_align_up(g->out->data.len, align);
        CgSymLoc *loc;
        if (align > g->out->data_align)
            g->out->data_align = align;
        cg_put_zero(&g->out->data, off - g->out->data.len);
        loc = cg_add_sym_loc(g, s, CG_SEC_DATA, off);
        if (loc)
            loc->size = size;
        cg_put_zero(&g->out->data, size);
    } else {
        int off = cc_align_up(*bss_off, align);
        CgSymLoc *loc;
        if (align > g->out->bss_align)
            g->out->bss_align = align;
        loc = cg_add_sym_loc(g, s, CG_SEC_BSS, off);
        if (loc)
            loc->size = size;
        *bss_off = off + size;
    }
}

static void cg_write_number(Buf *b, int off, Type *t, int64_t value)
{
    uint64_t v = (uint64_t)value;
    int size = t ? t->size : 4;
    int i;

    if (!b || !b->data || off < 0)
        return;
    if (size < 1)
        size = 4;
    for (i = 0; i < size && off + i < b->len; i++)
        b->data[off + i] = (char)((v >> (8 * i)) & 0xFFu);
}

static void cg_data_fix(CgGen *g, int off, CgAddr *a)
{
    if (a->kind == CG_TGT_SYM)
        cg_add_fix(g, CG_SEC_DATA, off, CG_FIX_ABS32, CG_TGT_SYM,
                   0, 0, a->sym, a->addend);
    else if (a->kind == CG_TGT_RODATA)
        cg_add_fix(g, CG_SEC_DATA, off, CG_FIX_ABS32, CG_TGT_RODATA,
                   a->ro_off, 0, NULL, a->addend);
    else if (a->kind == CG_TGT_ABS)
        cg_add_fix(g, CG_SEC_DATA, off, CG_FIX_ABS32, CG_TGT_ABS,
                   0, a->abs_addr, NULL, a->addend);
}

static void cg_write_fp(Buf *b, int off, Type *t, double v)
{
    unsigned char tmp[8];
    int size = (t && t->kind == TY_FLOAT) ? 4 : 8;
    int i;

    if (size == 4) {
        union {
            float f;
            unsigned int u;
        } c;
        c.f = (float)v;
        for (i = 0; i < 4; i++)
            tmp[i] = (unsigned char)((c.u >> (8 * i)) & 0xFFu);
    } else {
        union {
            double d;
            uint64_t u;
        } c;
        c.d = v;
        for (i = 0; i < 8; i++)
            tmp[i] = (unsigned char)((c.u >> (8 * i)) & 0xFFu);
    }
    if (!b || !b->data || off < 0)
        return;
    for (i = 0; i < size && off + i < b->len; i++)
        b->data[off + i] = (char)tmp[i];
}

static int64_t cg_bi_conv_const(int64_t v, Type *t, int *uns)
{
    int w;

    if (!t || t->kind != TY_BITINT) {
        *uns = t ? (t->is_unsigned ? 1 : 0) : 0;
        return v;
    }
    *uns = t->is_unsigned ? 1 : 0;
    w = t->bitint_width;
    if (w <= 0 || w >= 64)
        return v;
    {
        uint64_t mask = ((uint64_t)1 << w) - 1;
        v = (int64_t)((uint64_t)v & mask);
        if (!t->is_unsigned && w > 1 &&
            (v & ((int64_t)1 << (w - 1))))
            v |= (int64_t)~mask;
    }
    return v;
}

/* Sign-extend a wide constant word image from `sbits` bits to `dbits`. */
static void cg_bi_extend_words(uint32_t *w, int sbits, int suns, int dbits)
{
    int sw;
    int sbit;
    uint32_t keep;
    uint32_t fill;
    int i;

    if (sbits <= 0 || sbits >= dbits || sbits >= 256)
        return;
    if (suns)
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

static void cg_bi_src_width(Type *t, int *bits, int *uns)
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

static void cg_write_scalar_init(CgGen *g, int off, Type *t, Node *expr)
{
    int64_t v = 0;
    int uns = 0;
    CgAddr a;

    if (t && t->kind == TY_BITINT) {
        if (t->bitint_width > 64) {
            uint32_t w[CC_BITINT_MAXWORDS];
            int wuns = 0;
            int sbits = 0;
            int suns = 0;
            int nw;
            int i;
            if (!expr || !cc_eval_const_wide(g->cc, expr, w, &wuns)) {
                cg_err(g, expr, "initializer is not a constant _BitInt "
                                "expression");
                return;
            }
            cg_bi_src_width(expr->type, &sbits, &suns);
            cg_bi_extend_words(w, sbits, suns, t->bitint_width);
            nw = (t->bitint_width + 31) / 32;
            if (nw > CC_BITINT_MAXWORDS)
                nw = CC_BITINT_MAXWORDS;
            if ((t->bitint_width & 31) != 0) {
                int tb = t->bitint_width & 31;
                if (!t->is_unsigned &&
                    (w[nw - 1] & ((uint32_t)1 << (tb - 1))))
                    w[nw - 1] |= ~(((uint32_t)1 << tb) - 1u);
                else
                    w[nw - 1] &= ((uint32_t)1 << tb) - 1u;
            }
            for (i = 0; i < nw; i++)
                cg_write_number(&g->out->data, off + i * 4,
                                g->cc->ty_uint, (int64_t)w[i]);
            return;
        }
        if (expr && cc_eval_const(g->cc, expr, &v, &uns)) {
            v = cg_bi_conv_const(v, t, &uns);
            cg_write_number(&g->out->data, off, t, v);
            return;
        }
        cg_err(g, expr, "initializer is not a constant expression");
        return;
    }
    if (t && cg_cx_type(t)) {
        double cre = 0.0;
        double cim = 0.0;
        int elem = (t->kind == TY_CFLOAT) ? 4 : 8;
        if (expr && cc_eval_const_complex(g->cc, expr, &cre, &cim)) {
            cg_write_fp(&g->out->data, off,
                        elem == 4 ? g->cc->ty_float : g->cc->ty_double, cre);
            cg_write_fp(&g->out->data, off + elem,
                        elem == 4 ? g->cc->ty_float : g->cc->ty_double, cim);
            return;
        }
        cg_err(g, expr, "initializer is not a constant complex expression");
        return;
    }
    if (t && cg_fp_type(t)) {
        double dv = 0.0;
        if (expr && cc_eval_const_fp(g->cc, expr, &dv)) {
            cg_write_fp(&g->out->data, off, t, dv);
            return;
        }
        cg_err(g, expr, "initializer is not a constant floating-point "
                        "expression");
        return;
    }
    if (!t || !(cc_is_integer(t) || t->kind == TY_PTR ||
                t->kind == TY_NULLPTR)) {
        cg_err(g, expr, "invalid initializer for non-scalar object");
        return;
    }
    if (expr && cc_eval_const(g->cc, expr, &v, &uns)) {
        if (t->kind == TY_BOOL ||
            (t->kind == TY_ENUM && t->enum_under &&
             t->enum_under->kind == TY_BOOL))
            v = (v != 0) ? 1 : 0;
        cg_write_number(&g->out->data, off, t, v);
        return;
    }
    if (expr && cg_addr_const(g, expr, &a)) {
        cg_data_fix(g, off, &a);
        return;
    }
    cg_err(g, expr, "initializer is not a constant expression");
}

static void cg_write_bf_init(CgGen *g, int off, InitItem *it)
{
    Member *m = it->bf_member;
    int64_t v = 0;
    int uns = 0;
    uint64_t uv;
    uint64_t mask;
    uint64_t shifted;
    uint64_t cur = 0;
    int ub;
    int width;
    int i;

    if (!it->expr || !cc_eval_const(g->cc, it->expr, &v, &uns)) {
        cg_err(g, it->expr, "initializer is not a constant expression");
        return;
    }
    if (!m)
        return;
    ub = cg_bf_unit_size(m);
    width = m->bit_width;
    uv = (uint64_t)v;
    if (m->type && m->type->kind == TY_BOOL)
        uv = (uv != 0) ? 1u : 0u;
    mask = (width >= 64) ? ~(uint64_t)0 : (((uint64_t)1 << width) - 1);
    shifted = (uv & mask) << m->bit_offset;

    for (i = 0; i < ub && off + i < g->out->data.len; i++)
        cur |= ((uint64_t)(unsigned char)g->out->data.data[off + i])
               << (8 * i);
    cur &= ~(mask << m->bit_offset);
    cur |= shifted;
    for (i = 0; i < ub && off + i < g->out->data.len; i++)
        g->out->data.data[off + i] = (char)((cur >> (8 * i)) & 0xFFu);
}

static void cg_walk_data_init(CgGen *g, CgSymLoc *loc, InitItem *it, Type *t)
{
    if (!it || !loc)
        return;
    if (it->kind == INIT_LIST) {
        InitItem *c;
        for (c = it->children; c; c = c->next) {
            Type *ct = child_type(t, c->index);
            if (ct)
                cg_walk_data_init(g, loc, c, ct);
        }
        return;
    }
    if (it->kind == INIT_STR) {
        int n = it->str ? it->str->len : 0;
        int total = t && t->size > 0 ? t->size : n;
        int dst = loc->off + it->offset;
        int i;
        if (n > total)
            n = total;
        for (i = 0; i < n && dst + i < g->out->data.len; i++)
            g->out->data.data[dst + i] = it->str->data[i];
        return;
    }
    if (it->kind == INIT_EXPR) {
        if (it->bf_member) {
            cg_write_bf_init(g, loc->off + it->offset, it);
            return;
        }
        cg_write_scalar_init(g, loc->off + it->offset, t, it->expr);
        return;
    }
}

static void cg_copy_ce_data(CgGen *g, CgSymLoc *loc, Sym *s)
{
    int n;
    int i;

    if (!g || !loc || !s || !s->ce_data)
        return;
    n = s->ce_size;
    if (s->type && n > s->type->size)
        n = s->type->size;
    for (i = 0; i < n && loc->off + i < g->out->data.len; i++)
        g->out->data.data[loc->off + i] = (char)s->ce_data[i];
}

static void cg_emit_global_inits(CgGen *g)
{
    Sym *s;

    for (s = g->cc->globals; s; s = s->next_global) {
        if (s->kind == SYM_FUNC && s->is_defined && s->body && !s->is_rt) {
            Sym *l;
            for (l = s->locals; l; l = l->next_local) {
                if (l->kind == SYM_VAR && l->is_static)
                    cg_layout_storage(g, l, &g->out->bss_size);
            }
            continue;
        }
        if (s->kind == SYM_VAR)
            cg_layout_storage(g, s, &g->out->bss_size);
    }

    for (s = g->cc->globals; s; s = s->next_global) {
        CgSymLoc *loc;
        if (s->kind == SYM_FUNC && s->is_defined && s->body && !s->is_rt) {
            Sym *l;
            for (l = s->locals; l; l = l->next_local) {
                if (l->kind != SYM_VAR || !l->is_static)
                    continue;
                loc = cg_lookup_sym(g, l);
                if (!loc || loc->sec != CG_SEC_DATA)
                    continue;
                if (l->is_constexpr) {
                    cg_copy_ce_data(g, loc, l);
                } else if (l->str_init) {
                    int n = l->str_init->len;
                    int total = l->type ? l->type->size : n;
                    int i;
                    if (n > total)
                        n = total;
                    for (i = 0;
                         i < n && loc->off + i < g->out->data.len; i++)
                        g->out->data.data[loc->off + i] =
                            l->str_init->data[i];
                } else if (l->init) {
                    cg_walk_data_init(g, loc, l->init, l->type);
                }
            }
            continue;
        }
        if (s->kind != SYM_VAR || !s->is_defined)
            continue;
        loc = cg_lookup_sym(g, s);
        if (!loc || loc->sec != CG_SEC_DATA)
            continue;
        if (s->is_constexpr) {
            cg_copy_ce_data(g, loc, s);
        } else if (s->str_init) {
            int n = s->str_init->len;
            int total = s->type ? s->type->size : n;
            int i;
            if (n > total)
                n = total;
            for (i = 0; i < n && loc->off + i < g->out->data.len; i++)
                g->out->data.data[loc->off + i] = s->str_init->data[i];
        } else if (s->init) {
            cg_walk_data_init(g, loc, s->init, s->type);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Function generation                                                 */
/* ------------------------------------------------------------------ */

static void cg_gen_function(CgGen *g, Sym *fn)
{
    CgFunc f;
    CgName *names = NULL;
    CgSymLoc *floc;
    int next_name_label;
    int start;
    int frame;

    if (!fn || !fn->body || !fn->type)
        return;

    start = g->out->text.len;
    floc = cg_add_sym_loc(g, fn, CG_SEC_TEXT, start);

    f.g = g;
    f.sym = fn;
    f.breaks = NULL;
    f.loops = NULL;
    f.vla_blocks = NULL;
    f.names = NULL;
    g->fn = &f;

    next_name_label = g->next_label;
    cg_assign_labels_node(&names, fn->body, &next_name_label, 0);
    g->next_label = next_name_label;
    f.names = names;

    emit8(g, 0x55);                 /* push ebp */
    emit8(g, 0x89);
    emit8(g, 0xE5);                 /* mov ebp, esp */
    frame = fn->frame_size;
    if (frame > 0)
        emit_sub_esp_imm(g, frame);

    /* C11 over-aligned automatic objects (M8b): EBP is only guaranteed to be
     * 4-byte aligned, so round each raw buffer address up to its effective
     * alignment and cache it in the variable's frame slot. */
    {
        Sym *ls;
        for (ls = fn->locals; ls; ls = ls->next_local) {
            int al;
            if (ls->kind != SYM_VAR || !ls->is_local || ls->is_static ||
                ls->is_param || !ls->is_overaligned)
                continue;
            al = cc_type_align(ls->type);
            if (ls->explicit_align > al)
                al = ls->explicit_align;
            if (al <= 4 || (al & (al - 1)) != 0)
                continue;
            emit_lea_eax_ebp(g, ls->raw_offset);
            emit_add_eax_imm(g, (unsigned int)(al - 1));
            emit8(g, 0x25);             /* and eax, imm32 */
            emit32(g, ~(unsigned int)(al - 1));
            emit_mov_ebp_disp_eax(g, ls->offset);
        }
    }

    /* C99 VLA parameters: evaluate the pointed-to dimensions once. */
    {
        Sym *ps;
        for (ps = fn->params; ps; ps = ps->next_param) {
            if (ps->type && ps->type->kind == TY_PTR && ps->type->base &&
                ps->type->base->is_vla)
                cg_gen_vla_dims(g, ps->type);
        }
    }

    cg_gen_stmt(g, fn->body);

    emit_xor_eax_eax(g);            /* default return for main/fallthrough */
    if (fn->type && fn->type->base && cg_i64_type(fn->type->base)) {
        emit8(g, 0x31);
        emit8(g, 0xD2);             /* xor edx, edx */
    }
    if (fn->type && fn->type->base && cg_fp_type(fn->type->base))
        emit8(g, 0xD9), emit8(g, 0xEE);     /* fldz */
    if (fn->type && fn->type->base &&
        (fn->type->base->kind == TY_STRUCT ||
         fn->type->base->kind == TY_UNION ||
         cc_bitint_wide(fn->type->base) ||
         cg_cx_type(fn->type->base))) {
        emit8(g, 0x8B);             /* fallthrough: still return the slot */
        emit8(g, 0x45);
        emit8(g, 0x08);             /* mov eax, [ebp+8] */
    }
    emit8(g, 0xC9);                 /* leave */
    emit8(g, 0xC3);                 /* ret */

    if (floc)
        floc->size = g->out->text.len - start;
    g->fn = NULL;
    cg_free_names(names);
}

/* ------------------------------------------------------------------ */
/* Public entry points                                                 */
/* ------------------------------------------------------------------ */

void cg_output_init(CgOutput *out, CcState *cc)
{
    memset(out, 0, sizeof(*out));
    out->cc = cc;
    buf_init(&out->text);
    buf_init(&out->rodata);
    buf_init(&out->data);
}

void cg_output_free(CgOutput *out)
{
    CgFixup *f;
    CgSymLoc *l;

    if (!out)
        return;
    buf_free(&out->text);
    buf_free(&out->rodata);
    buf_free(&out->data);
    free(out->sym_slots);
    out->sym_slots = NULL;
    f = out->fixups;
    while (f) {
        CgFixup *next = f->next;
        free(f);
        f = next;
    }
    l = out->syms;
    while (l) {
        CgSymLoc *next = l->next;
        free(l);
        l = next;
    }
    memset(out, 0, sizeof(*out));
}

CgSymLoc *cg_find_sym(CgOutput *out, Sym *sym)
{
    CgSymLoc *loc;

    if (!out || !sym)
        return NULL;
    if (out->sym_slots && out->sym_cap > 0) {
        unsigned int mask = (unsigned int)(out->sym_cap - 1);
        unsigned int h = cg_sym_hash(sym) & mask;
        while ((loc = out->sym_slots[h]) != NULL) {
            if (loc->sym == sym)
                return loc;
            h = (h + 1) & mask;
        }
        return NULL;
    }
    for (loc = out->syms; loc; loc = loc->next) {
        if (loc->sym == sym)
            return loc;
    }
    return NULL;
}

static void cg_build_string_pool(CgGen *g)
{
    StrLit *s;
    for (s = g->cc->strlits; s; s = s->next) {
        CgStr *e = (CgStr *)malloc(sizeof(CgStr));
        if (!e) {
            g->failed = 1;
            return;
        }
        e->id = s->label_id;
        /* M8c: keep char16_t literals 2-byte aligned and char32_t/wchar_t
         * literals 4-byte aligned inside .rodata. */
        if (s->elem_size > 1) {
            int align = s->elem_size;
            while (g->out->rodata.len % align != 0)
                buf_putc(&g->out->rodata, 0);
        }
        e->off = g->out->rodata.len;
        e->next = g->strs;
        g->strs = e;
        if (s->data && s->len > 0)
            buf_put(&g->out->rodata, s->data, s->len);
    }
}

int cg_generate(CcState *cc, CgOutput *out)
{
    CgGen g;
    Sym *s;
    int before;

    if (!cc || !out)
        return -1;

    before = cc->error_count;
    memset(&g, 0, sizeof(g));
    g.cc = cc;
    g.out = out;

    cg_build_string_pool(&g);
    if (!g.failed)
        cg_emit_global_inits(&g);
    if (!g.failed)
        cg_gen_top_asms(&g);

    for (s = cc->globals; s && !g.failed; s = s->next_global) {
        if (s->kind == SYM_FUNC && s->is_defined && s->body && !s->is_rt)
            cg_gen_function(&g, s);
    }

    cg_patch_labels(&g);

    out->bss_size = cc_align_up(out->bss_size, 16);
    out->failed = g.failed;

    if (g.lab_pos)
        free(g.lab_pos);
    while (g.labfix) {
        CgLabelFix *next = g.labfix->next;
        free(g.labfix);
        g.labfix = next;
    }
    while (g.strs) {
        CgStr *next = g.strs->next;
        free(g.strs);
        g.strs = next;
    }
    cg_fp_cleanup(&g);

    return (g.failed || cc->error_count > before) ? -1 : 0;
}
