/* MiniCC host CLI driver - Milestone M4.
 *
 * 100% original MIT code.
 *
 *   cc [-I dir] [-D NAME[=VAL]] [-o OUT.BIN] FILE1.C [FILE2.C ...]
 *   cc [-I dir] [-D NAME[=VAL]] -run FILE.C [prog_args...]   (M11c, guest)
 */
#include "minicc.h"
#include "codegen_x86.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MINICC_GUEST
/* Guest builds report a deterministic completion marker on COM1 so the
 * in-guest end-to-end tests can wait for the compiler task to finish. */
extern int minios_serial_write(const void *buf, unsigned int len);
extern int minios_spawn_args(const char *name, const char **argv, int argc);
extern int minios_wait(int pid, int nohang);
#include <unistd.h>
#endif

static void usage(void)
{
    printf("usage: cc [-I dir] [-D NAME[=VAL]] [-masm=att|intel] "
           "[-c] [-O0|-O1|-Os] [--slim] [--mex|--mex-gui] "
           "[-o OUT.BIN] FILE1.C [FILE2.C ...]\n");
    printf("       cc [-I dir] [-D NAME[=VAL]] -run FILE.C [args...]\n");
    printf("       cc ... --allow-large-image FILE1.C ...\n");
    printf("       FILE may be .c, .s (raw assembly) or .S (preprocessed "
           "assembly)\n");
    printf("       --slim links the compact integer/string runtime "
           "(--slim / -mslim)\n");
    printf("       --mex / --mex-gui emit the MEX1 executable format "
           "(-o *.MEX implies --mex)\n");
    printf("       --mex-name NAME sets the MEX1 application name\n");
}

/* Phase 2A: -o *.MEX (case-insensitive) auto-selects MEX1 output. */
static int has_mex_ext(const char *path)
{
    size_t n;

    if (!path)
        return 0;
    n = strlen(path);
    if (n < 4 || path[n - 4] != '.')
        return 0;
    return (path[n - 3] == 'M' || path[n - 3] == 'm') &&
           (path[n - 2] == 'E' || path[n - 2] == 'e') &&
           (path[n - 1] == 'X' || path[n - 1] == 'x');
}

/* M19a: exact `.s` / `.S` recognition (case matters on every host). */
static int asm_source_kind(const char *path)
{
    size_t n;

    if (!path)
        return 0;
    n = strlen(path);
    if (n >= 2 && path[n - 2] == '.' && path[n - 1] == 's')
        return 1;               /* raw .s */
    if (n >= 2 && path[n - 2] == '.' && path[n - 1] == 'S')
        return 2;               /* preprocessed .S */
    return 0;
}

static void make_default_output(const char *src, char *out, int cap,
                                const char *ext)
{
    const char *base = src;
    const char *p;
    const char *slash;
    int n;
    int stem;

    if (!src || !out || cap <= 0)
        return;
    slash = strrchr(src, '/');
    if (!slash)
        slash = strrchr(src, '\\');
    if (slash)
        base = slash + 1;

    for (p = src; *p; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }

    {
        const char *dot = strrchr(base, '.');

        stem = (int)strlen(base);
        if (dot && dot != base)
            stem = (int)(dot - base);
    }
    if (stem <= 0) {
        snprintf(out, (size_t)cap, "%s", ext);
        return;
    }
    n = stem;
    if (n > cap - 1 - (int)strlen(ext))
        n = cap - 1 - (int)strlen(ext);
    memcpy(out, base, (size_t)n);
    out[n] = '\0';
    strcat(out, ext);
}

static int parse_define(CcState *cc, const char *spec)
{
    char name[256];
    const char *eq;
    int n;

    if (!spec || !spec[0])
        return -1;
    eq = strchr(spec, '=');
    n = eq ? (int)(eq - spec) : (int)strlen(spec);
    if (n <= 0 || n >= (int)sizeof(name))
        return -1;
    memcpy(name, spec, (size_t)n);
    name[n] = '\0';
    return cc_define_macro(cc, name, eq ? eq + 1 : "1");
}

