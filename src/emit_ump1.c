/* MiniCC UMP1 image emitter - Milestone M4.
 *
 * 100% original MIT code.  Concatenates the prebuilt runtime blob with the
 * user text/rodata/data sections, resolves every rel32/abs32 relocation and
 * patches the 24-byte UMP1 header plus the user_main_addr slot.
 */
#include "minicc.h"
#include "codegen_x86.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UMP1_BASE       0x00400000u
#define UMP1_MAX_TOTAL  0x000EC000u

static int align_up16(int v)
{
    return (v + 15) & ~15;
}

static void write_u32(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static void write_u16(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static unsigned int read_u32(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static unsigned int adler32_bytes(const unsigned char *p, unsigned int n)
{
    unsigned int s1 = 1, s2 = 0;
    unsigned int i;

    for (i = 0; i < n; i++) {
        s1 = (s1 + p[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

/* Phase 2A MEX1 header constants (kept in sync with kernel.c). */
#define MEX_FLAG_CLI   0x00000001u
#define MEX_FLAG_GUI   0x00000002u
#define MEX_FLAG_SLIM  0x00000004u

static void mex_app_name(const char *path, const char *explicit_name,
                         char out[16])
{
    const char *base = path;
    const char *p;
    int n = 0;

    for (p = path; p && *p; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    while (n < 15) {
        char c = 0;
        if (explicit_name && explicit_name[0])
            c = explicit_name[n];
        else if (base && base[n] && base[n] != '.')
            c = base[n];
        if (!c)
            break;
        out[n++] = c;
    }
    while (n < 16)
        out[n++] = 0;
}

static void emit_error(CcState *cc, const char *msg)
{
    cc_error(cc, "<minicc>", 1, 1, "%s", msg);
}

static int resolve_target(CcState *cc, CgOutput *out, CgFixup *f,
                          unsigned int text_base, unsigned int rodata_base,
                          unsigned int data_base, unsigned int bss_base,
                          unsigned int *value)
{
    unsigned int base;

    switch (f->target_kind) {
    case CG_TGT_ABS:
        *value = f->abs_addr + (unsigned int)f->addend;
        return 0;

    case CG_TGT_RODATA:
        *value = rodata_base + (unsigned int)f->target_off +
                 (unsigned int)f->addend;
        return 0;

    case CG_TGT_TEXT:
        *value = text_base + (unsigned int)f->target_off +
                 (unsigned int)f->addend;
        return 0;

    case CG_TGT_DATA:
        *value = data_base + (unsigned int)f->target_off +
                 (unsigned int)f->addend;
        return 0;

    case CG_TGT_BSS:
        *value = bss_base + (unsigned int)f->target_off +
                 (unsigned int)f->addend;
        return 0;

    case CG_TGT_SYM: {
        CgSymLoc *loc = cg_find_sym(out, f->sym);
        if (!loc) {
            if (f->sym && f->sym->name) {
                char msg[320];
                const char *hint = "";
                if (rt_is_slim()) {
                    rt_set_slim(0);
                    if (rt_find_export(f->sym->name))
                        hint = " (not in --slim runtime; drop --slim for "
                               "full C23 runtime)";
                    rt_set_slim(1);
                }
                snprintf(msg, sizeof(msg), "undefined symbol '%s'%s",
                         f->sym->name, hint);
                emit_error(cc, msg);
            } else {
                emit_error(cc, "undefined symbol in relocation");
            }
            return -1;
        }
        switch (loc->sec) {
        case CG_SEC_TEXT:   base = text_base; break;
        case CG_SEC_RODATA: base = rodata_base; break;
        case CG_SEC_DATA:   base = data_base; break;
        case CG_SEC_BSS:    base = bss_base; break;
        default:            base = text_base; break;
        }
        *value = base + (unsigned int)loc->off + (unsigned int)f->addend;
        return 0;
    }

    default:
        emit_error(cc, "unknown relocation target");
        return -1;
    }
}

int cg_emit_ump1(CcState *cc, CgOutput *out, const char *path, int allow_large)
{
    Buf img;
    CgFixup *f;
    unsigned int rt_size;
    unsigned int text_base;
    unsigned int rodata_base;
    unsigned int data_base;
    unsigned int bss_base;
    unsigned int image_size;
    unsigned int bss_size;
    unsigned int user_main;
    int sec_align;
    Sym *main_sym;
    CgSymLoc *main_loc;
    unsigned char mexhdr[64];
    char mexapp[16];
    FILE *fp;
    int rc = -1;

    if (!cc || !out || !path)
        return -1;

    main_sym = cc_find_global(cc, "main");
    main_loc = main_sym ? cg_find_sym(out, main_sym) : NULL;
    if (!main_sym || !main_loc || main_loc->sec != CG_SEC_TEXT) {
        emit_error(cc, "missing main() function");
        return -1;
    }

    rt_size = rt_blob_size();
    if (rt_size < 32) {
        emit_error(cc, "runtime blob is missing or truncated");
        return -1;
    }

    buf_init(&img);
    buf_put(&img, rt_blob_data(), (int)rt_size);
    text_base = UMP1_BASE + rt_size;

    if (out->text.len > 0)
        buf_put(&img, out->text.data, out->text.len);
    while (img.len & 15)
        buf_putc(&img, 0);
    rodata_base = UMP1_BASE + (unsigned int)img.len;

    if (out->rodata.len > 0)
        buf_put(&img, out->rodata.data, out->rodata.len);
    while (img.len & 15)
        buf_putc(&img, 0);
    /* M8b: honour the strictest global/static `_Alignas` request by aligning
     * the .data and .bss section bases relative to UMP1_BASE (itself
     * 4096-byte aligned). */
    sec_align = out->data_align > 16 ? out->data_align : 16;
    if (out->bss_align > sec_align)
        sec_align = out->bss_align;
    while (img.len % sec_align != 0)
        buf_putc(&img, 0);
    data_base = UMP1_BASE + (unsigned int)img.len;

    if (out->data.len > 0)
        buf_put(&img, out->data.data, out->data.len);
    while (img.len & 15)
        buf_putc(&img, 0);
    while (img.len % sec_align != 0)
        buf_putc(&img, 0);
    bss_base = UMP1_BASE + (unsigned int)img.len;

    image_size = (unsigned int)img.len;
    bss_size = (unsigned int)align_up16(out->bss_size);

    if (!img.data || image_size < 32) {
        emit_error(cc, "failed to assemble image");
        goto done;
    }
    if (!allow_large &&
        (unsigned long)image_size + (unsigned long)bss_size >
        (unsigned long)UMP1_MAX_TOTAL) {
        char msg[224];
        snprintf(msg, sizeof(msg),
                 "image plus bss exceeds the 944 KiB code window "
                 "(text=%d rodata=%d data=%d bss=%d image=%u total=%lu)",
                 out->text.len, out->rodata.len, out->data.len,
                 (int)bss_size, image_size,
                 (unsigned long)image_size + (unsigned long)bss_size);
        emit_error(cc, msg);
        goto done;
    }
    if (memcmp(img.data, "UMP1", 4) != 0) {
        emit_error(cc, "runtime blob has no UMP1 header");
        goto done;
    }

    for (f = out->fixups; f; f = f->next) {
        unsigned int patch_base;
        unsigned int patch_addr;
        unsigned int target;
        unsigned int value;
        int file_off;

        if (f->patch_sec == CG_SEC_TEXT)
            patch_base = text_base;
        else if (f->patch_sec == CG_SEC_RODATA)
            patch_base = rodata_base;
        else if (f->patch_sec == CG_SEC_DATA)
            patch_base = data_base;
        else {
            emit_error(cc, "invalid relocation section");
            goto done;
        }
        patch_addr = patch_base + (unsigned int)f->patch_off;
        file_off = (int)(patch_addr - UMP1_BASE);
        if (file_off < 0 || file_off + 4 > (int)image_size) {
            emit_error(cc, "relocation patch is outside the image");
            goto done;
        }
        if (resolve_target(cc, out, f, text_base, rodata_base, data_base,
                           bss_base, &target) != 0)
            goto done;
        if (f->kind == CG_FIX_REL32)
            value = target - (patch_addr + 4u);
        else
            value = target;
        write_u32((unsigned char *)img.data + file_off, value);
    }

    user_main = text_base + (unsigned int)main_loc->off;

    write_u32((unsigned char *)img.data + 8, image_size);
    write_u32((unsigned char *)img.data + 12, bss_size);
    write_u32((unsigned char *)img.data + 20, 0u); /* ro_size = 0 */
    write_u32((unsigned char *)img.data + 24, user_main);
    out->image_size = image_size;

    memset(mexhdr, 0, sizeof(mexhdr));
    if (out->mex_mode) {
        /* The 64-byte MEX1 header is prepended to the exact UMP1 payload.
         * Its entry_offset is read from the payload's own UMP1 header, so the
         * shared rt_blob.bin / rt_slim_blob.bin need no relinking. */
        unsigned int entry_off =
            read_u32((const unsigned char *)img.data + 4);
        unsigned int flags = out->mex_gui ? MEX_FLAG_GUI : MEX_FLAG_CLI;
        if (rt_is_slim())
            flags |= MEX_FLAG_SLIM;
        memcpy(mexhdr, "MEX1", 4);
        write_u16(mexhdr + 4, 1);       /* abi_ver */
        write_u16(mexhdr + 6, 64);      /* header_size */
        write_u32(mexhdr + 8, flags);
        write_u32(mexhdr + 12, entry_off);
        write_u32(mexhdr + 16, image_size);
        write_u32(mexhdr + 20, bss_size);
        write_u32(mexhdr + 24, 0x00100000u); /* heap hint */
        write_u32(mexhdr + 28, 0u);          /* ro_size */
        mex_app_name(path, out->mex_name, mexapp);
        memcpy(mexhdr + 32, mexapp, 16);
        write_u32(mexhdr + 48,
                  adler32_bytes((const unsigned char *)img.data, image_size));
    }

    fp = fopen(path, "wb");
    if (!fp) {
        emit_error(cc, "cannot create output file");
        goto done;
    }
    if (out->mex_mode &&
        fwrite(mexhdr, 1, sizeof(mexhdr), fp) != sizeof(mexhdr)) {
        fclose(fp);
        (void)remove(path);
        emit_error(cc, "short write while creating MEX1 header");
        goto done;
    }
    if (image_size > 0 &&
        fwrite(img.data, 1, (size_t)image_size, fp) != (size_t)image_size) {
        fclose(fp);
        (void)remove(path);
        emit_error(cc, "short write while creating output file");
        goto done;
    }
    if (fclose(fp) != 0) {
        (void)remove(path);
        emit_error(cc, "failed to flush output file");
        goto done;
    }
    rc = 0;

done:
    buf_free(&img);
    return rc;
}

/* ================================================================== */
/* M17a: standard System V ELF32-i386 relocatable object emitter       */
/* ================================================================== */

#define ELF_SHT_NULL     0
#define ELF_SHT_PROGBITS 1
#define ELF_SHT_SYMTAB   2
#define ELF_SHT_STRTAB   3
#define ELF_SHT_REL      9
#define ELF_SHT_NOBITS   8

#define ELF_SHF_WRITE    0x1u
#define ELF_SHF_ALLOC    0x2u
#define ELF_SHF_EXEC     0x4u

#define ELF_STB_LOCAL    0
#define ELF_STB_GLOBAL   1
#define ELF_STT_OBJECT   1
#define ELF_STT_FUNC     2
#define ELF_STT_SECTION  3

#define ELF_R_386_32     1
#define ELF_R_386_PC32   2

#define ELF_SEC_TEXT     1
#define ELF_SEC_RODATA   2
#define ELF_SEC_DATA     3
#define ELF_SEC_BSS      4

typedef struct CgElfSym {
    unsigned int name;
    unsigned int value;
    unsigned int size;
    unsigned char info;
    unsigned char other;
    unsigned short shndx;
} CgElfSym;

typedef struct CgElfSymTab {
    CgElfSym *syms;
    Sym **owner;
    int n;
    int cap;
} CgElfSymTab;

static int elf_symtab_push(CgElfSymTab *st, const CgElfSym *s, Sym *owner)
{
    if (st->n >= st->cap) {
        int cap = st->cap ? st->cap * 2 : 64;
        CgElfSym *ns = (CgElfSym *)realloc(st->syms,
                                           (size_t)cap * sizeof(CgElfSym));
        Sym **no;
        if (!ns)
            return -1;
        st->syms = ns;
        no = (Sym **)realloc(st->owner, (size_t)cap * sizeof(Sym *));
        if (!no)
            return -1;
        st->owner = no;
        st->cap = cap;
    }
    st->syms[st->n] = *s;
    st->owner[st->n] = owner;
    st->n++;
    return 0;
}

static int elf_str_add(Buf *b, const char *s)
{
    int off = b->len;
    if (!s)
        s = "";
    buf_puts(b, s);
    buf_putc(b, 0);
    return off;
}

static void elf_buf_u16(Buf *b, unsigned int v)
{
    buf_putc(b, (int)(v & 0xFFu));
    buf_putc(b, (int)((v >> 8) & 0xFFu));
}

static void elf_buf_u32(Buf *b, unsigned int v)
{
    buf_putc(b, (int)(v & 0xFFu));
    buf_putc(b, (int)((v >> 8) & 0xFFu));
    buf_putc(b, (int)((v >> 16) & 0xFFu));
    buf_putc(b, (int)((v >> 24) & 0xFFu));
}

static void elf_pad(Buf *b, int align)
{
    if (align < 1)
        align = 1;
    while ((b->len & (align - 1)) != 0)
        buf_putc(b, 0);
}

static int elf_sec_index(int sec)
{
    switch (sec) {
    case CG_SEC_TEXT:   return ELF_SEC_TEXT;
    case CG_SEC_RODATA: return ELF_SEC_RODATA;
    case CG_SEC_DATA:   return ELF_SEC_DATA;
    case CG_SEC_BSS:    return ELF_SEC_BSS;
    default:            return ELF_SEC_TEXT;
    }
}

/* Unique STB_LOCAL names: suffix only when the same spelling already exists in
 * the local prefix of the symbol table.  Relocations never use names, so the
 * suffix has no effect on linking. */
static int elf_local_taken(CgElfSymTab *st, Buf *strtab, int first,
                           const char *name)
{
    int i;
    for (i = first; i < st->n; i++) {
        const char *n = (const char *)strtab->data + st->syms[i].name;
        if (strcmp(n, name) == 0)
            return 1;
    }
    return 0;
}

static int elf_lookup_owner(CgElfSymTab *st, Sym *sym)
{
    int i;
    for (i = 0; i < st->n; i++) {
        if (st->owner[i] == sym)
            return i;
    }
    return -1;
}

static int elf_hash_lookup(Sym **owner, int *buckets, int *next,
                           int cap, Sym *sym)
{
    unsigned int h;
    int i;

    if (!sym)
        return -1;
    h = (unsigned int)(size_t)sym;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    for (i = buckets[h & (unsigned int)(cap - 1)]; i >= 0; i = next[i]) {
        if (owner[i] == sym)
            return i;
    }
    return -1;
}

int cg_emit_elf32(CcState *cc, CgOutput *out, const char *path)
{
    CgElfSymTab st;
    Buf strtab;
    Buf shstr;
    Buf symbytes;
    Buf reltext;
    Buf reldata;
    Buf relrodata;
    Buf img;
    CgSymLoc *loc;
    CgFixup *f;
    unsigned char *textbytes = NULL;
    unsigned char *rodatabytes = NULL;
    unsigned char *databytes = NULL;
    int first_local;
    int first_global;
    int i;
    int text_off, rodata_off, data_off, bss_off;
    int symtab_off, strtab_off, shstr_off, reltext_off, reldata_off;
    int relrodata_off;
    int shoff;
    int text_align;
    int data_align;
    int bss_align;
    unsigned int text_size = (unsigned int)out->text.len;
    unsigned int rodata_size = (unsigned int)out->rodata.len;
    unsigned int data_size = (unsigned int)out->data.len;
    unsigned int bss_size = (unsigned int)out->bss_size;
    int map_cap = 0;
    int *map_buckets = NULL;
    int *map_next = NULL;
    FILE *fp;
    int rc = -1;
    unsigned int sh_name_text, sh_name_rodata, sh_name_data, sh_name_bss;
    unsigned int sh_name_symtab, sh_name_strtab, sh_name_shstrtab;
    unsigned int sh_name_reltext, sh_name_reldata, sh_name_relrodata;

    if (!cc || !out || !path)
        return -1;

    memset(&st, 0, sizeof(st));
    buf_init(&strtab);
    buf_init(&shstr);
    buf_init(&symbytes);
    buf_init(&reltext);
    buf_init(&reldata);
    buf_init(&relrodata);
    buf_init(&img);
    buf_putc(&strtab, 0);       /* index 0: empty string */

    text_align = 16;
    data_align = out->data_align > 16 ? out->data_align : 16;
    bss_align = out->bss_align > 16 ? out->bss_align : 16;
    if (data_align > 4096)
        data_align = 4096;
    if (bss_align > 4096)
        bss_align = 4096;

    /* --- symbol table: null, four section symbols, locals, globals --- */
    {
        CgElfSym s;
        memset(&s, 0, sizeof(s));
        if (elf_symtab_push(&st, &s, NULL) != 0)
            goto oom;

        memset(&s, 0, sizeof(s));
        s.info = (unsigned char)((ELF_STB_LOCAL << 4) | ELF_STT_SECTION);
        s.shndx = ELF_SEC_TEXT;
        if (elf_symtab_push(&st, &s, NULL) != 0)
            goto oom;
        s.shndx = ELF_SEC_RODATA;
        if (elf_symtab_push(&st, &s, NULL) != 0)
            goto oom;
        s.shndx = ELF_SEC_DATA;
        if (elf_symtab_push(&st, &s, NULL) != 0)
            goto oom;
        s.shndx = ELF_SEC_BSS;
        if (elf_symtab_push(&st, &s, NULL) != 0)
            goto oom;
    }

    first_local = st.n;
    for (loc = out->syms; loc; loc = loc->next) {
        Sym *sym = loc->sym;
        CgElfSym s;
        const char *base;
        Buf tmp;
        int nameoff;

        if (!sym || !sym->is_static)
            continue;
        base = sym->asm_label ? sym->asm_label : sym->name;
        /* M19c: GNU as discards `.L*` temporary labels from the symbol table.
         * Keeping them here makes objdump -d mistake them for data objects
         * and stop disassembling the rest of .text. */
        if (base && strncmp(base, ".L", 2) == 0)
            continue;
        memset(&s, 0, sizeof(s));
        if (!base || !base[0])
            base = "L";
        buf_init(&tmp);
        if (elf_local_taken(&st, &strtab, first_local, base)) {
            int suffix = st.n;
            for (;;) {
                tmp.len = 0;
                buf_printf(&tmp, "%s.%d", base, suffix++);
                if (!elf_local_taken(&st, &strtab, first_local, tmp.data)) {
                    nameoff = elf_str_add(&strtab, tmp.data);
                    break;
                }
            }
        } else {
            nameoff = elf_str_add(&strtab, base);
        }
        buf_free(&tmp);
        s.name = (unsigned int)nameoff;
        s.value = (unsigned int)loc->off;
        s.size = (unsigned int)loc->size;
        s.info = (unsigned char)((ELF_STB_LOCAL << 4) |
                                 (sym->kind == SYM_FUNC ? ELF_STT_FUNC
                                                        : ELF_STT_OBJECT));
        s.shndx = (unsigned short)elf_sec_index(loc->sec);
        if (elf_symtab_push(&st, &s, sym) != 0)
            goto oom;
    }

    first_global = st.n;
    for (loc = out->syms; loc; loc = loc->next) {
        Sym *sym = loc->sym;
        CgElfSym s;

        if (!sym || sym->is_static)
            continue;
        memset(&s, 0, sizeof(s));
        s.name = (unsigned int)elf_str_add(&strtab,
                                           sym->name ? sym->name : "?");
        s.value = (unsigned int)loc->off;
        s.size = (unsigned int)loc->size;
        s.info = (unsigned char)((ELF_STB_GLOBAL << 4) |
                                 (sym->kind == SYM_FUNC ? ELF_STT_FUNC
                                                        : ELF_STT_OBJECT));
        s.shndx = (unsigned short)elf_sec_index(loc->sec);
        if (elf_symtab_push(&st, &s, sym) != 0)
            goto oom;
    }

    /* Undefined globals referenced by any CG_TGT_SYM fixup. */
    for (f = out->fixups; f; f = f->next) {
        CgElfSym s;
        int idx;

        if (f->target_kind != CG_TGT_SYM || !f->sym)
            continue;
        if (cg_find_sym(out, f->sym))
            continue;
        idx = elf_lookup_owner(&st, f->sym);
        if (idx >= 0)
            continue;
        memset(&s, 0, sizeof(s));
        s.name = (unsigned int)elf_str_add(&strtab,
                                           f->sym->name ? f->sym->name : "?");
        s.info = (unsigned char)((ELF_STB_GLOBAL << 4) |
                                 (f->sym->kind == SYM_FUNC ? ELF_STT_FUNC
                                                           : ELF_STT_OBJECT));
        s.shndx = 0;            /* SHN_UNDEF */
        if (elf_symtab_push(&st, &s, f->sym) != 0)
            goto oom;
    }

    /* Hash Sym* -> symbol index for relocation resolution. */
    map_cap = 16;
    while (map_cap < st.n * 2)
        map_cap <<= 1;
    map_buckets = (int *)malloc((size_t)map_cap * sizeof(int));
    map_next = (int *)malloc((size_t)st.n * sizeof(int));
    if (!map_buckets || !map_next)
        goto oom;
    for (i = 0; i < map_cap; i++)
        map_buckets[i] = -1;
    for (i = 0; i < st.n; i++) {
        if (st.owner[i]) {
            unsigned int h = (unsigned int)(size_t)st.owner[i];
            h ^= h >> 16;
            h *= 0x7feb352du;
            h ^= h >> 15;
            h *= 0x846ca68bu;
            h ^= h >> 16;
            h &= (unsigned int)(map_cap - 1);
            map_next[i] = map_buckets[h];
            map_buckets[h] = i;
        }
    }

    /* --- copy section contents; relocation addends are written in place --- */
    if (text_size) {
        textbytes = (unsigned char *)malloc(text_size);
        if (!textbytes)
            goto oom;
        memcpy(textbytes, out->text.data, text_size);
    }
    if (rodata_size) {
        rodatabytes = (unsigned char *)malloc(rodata_size);
        if (!rodatabytes)
            goto oom;
        memcpy(rodatabytes, out->rodata.data, rodata_size);
    }
    if (data_size) {
        databytes = (unsigned char *)malloc(data_size);
        if (!databytes)
            goto oom;
        memcpy(databytes, out->data.data, data_size);
    }

    for (f = out->fixups; f; f = f->next) {
        unsigned char *patch;
        unsigned int limit;
        int idx = -1;
        int addend = f->addend;
        int rtype;

        if (f->patch_sec == CG_SEC_TEXT) {
            patch = textbytes;
            limit = text_size;
            rtype = f->kind == CG_FIX_REL32 ? ELF_R_386_PC32 : ELF_R_386_32;
        } else if (f->patch_sec == CG_SEC_RODATA) {
            patch = rodatabytes;
            limit = rodata_size;
            rtype = f->kind == CG_FIX_REL32 ? ELF_R_386_PC32 : ELF_R_386_32;
        } else if (f->patch_sec == CG_SEC_DATA) {
            patch = databytes;
            limit = data_size;
            rtype = f->kind == CG_FIX_REL32 ? ELF_R_386_PC32 : ELF_R_386_32;
        } else {
            emit_error(cc, "ELF32: invalid relocation section");
            goto done;
        }
        if (!patch || f->patch_off < 0 ||
            (unsigned int)f->patch_off + 4u > limit) {
            emit_error(cc, "ELF32: relocation patch is outside its section");
            goto done;
        }

        switch (f->target_kind) {
        case CG_TGT_RODATA:
            idx = ELF_SEC_RODATA;
            addend += f->target_off;
            break;
        case CG_TGT_TEXT:
            idx = ELF_SEC_TEXT;
            addend += f->target_off;
            break;
        case CG_TGT_DATA:
            idx = ELF_SEC_DATA;
            addend += f->target_off;
            break;
        case CG_TGT_BSS:
            idx = ELF_SEC_BSS;
            addend += f->target_off;
            break;
        case CG_TGT_SYM:
            idx = elf_hash_lookup(st.owner, map_buckets, map_next,
                                  map_cap, f->sym);
            if (idx < 0) {
                /* Cross-block .L* local labels are omitted from the ELF
                 * symbol table; resolve them against their section symbol. */
                CgSymLoc *tl = cg_find_sym(out, f->sym);
                const char *nm = (f->sym && f->sym->asm_label) ? f->sym->asm_label
                                 : (f->sym ? f->sym->name : NULL);
                if (tl && nm && nm[0] == '.' && nm[1] == 'L') {
                    idx = elf_sec_index(tl->sec);
                    addend += (int)tl->off;
                } else {
                    emit_error(cc, "ELF32: undefined relocation symbol");
                    goto done;
                }
            }
            break;
        case CG_TGT_ABS:
            /* A true absolute address needs no symbol.  This occurs only for
             * integer-to-pointer constants; write it as the in-place addend. */
            write_u32(patch + f->patch_off,
                      f->abs_addr + (unsigned int)f->addend);
            continue;
        default:
            emit_error(cc, "ELF32: unknown relocation target");
            goto done;
        }

        if (rtype == ELF_R_386_PC32)
            addend -= 4;
        write_u32(patch + f->patch_off, (unsigned int)addend);

        if (f->patch_sec == CG_SEC_TEXT) {
            elf_buf_u32(&reltext, (unsigned int)f->patch_off);
            elf_buf_u32(&reltext,
                        ((unsigned int)idx << 8) | (unsigned int)rtype);
        } else if (f->patch_sec == CG_SEC_RODATA) {
            elf_buf_u32(&relrodata, (unsigned int)f->patch_off);
            elf_buf_u32(&relrodata,
                        ((unsigned int)idx << 8) | (unsigned int)rtype);
        } else {
            elf_buf_u32(&reldata, (unsigned int)f->patch_off);
            elf_buf_u32(&reldata,
                        ((unsigned int)idx << 8) | (unsigned int)rtype);
        }
    }

    /* --- .symtab bytes --- */
    for (i = 0; i < st.n; i++) {
        elf_buf_u32(&symbytes, st.syms[i].name);
        elf_buf_u32(&symbytes, st.syms[i].value);
        elf_buf_u32(&symbytes, st.syms[i].size);
        buf_putc(&symbytes, st.syms[i].info);
        buf_putc(&symbytes, st.syms[i].other);
        elf_buf_u16(&symbytes, st.syms[i].shndx);
    }

    /* --- section-name string table --- */
    buf_putc(&shstr, 0);
    sh_name_text = (unsigned int)elf_str_add(&shstr, ".text");
    sh_name_rodata = (unsigned int)elf_str_add(&shstr, ".rodata");
    sh_name_data = (unsigned int)elf_str_add(&shstr, ".data");
    sh_name_bss = (unsigned int)elf_str_add(&shstr, ".bss");
    sh_name_symtab = (unsigned int)elf_str_add(&shstr, ".symtab");
    sh_name_strtab = (unsigned int)elf_str_add(&shstr, ".strtab");
    sh_name_shstrtab = (unsigned int)elf_str_add(&shstr, ".shstrtab");
    sh_name_reltext = (unsigned int)elf_str_add(&shstr, ".rel.text");
    sh_name_reldata = (unsigned int)elf_str_add(&shstr, ".rel.data");
    sh_name_relrodata = (unsigned int)elf_str_add(&shstr, ".rel.rodata");

    /* --- assemble the file --- */
    {
        unsigned char *p;
        int ehsize = 52;
        int shentsize = 40;
        int shnum = 11;

        while (img.len < ehsize)
            buf_putc(&img, 0);
        elf_pad(&img, text_align);
        text_off = img.len;
        if (text_size)
            buf_put(&img, textbytes, (int)text_size);
        elf_pad(&img, 16);
        rodata_off = img.len;
        if (rodata_size)
            buf_put(&img, rodatabytes, (int)rodata_size);
        elf_pad(&img, data_align);
        data_off = img.len;
        if (data_size)
            buf_put(&img, databytes, (int)data_size);
        elf_pad(&img, bss_align);
        bss_off = img.len;
        symtab_off = img.len;
        if (symbytes.len)
            buf_put(&img, symbytes.data, symbytes.len);
        strtab_off = img.len;
        if (strtab.len)
            buf_put(&img, strtab.data, strtab.len);
        shstr_off = img.len;
        if (shstr.len)
            buf_put(&img, shstr.data, shstr.len);
        elf_pad(&img, 4);
        reltext_off = img.len;
        if (reltext.len)
            buf_put(&img, reltext.data, reltext.len);
        reldata_off = img.len;
        if (reldata.len)
            buf_put(&img, reldata.data, reldata.len);
        relrodata_off = img.len;
        if (relrodata.len)
            buf_put(&img, relrodata.data, relrodata.len);
        elf_pad(&img, 4);
        shoff = img.len;

        /* Section headers. */
        for (i = 0; i < shnum; i++) {
            unsigned int name = 0, type = ELF_SHT_NULL, flags = 0;
            unsigned int offset = 0, size = 0, link = 0, info = 0;
            unsigned int align = 0, entsize = 0;

            if (i == ELF_SEC_TEXT) {
                name = sh_name_text;
                type = ELF_SHT_PROGBITS;
                flags = ELF_SHF_ALLOC | ELF_SHF_EXEC;
                offset = (unsigned int)text_off;
                size = text_size;
                align = 16;
            } else if (i == ELF_SEC_RODATA) {
                name = sh_name_rodata;
                type = ELF_SHT_PROGBITS;
                flags = ELF_SHF_ALLOC;
                offset = (unsigned int)rodata_off;
                size = rodata_size;
                align = 16;
            } else if (i == ELF_SEC_DATA) {
                name = sh_name_data;
                type = ELF_SHT_PROGBITS;
                flags = ELF_SHF_ALLOC | ELF_SHF_WRITE;
                offset = (unsigned int)data_off;
                size = data_size;
                align = (unsigned int)data_align;
            } else if (i == ELF_SEC_BSS) {
                name = sh_name_bss;
                type = ELF_SHT_NOBITS;
                flags = ELF_SHF_ALLOC | ELF_SHF_WRITE;
                offset = (unsigned int)bss_off;
                size = bss_size;
                align = (unsigned int)bss_align;
            } else if (i == 5) {
                name = sh_name_symtab;
                type = ELF_SHT_SYMTAB;
                offset = (unsigned int)symtab_off;
                size = (unsigned int)(st.n * 16);
                link = 6;
                info = (unsigned int)first_global;
                align = 4;
                entsize = 16;
            } else if (i == 6) {
                name = sh_name_strtab;
                type = ELF_SHT_STRTAB;
                offset = (unsigned int)strtab_off;
                size = (unsigned int)strtab.len;
                align = 1;
            } else if (i == 7) {
                name = sh_name_shstrtab;
                type = ELF_SHT_STRTAB;
                offset = (unsigned int)shstr_off;
                size = (unsigned int)shstr.len;
                align = 1;
            } else if (i == 8) {
                name = sh_name_reltext;
                type = ELF_SHT_REL;
                offset = (unsigned int)reltext_off;
                size = (unsigned int)reltext.len;
                link = 5;
                info = ELF_SEC_TEXT;
                align = 4;
                entsize = 8;
            } else if (i == 9) {
                name = sh_name_reldata;
                type = ELF_SHT_REL;
                offset = (unsigned int)reldata_off;
                size = (unsigned int)reldata.len;
                link = 5;
                info = ELF_SEC_DATA;
                align = 4;
                entsize = 8;
            } else if (i == 10) {
                name = sh_name_relrodata;
                type = ELF_SHT_REL;
                offset = (unsigned int)relrodata_off;
                size = (unsigned int)relrodata.len;
                link = 5;
                info = ELF_SEC_RODATA;
                align = 4;
                entsize = 8;
            }
            elf_buf_u32(&img, name);
            elf_buf_u32(&img, type);
            elf_buf_u32(&img, flags);
            elf_buf_u32(&img, 0);       /* sh_addr */
            elf_buf_u32(&img, offset);
            elf_buf_u32(&img, size);
            elf_buf_u32(&img, link);
            elf_buf_u32(&img, info);
            elf_buf_u32(&img, align);
            elf_buf_u32(&img, entsize);
        }

        if (!img.data || img.len < ehsize) {
            emit_error(cc, "ELF32: out of memory");
            goto done;
        }
        p = (unsigned char *)img.data;
        memset(p, 0, 16);
        p[0] = 0x7F;
        p[1] = 'E';
        p[2] = 'L';
        p[3] = 'F';
        p[4] = 1;               /* ELFCLASS32 */
        p[5] = 1;               /* ELFDATA2LSB */
        p[6] = 1;               /* EV_CURRENT */
        p[7] = 0;               /* System V ABI */
        write_u16(p + 16, 1);   /* ET_REL */
        write_u16(p + 18, 3);   /* EM_386 */
        write_u32(p + 20, 1);   /* e_version */
        write_u32(p + 24, 0);   /* e_entry */
        write_u32(p + 28, 0);   /* e_phoff */
        write_u32(p + 32, (unsigned int)shoff);
        write_u32(p + 36, 0);   /* e_flags */
        write_u16(p + 40, (unsigned int)ehsize);
        write_u16(p + 42, 0);   /* e_phentsize */
        write_u16(p + 44, 0);   /* e_phnum */
        write_u16(p + 46, (unsigned int)shentsize);
        write_u16(p + 48, (unsigned int)shnum);
        write_u16(p + 50, 7);   /* e_shstrndx */
    }

    fp = fopen(path, "wb");
    if (!fp) {
        emit_error(cc, "ELF32: cannot create output file");
        goto done;
    }
    if (img.len > 0 &&
        fwrite(img.data, 1, (size_t)img.len, fp) != (size_t)img.len) {
        fclose(fp);
        (void)remove(path);
        emit_error(cc, "ELF32: short write while creating object file");
        goto done;
    }
    if (fclose(fp) != 0) {
        (void)remove(path);
        emit_error(cc, "ELF32: failed to flush object file");
        goto done;
    }
    rc = 0;
    goto done;

oom:
    emit_error(cc, "ELF32: out of memory");

done:
    free(textbytes);
    free(rodatabytes);
    free(databytes);
    free(map_buckets);
    free(map_next);
    free(st.syms);
    free(st.owner);
    buf_free(&strtab);
    buf_free(&shstr);
    buf_free(&symbytes);
    buf_free(&reltext);
    buf_free(&reldata);
    buf_free(&relrodata);
    buf_free(&img);
    return rc;
}
