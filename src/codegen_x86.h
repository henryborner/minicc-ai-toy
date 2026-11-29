/* MiniCC direct i386 code generator - Milestone M4.
 *
 * 100% original MIT code.  This header is the small interface shared by
 * codegen_x86.c, emit_ump1.c and main.c.  It is freestanding-safe.
 */
#ifndef MINICC_CODEGEN_X86_H
#define MINICC_CODEGEN_X86_H

#include "minicc.h"

/* Output sections produced by the code generator. */
enum {
    CG_SEC_TEXT = 0,
    CG_SEC_RODATA = 1,
    CG_SEC_DATA = 2,
    CG_SEC_BSS = 3
};

enum {
    CG_FIX_REL32 = 0,
    CG_FIX_ABS32 = 1
};

enum {
    CG_TGT_ABS = 0,
    CG_TGT_SYM = 1,
    CG_TGT_RODATA = 2,
    CG_TGT_TEXT = 3,      /* section-relative .text target offset (M17a) */
    CG_TGT_DATA = 4,      /* section-relative .data target offset (M19a) */
    CG_TGT_BSS = 5        /* section-relative .bss target offset (M19a) */
};

typedef struct CgFixup {
    int patch_sec;      /* CG_SEC_TEXT or CG_SEC_DATA */
    int patch_off;      /* offset inside the patched section */
    int kind;           /* CG_FIX_REL32 or CG_FIX_ABS32 */
    int target_kind;    /* CG_TGT_ABS / CG_TGT_SYM / CG_TGT_RODATA */
    int target_off;     /* CG_TGT_RODATA byte offset */
    unsigned int abs_addr; /* CG_TGT_ABS virtual address */
    Sym *sym;           /* CG_TGT_SYM target */
    int addend;         /* added to the resolved target address */
    struct CgFixup *next;
} CgFixup;

typedef struct CgSymLoc {
    Sym *sym;
    int sec;            /* CG_SEC_TEXT / CG_SEC_DATA / CG_SEC_BSS */
    int off;
    int size;           /* object/function byte size (M17a ELF .symtab) */
    struct CgSymLoc *next;
} CgSymLoc;

typedef struct CgOutput {
    CcState *cc;
    Buf text;
    Buf rodata;
    Buf data;
    int bss_size;
    int data_align;     /* maximum global/static .data object alignment (M8b) */
    int bss_align;      /* maximum global/static .bss object alignment (M17a) */
    unsigned int image_size;
    unsigned obj_mode : 1;  /* M17a: emit an ELF32 ET_REL object, not UMP1 */
    unsigned mex_mode : 1;  /* Phase 2A: wrap the UMP1 payload in MEX1 */
    unsigned mex_gui : 1;   /* Phase 2A: MEX_FLAG_GUI instead of CLI */
    int opt_level;          /* M18: 0 = exact unoptimized output, 1 = -O1 */
    int asm_intel;          /* M19a: -masm=intel (1) / AT&T (0) */
    char mex_name[16];      /* Phase 2A: optional MEX1 app_name */
    CgFixup *fixups;
    CgSymLoc *syms;
    /* M13c: O(1) Sym -> CgSymLoc index (open addressing, power-of-two size).
     * Compiling MiniCC itself produces thousands of symbols and tens of
     * thousands of relocations, so a list walk per lookup was O(N^2). */
    CgSymLoc **sym_slots;
    int sym_cap;
    int sym_count;
    int failed;
} CgOutput;

void cg_output_init(CgOutput *out, CcState *cc);
void cg_output_free(CgOutput *out);
CgSymLoc *cg_find_sym(CgOutput *out, Sym *sym);

/* Generate .text/.rodata/.data/.bss for the whole translation unit.
 * Returns 0 on success, -1 if diagnostics were emitted. */
int cg_generate(CcState *cc, CgOutput *out);

/* Assemble the rt_blob, user sections and UMP1 header and write the file.
 * `allow_large` relaxes the 944 KiB Ring-3 UMP1 window limit for host-only
 * verification builds (e.g. the full 250k-line SQLite amalgamation); normal
 * MiniOS executables keep the strict limit. */
int cg_emit_ump1(CcState *cc, CgOutput *out, const char *path,
                 int allow_large);

/* M17a: emit a standard System V ELF32-i386 relocatable object (ET_REL).
 * Returns 0 on success, -1 if diagnostics were emitted. */
int cg_emit_elf32(CcState *cc, CgOutput *out, const char *path);

#endif /* MINICC_CODEGEN_X86_H */