/* M17a: accept the usual freestanding/kernel compiler flags so the driver can
 * drop into an existing clang-based build rule.  They do not change MiniCC's
 * deliberately fixed ILP32/no-PIC code generation.  M18: the `-O` family is
 * handled explicitly by the option loop below. */
static int is_ignored_flag(const char *a)
{
    static const char *const exact[] = {
        "-ffreestanding", "-fno-builtin", "-fno-pic", "-fno-pie",
        "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
        "-fno-unwind-tables", "-m32", "-mno-sse", "-mno-mmx",
        "-mno-80387", "-msoft-float", "-fomit-frame-pointer",
        "-fno-unroll-loops", "-Wall", "-Wextra", "-g", "-pipe"
    };
    unsigned int i;

    for (i = 0; i < sizeof(exact) / sizeof(exact[0]); i++) {
        if (strcmp(a, exact[i]) == 0)
            return 1;
    }
    if (strncmp(a, "-march=", 7) == 0 ||
        strncmp(a, "-mtune=", 7) == 0 ||
        strncmp(a, "-std=", 5) == 0 ||
        strncmp(a, "-ffunction-sections", 19) == 0 ||
        strncmp(a, "-fdata-sections", 15) == 0)
        return 1;
    return 0;
}

int main(int argc, char **argv)
{
    CcState *cc;
    CgOutput out;
    const char **sources;
    int nsource = 0;
    const char *output = NULL;
    char default_out[512];
    int i;
    int rc = 0;
    int emit_rc;
    int allow_large = 0;
    int obj_mode = 0;
    int opt_level = 0;
    int slim_mode = 0;
    int mex_mode = 0;
    int mex_gui = 0;
    char mex_name[16];
    memset(mex_name, 0, sizeof(mex_name));
#ifdef MINICC_GUEST
    /* M11c `cc -run FILE.C [args...]` state. */
    const char *run_src = NULL;
    const char **prog_args = NULL;
    int nprog = 0;
    int run_mode = 0;
    int run_spawned = 0;
#endif

    if (argc <= 1) {
        usage();
        return 2;
    }

    sources = (const char **)calloc((size_t)argc, sizeof(char *));
    if (!sources) {
        fprintf(stderr, "cc: out of memory\n");
        return 2;
    }
    cc = cc_new();
    if (!cc) {
        free(sources);
        fprintf(stderr, "cc: out of memory\n");
        return 2;
    }

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage();
            free(sources);
            cc_free(cc);
            return 0;
        }
        if (strcmp(a, "-I") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "cc: -I needs a directory\n");
                rc = 2;
                goto done;
            }
            if (cc_add_include_dir(cc, argv[i]) != 0) {
                fprintf(stderr, "cc: too many include directories\n");
                rc = 2;
                goto done;
            }
            continue;
        }
        if (strncmp(a, "-I", 2) == 0 && a[2]) {
            if (cc_add_include_dir(cc, a + 2) != 0) {
                fprintf(stderr, "cc: too many include directories\n");
                rc = 2;
                goto done;
            }
            continue;
        }
        if (strcmp(a, "-D") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "cc: -D needs a macro name\n");
                rc = 2;
                goto done;
            }
            if (parse_define(cc, argv[i]) != 0) {
                fprintf(stderr, "cc: bad macro definition '%s'\n", argv[i]);
                rc = 2;
                goto done;
            }
            continue;
        }
        if (strncmp(a, "-D", 2) == 0 && a[2]) {
            if (parse_define(cc, a + 2) != 0) {
                fprintf(stderr, "cc: bad macro definition '%s'\n", a + 2);
                rc = 2;
                goto done;
            }
            continue;
        }
        if (strcmp(a, "--allow-large-image") == 0 ||
            strcmp(a, "-fallow-large-image") == 0) {
            allow_large = 1;
            continue;
        }
        if (strcmp(a, "-c") == 0) {
            obj_mode = 1;
            continue;
        }
        /* M20: select the compact `--slim` runtime profile. */
        if (strcmp(a, "--slim") == 0 || strcmp(a, "-mslim") == 0) {
            slim_mode = 1;
            continue;
        }
        if (strcmp(a, "--mex") == 0) {
            mex_mode = 1;
            continue;
        }
        if (strcmp(a, "--mex-gui") == 0) {
            mex_mode = 1;
            mex_gui = 1;
            continue;
        }
        if (strcmp(a, "--mex-name") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "cc: --mex-name needs a name\n");
                rc = 2;
                goto done;
            }
            strncpy(mex_name, argv[i], sizeof(mex_name) - 1);
            mex_name[sizeof(mex_name) - 1] = '\0';
            continue;
        }
        if (strcmp(a, "-masm=intel") == 0) {
            cc->asm_intel = 1;
            continue;
        }
        if (strcmp(a, "-masm=att") == 0) {
            cc->asm_intel = 0;
            continue;
        }
        /* M18: `-O0` keeps the exact unoptimized default; every other
         * supported -O spelling (and -O3) selects the single -O1 level. */
        if (a[0] == '-' && a[1] == 'O') {
            opt_level = (a[2] == '0' && a[3] == '\0') ? 0 : 1;
            continue;
        }
        if (is_ignored_flag(a))
            continue;
        if (strcmp(a, "-o") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "cc: -o needs a file name\n");
                rc = 2;
                goto done;
            }
            output = argv[i];
            continue;
        }
        if (strncmp(a, "-o", 2) == 0 && a[2]) {
            output = a + 2;
            continue;
        }
        if (strcmp(a, "-run") == 0) {
#ifndef MINICC_GUEST
            fprintf(stderr,
                    "cc: -run is only supported inside MiniOS guest\n");
            rc = 2;
            goto done;
#else
            /* The very next word is the C source; EVERY word after it is a
             * guest program argument, even ones that start with '-'. */
            run_mode = 1;
            if (++i >= argc) {
                fprintf(stderr, "cc: -run needs a C source file\n");
                usage();
                rc = 2;
                goto done;
            }
            run_src = argv[i];
            prog_args = (const char **)(argv + i + 1);
            nprog = argc - (i + 1);
            i = argc;
            break;
#endif
        }
        if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "cc: unknown option '%s'\n", a);
            usage();
            rc = 2;
            goto done;
        }
        sources[nsource++] = a;
    }

