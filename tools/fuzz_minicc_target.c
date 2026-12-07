/* MiniCC coverage-guided in-process fuzzer target (libFuzzer + ASan/UBSan).
 *
 * 100% original MIT code.
 *
 * Byte 0 selects compiler flags so one fuzzer explores every backend path:
 *   bit 0: -O0 vs -O1
 *   bit 1: AT&T vs -masm=intel
 *   bit 2: ELF32 (-c) vs UMP1/MEX1 image emission
 *   bit 3: full runtime vs --slim runtime
 *   bit 4: MEX1 wrapper vs raw UMP1 (when bit 2 == 1)
 *   bit 5: C translation unit vs raw top-level assembly
 *
 * Build with Clang libFuzzer:
 *   clang -O1 -g -fno-omit-frame-pointer -fno-strict-aliasing \
 *     -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
 *     -Isrc tools/fuzz_minicc_target.c src/<FRONTEND_SOURCES> -o build/minicc_fuzz
 *
 * Build standalone reproducer (replays one file from argv[1]):
 *   clang -O1 -g -DMINICC_FUZZ_STANDALONE -fsanitize=address,undefined \
 *     -fno-sanitize-recover=all -Isrc tools/fuzz_minicc_target.c \
 *     src/<FRONTEND_SOURCES> -o build/minicc_fuzz_replay
 */
#include "minicc.h"
#include "codegen_x86.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void silent_diag(void *ud, const char *msg)
{
    (void)ud;
    (void)msg;
}

static int has_special_device_path(const char *s, size_t n)
{
    size_t i;

    for (i = 0; i + 5 <= n; i++) {
        if (s[i] == '/' &&
            (memcmp(s + i, "/dev/", 5) == 0 ||
             memcmp(s + i, "/proc", 5) == 0 ||
             memcmp(s + i, "/sys/", 5) == 0))
            return 1;
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t flags;
    size_t src_len;
    char *buf;
    CcState *cc;
    CgOutput out;
    int opt_level;
    int asm_intel;
    int obj_mode;
    int slim_mode;
    int mex_mode;
    int raw_asm;
    static const char *null_out =
#ifdef _WIN32
        "NUL";
#else
        "/dev/null";
#endif

    if (!data || size < 2 || size > 65536)
        return 0;

    flags = data[0];
    src_len = size - 1;
    opt_level = (flags & 1u) ? 1 : 0;
    asm_intel = (flags & 2u) ? 1 : 0;
    obj_mode  = (flags & 4u) ? 0 : 1;
    slim_mode = (flags & 8u) ? 1 : 0;
    mex_mode  = (flags & 16u) ? 1 : 0;
    raw_asm   = (flags & 32u) ? 1 : 0;

    buf = (char *)malloc(src_len + 1);
    if (!buf)
        return 0;
    memcpy(buf, data + 1, src_len);
    buf[src_len] = '\0';

    /* Avoid hanging on #include/#embed of /dev/zero, /dev/urandom, /proc, etc. */
    if (has_special_device_path(buf, src_len)) {
        free(buf);
        return 0;
    }

    rt_set_slim(slim_mode);
    cc = cc_new();
    if (!cc) {
        rt_set_slim(0);
        free(buf);
        return 0;
    }
    cc_set_diag(cc, silent_diag, NULL);
    cc->asm_intel = asm_intel;

    if (raw_asm) {
        cc_add_top_asm(cc, buf, "<fuzz.s>", 1, asm_intel ? 1 : 0);
    } else {
        (void)cc_parse_text(cc, "<fuzz.c>", buf);
    }

    if (cc_error_count(cc) == 0) {
        cg_output_init(&out, cc);
        out.obj_mode = obj_mode ? 1u : 0u;
        out.opt_level = opt_level;
        out.asm_intel = asm_intel;
        out.mex_mode = (!obj_mode && mex_mode) ? 1u : 0u;
        out.mex_gui = 0u;
        memset(out.mex_name, 0, sizeof(out.mex_name));
        memcpy(out.mex_name, "FUZZ", 5);

        if (cg_generate(cc, &out) == 0 && cc_error_count(cc) == 0) {
            if (obj_mode)
                (void)cg_emit_elf32(cc, &out, null_out);
            else
                (void)cg_emit_ump1(cc, &out, null_out, 1);
        }
        cg_output_free(&out);
    }

    cc_free(cc);
    rt_set_slim(0);
    free(buf);
    return 0;
}

#ifdef MINICC_FUZZ_STANDALONE
int main(int argc, char **argv)
{
    int i;

    for (i = 1; i < argc; i++) {
        FILE *fp = fopen(argv[i], "rb");
        long sz;
        uint8_t *buf;
        size_t got;
        if (!fp)
            continue;
        if (fseek(fp, 0, SEEK_END) != 0) {
            fclose(fp);
            continue;
        }
        sz = ftell(fp);
        rewind(fp);
        if (sz <= 0 || sz > 1048576) {
            fclose(fp);
            continue;
        }
        buf = (uint8_t *)malloc((size_t)sz);
        if (!buf) {
            fclose(fp);
            continue;
        }
        got = fread(buf, 1, (size_t)sz, fp);
        fclose(fp);
        LLVMFuzzerTestOneInput(buf, got);
        free(buf);
    }
    return 0;
}
#endif