#ifdef MINICC_GUEST
    if (run_mode) {
        if (output) {
            fprintf(stderr, "cc: -run cannot be combined with -o\n");
            rc = 2;
            goto done;
        }
        if (nprog > 31) {
            fprintf(stderr,
                    "cc: -run accepts at most 31 program arguments\n");
            rc = 2;
            goto done;
        }
        /* Sources listed before -run are compiled together with it. */
        sources[nsource++] = run_src;
        output = "CCRUN.BIN";
    }
#endif

    if (has_mex_ext(output))
        mex_mode = 1;

    if (nsource == 0) {
        usage();
        rc = 2;
        goto done;
    }
    if (!output) {
        make_default_output(sources[0], default_out, (int)sizeof(default_out),
                            obj_mode ? ".o" :
                            (mex_mode ? ".MEX" : ".BIN"));
        output = default_out;
    }

    /* M13a: every `.c` operand is its own translation unit (own macros,
     * typedefs, tags and `static` names); external-linkage names are shared,
     * so `extern` declarations in one file bind to definitions in another.
     * M19a: `.s` / `.S` operands become top-level assembly blocks instead.
     * M20: switch the runtime export table before any TU is parsed so every
     * resolved symbol points at the selected (slim or full) blob. */
    rt_set_slim(slim_mode);
    for (i = 0; i < nsource; i++) {
        int kind = asm_source_kind(sources[i]);
        if (kind == 1)
            (void)cc_parse_asm_file(cc, sources[i], sources[i], 0);
        else if (kind == 2)
            (void)cc_parse_asm_file(cc, sources[i], sources[i], 1);
        else
            (void)cc_parse_tu_file(cc, sources[i], sources[i]);
    }

    if (cc_error_count(cc) > 0) {
        fprintf(stderr, "cc: %d error(s); no output written\n",
                cc_error_count(cc));
        rc = 1;
        goto done;
    }

    cg_output_init(&out, cc);
    out.obj_mode = obj_mode ? 1u : 0u;
    out.opt_level = opt_level;
    out.asm_intel = cc->asm_intel;
    out.mex_mode = mex_mode ? 1u : 0u;
    out.mex_gui = mex_gui ? 1u : 0u;
    for (i = 0; i < 16; i++)
        out.mex_name[i] = mex_name[i];
    if (cg_generate(cc, &out) != 0 || cc_error_count(cc) > 0) {
        fprintf(stderr, "cc: code generation failed; no output written\n");
        cg_output_free(&out);
        rc = 1;
        goto done;
    }

    emit_rc = obj_mode ? cg_emit_elf32(cc, &out, output)
                       : cg_emit_ump1(cc, &out, output, allow_large);
    if (emit_rc != 0 || cc_error_count(cc) > 0) {
        fprintf(stderr, "cc: image emission failed; no output written\n");
        cg_output_free(&out);
#ifdef MINICC_GUEST
        if (run_mode)
            (void)unlink("CCRUN.BIN");
#endif
        rc = 1;
        goto done;
    }

    printf("[minicc] %s: image_size=%u bss_size=%d text=%d rodata=%d "
           "data=%d\n", output, out.image_size, out.bss_size, out.text.len,
           out.rodata.len, out.data.len);

#ifdef MINICC_GUEST
    if (run_mode) {
        const char *child_argv[32];
        int child_argc = 1 + nprog;
        int pid;
        int j;

        /* M11c: CCRUN.BIN already lives in RAMFS, so the compiler's heap is
         * dead weight.  Release the code generator output and the whole
         * CcState arena BEFORE the child starts. */
        cg_output_free(&out);
        cc_free(cc);
        cc = NULL;
        free(sources);
        sources = NULL;

        /* A plain stack array is inside [0x400000, 0x800000), which is what
         * SYS_SPAWN_ARGS requires of the argv array itself. */
        child_argv[0] = run_src;
        for (j = 0; j < nprog; j++)
            child_argv[1 + j] = prog_args[j];

        pid = minios_spawn_args("CCRUN.BIN", child_argv, child_argc);
        if (pid > 0) {
            rc = minios_wait(pid, 0);
            run_spawned = 1;
        } else {
            fprintf(stderr, "cc: cannot spawn CCRUN.BIN\n");
            rc = 1;
        }
        /* Zero floppy writes and zero RAMFS litter in every case. */
        (void)unlink("CCRUN.BIN");
        goto done;
    }
#endif

    cg_output_free(&out);

done:
    rt_set_slim(0);
#ifdef MINICC_GUEST
    {
        char note[320];
        int n;

        if (run_mode)
            n = snprintf(note, sizeof(note), "[minicc] RUN %s\n",
                         run_spawned ? "OK" : "FAIL");
        else
            n = snprintf(note, sizeof(note), "[minicc] %s %s\n",
                         rc == 0 ? "OK" : "FAIL", output ? output : "?");
        if (n > 0) {
            if (n >= (int)sizeof(note)) {
                n = (int)sizeof(note) - 1;
                note[n - 1] = '\n';
            }
            (void)minios_serial_write(note, (unsigned int)n);
        }
    }
#endif
    free(sources);
    cc_free(cc);
    return rc;
}
