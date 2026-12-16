#!/usr/bin/env python3
"""MiniCC build driver (standalone repository).

`--rt-only` builds build/rt_blob.elf and rt_blob.bin from rt/, validates the
UMP1 header, parses rt_blob.elf with `objdump -t` and generates
gen/rt_embed.h (rt_blob[], RT_USER_BASE, rt_exports[]).

`--test-frontend` (Milestone M3) compiles every src/*.c with both the host
compiler and the freestanding i386 compiler using -Wall -Wextra -Werror, then
builds and runs test_frontend.c.

`--host` (Milestone M4) regenerates rt_embed.h when needed, builds
build/minicc_host(.exe) from all src/*.c and re-runs the freestanding i386
zero-warning gate.

Milestone M5 adds `--cc` / `--stage`: cross-compile rt/*.c together with
src/*.c into the in-guest self-hosted compiler build/cc.bin (and optionally
stage it to build/cc_staged.bin).  Running the script with no action flags
builds the runtime blob and CC.BIN.

Milestone M19d makes the driver fully cross-platform: the same checkout builds
on Windows (MSYS2) and on Linux (WSL Ubuntu, Google Colab).  Tools are located
through $NASM / $CLANG / $LD_LLD / $OBJDUMP / $OBJCOPY, then PATH, then the
usual MSYS2 and POSIX install directories; the host compiler is
`minicc_host.exe` on Windows and `minicc_host` everywhere else.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

# M19d: the same driver builds on Windows (MSYS2) and on Linux (WSL, Google
# Colab Ubuntu).  Only the executable suffix differs; every tool is located
# through $ENV overrides, then PATH, then the usual install directories.
EXE_SUFFIX = ".exe" if os.name == "nt" else ""
HOST_EXE_NAME = "minicc_host" + EXE_SUFFIX
FRONTEND_EXE_NAME = "minicc_frontend_test" + EXE_SUFFIX

# Standalone layout: this script lives at the repository root, so every path
# below resolves inside the checkout and needs no MiniOS tree.
MINICC = Path(__file__).resolve().parent
ROOT = MINICC
RT = MINICC / "rt"
RT_INCLUDE = RT / "include"
BUILD = MINICC / "build"
GEN = MINICC / "gen"

SRC = MINICC / "src"
FRONTEND_TEST = MINICC / "test_frontend.c"

RT_ELF = BUILD / "rt_blob.elf"
RT_BIN = BUILD / "rt_blob.bin"
RT_SLIM_ELF = BUILD / "rt_slim_blob.elf"
RT_SLIM_BIN = BUILD / "rt_slim_blob.bin"
RT_EMBED = GEN / "rt_embed.h"

CC_ELF = BUILD / "cc.elf"
CC_BIN = BUILD / "cc.bin"
CC_STAGE = BUILD / "cc_staged.bin"

FRONTEND_SOURCES = [
    "builtin_inc.c",
    "preproc.c",
    "lexer.c",
    "parser.c",
    "consteval.c",
    # M13a: the multi-translation-unit test also checks that the code
    # generator gives each unit's file-scope statics independent
    # .text/.data locations (CgSymLoc is keyed by Sym pointer), so the host
    # frontend test links the full backend (minus main.c) too.
    "codegen_x86.c",
    "codegen_i64.c",
    "codegen_fp.c",
    "codegen_atomic.c",
    "codegen_bitint.c",
    "asm_x86.c",
    "emit_ump1.c",
]

# Code generation sources shared by --test-frontend (freestanding gate),
# --host, and the self-hosted CC.BIN build.  The glob below picks up new
# files automatically; this list makes sure the M6c 64-bit backend and the
# M6e x87 floating-point backend are registered in every build.
CODEGEN_SOURCES = [
    "codegen_x86.c",
    "codegen_i64.c",
    "codegen_fp.c",
    "codegen_atomic.c",
    "codegen_bitint.c",
    "asm_x86.c",
]


# Shared runtime sources (c/minicc/rt).  The build also globs *.c so a new
# file is picked up automatically; this list is where each milestone
# registers its additions.  M11b adds <time.h> and <signal.h>.
RT_SRCS = [
    "rt_libc.c",
    "rt_malloc.c",
    "rt_stdio.c",
    "rt_minios.c",
    "rt_math.c",
    "rt_bitint.c",
    "rt_time.c",
    "rt_signal.c",
    "rt_fenv.c",
    "rt_complex.c",
]

# Hand-written NASM runtime modules.  rt_start.asm is the UMP1 entry; the
# M11b <setjmp.h> support lives in rt_setjmp.asm.
RT_ASM_SRCS = [
    "rt_start.asm",
    "rt_setjmp.asm",
]

# M20 `--slim` profile: a deliberately small libc subset.  rt_slim_libc.c is
# linked ONLY into rt_slim_blob.bin; it must never join RT_SRCS because its
# symbols overlap rt_libc.c / rt_stdio.c.
RT_SLIM_SRCS = [
    "rt_minios.c",
    "rt_malloc.c",
    "rt_slim_libc.c",
]
RT_SLIM_ASM_SRCS = [
    "rt_start.asm",
]


FRONTEND_FILES_FOR_COUNT = [
    SRC / "minicc.h",
    SRC / "builtin_inc.c",
    SRC / "preproc.c",
    SRC / "lexer.c",
    SRC / "parser.c",
    SRC / "consteval.c",
    FRONTEND_TEST,
]

HOST_CFLAGS = [
    "-std=c11",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-strict-aliasing",
]

FREESTANDING_CFLAGS = [
    "--target=i386-unknown-none-elf",
    "-m32",
    "-march=i586",
    "-std=c11",
    "-ffreestanding",
    "-fno-builtin",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-pic",
    "-fno-pie",
    "-fno-stack-protector",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-mno-sse",
    "-mno-mmx",
    "-m80387",
    f"-I{RT_INCLUDE}",
]

RT_BASE = 0x00400000
RT_MAGIC = 0x4D435254
RT_MAX_BYTES = 65536
UMP1_MAX_TOTAL = 0xEC000
# M6-M12 "grow first, compress in M12" roadmap.  M19a raises the ceiling to
# 512 KiB: the real Ring-3 UMP1 window is 944 KiB and compressed UMPZ stays
# comfortably below 200 KiB.
CC_MAX_BYTES = 512 * 1024

# Direct-link CC.BIN compiler flags.  These mirror the MPY.BIN-style
# freestanding i386 configuration and deliberately do NOT define
# RT_BLOB_MODE, so rt_start.asm calls main() directly.
CC_CFLAGS = [
    "--target=i386-unknown-none-elf",
    "-m32",
    "-march=i586",
    "-Oz",
    "-std=c11",
    "-ffreestanding",
    "-fno-builtin",
    "-fno-pic",
    "-fno-pie",
    "-fno-stack-protector",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-ffunction-sections",
    "-fdata-sections",
    "-fomit-frame-pointer",
    "-mno-sse",
    "-mno-mmx",
    "-m80387",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-DMINICC_GUEST=1",
]

# Every public C/minios symbol that must survive --gc-sections.  The linker
# keeps them via -u/--undefined.  Keep this list in sync with the
# declarations in c/minicc/rt/include/.
PUBLIC_FUNCTIONS = [
    # rt_malloc.c
    "malloc", "calloc", "realloc", "free",
    # rt_libc.c - string / memory
    "strlen", "strnlen", "strcpy", "strncpy", "strcat", "strncat",
    "strcmp", "strncmp", "strchr", "strrchr", "strstr",
    "memcpy", "memmove", "memset", "memcmp", "memchr",
    # rt_libc.c - C23 string/memory additions (M11a)
    "strdup", "strndup", "memset_explicit", "memccpy",
    "strtok", "strpbrk", "strspn", "strcspn",
    # rt_libc.c - ctype
    "isspace", "isdigit", "isalpha", "isalnum", "isxdigit", "isupper",
    "islower", "isprint", "isgraph", "ispunct", "iscntrl", "toupper",
    "tolower",
    # rt_libc.c - conversion / sort / control
    "atoi", "strtol", "strtoul", "abs", "labs", "qsort", "exit", "abort",
    "rt_init", "rt_fini", "__rt_errno_location",
    # rt_libc.c - C23 <stdlib.h> additions (M11a)
    "strtoll", "strtoull", "strtod", "strtof", "llabs",
    "div", "ldiv", "lldiv", "bsearch", "atexit", "memalignment",
    "rt_run_atexit",
    # rt_libc.c - 64-bit compiler helpers
    "__udivmoddi4", "__udivdi3", "__umoddi3", "__divdi3", "__moddi3",
    "__divmoddi4", "__ashldi3", "__ashrdi3", "__lshrdi3",
    # rt_bitint.c - ISO C23 `_BitInt(N)` multi-word helpers (M10c)
    "__bi_norm", "__bi_from_i64", "__bi_from_f64", "__bi_from_bi",
    "__bi_add", "__bi_sub", "__bi_neg", "__bi_mul", "__bi_divmod",
    "__bi_and", "__bi_or", "__bi_xor", "__bi_not",
    "__bi_shl", "__bi_shr", "__bi_cmp", "__bi_is_zero",
    # rt_bitint.c - ISO C23 <stdckdint.h> exact checked arithmetic (M10d)
    "__ckd_op",
    # rt_stdio.c - formatted output
    "vsnprintf", "snprintf", "vsprintf", "sprintf", "vprintf", "printf",
    "vfprintf", "fprintf", "puts", "putchar", "getchar",
    # rt_stdio.c - formatted input (M11a)
    "vsscanf", "sscanf", "vfscanf", "fscanf", "scanf",
    # rt_stdio.c - streams
    "rt_stdin", "rt_stdout", "rt_stderr", "stdin", "stdout", "stderr",
    "fopen", "fclose", "fread", "fwrite", "fgetc", "getc", "fgets",
    "fputc", "putc", "fputs", "fseek", "ftell", "fflush",
    "feof", "ferror", "clearerr", "fileno",
    # rt_stdio.c - POSIX I/O
    "open", "close", "read", "write", "lseek", "unlink",
    # rt_minios.c
    "minios_ticks_ms", "minios_sleep_ms", "minios_spawn", "minios_spawn_args",
    "minios_wait",
    "minios_serial_write", "minios_serial_read", "minios_beep",
    "minios_sync", "minios_getchar_nb",
    "minios_canvas_open", "minios_canvas_close", "minios_canvas_clear",
    "minios_canvas_pixel", "minios_canvas_rect", "minios_canvas_line",
    "minios_canvas_box", "minios_canvas_circle", "minios_canvas_text",
    "minios_canvas_batch", "minios_canvas_present", "minios_canvas_event",
    "minios_canvas_size",
    "minios_win_create_ex", "minios_win_destroy", "minios_win_focus",
    "minios_win_close", "minios_win_hide", "minios_win_show",
    "minios_win_get_info", "minios_win_wait_any",
    "minios_canvas_bind",
    "minios_yield", "minios_abi_version", "minios_getpid",
    "minios_get_console", "minios_kill", "minios_stop", "minios_cont",
    "minios_reboot", "minios_halt", "minios_shutdown", "minios_theme", "minios_get_theme", "minios_open_win",
    "minios_new_console", "minios_console_size", "minios_kdiag", "minios_rtc_get",
    "minios_spawn_ex", "minios_stat",
    "minios_readdir", "minios_mkdir", "minios_rmdir",
    "minios_readdir_path", "minios_disk_info", "minios_sysinfo", "minios_task_list", "minios_pipe",
    "minios_poll_ctrl_c", "minios_canvas_blit", "minios_canvas_blit32", "minios_canvas_capture", "minios_canvas_capture_state", "minios_canvas_config", "minios_canvas_set_title", "minios_clip_set", "minios_clip_get",
    "minios_screen_size",
    # rt_math.c - x87 hardware libm subset (M6f)
    "fabs", "fabsf", "copysign", "copysignf",
    "sqrt", "sqrtf",
    "floor", "floorf", "ceil", "ceilf", "trunc", "truncf",
    "round", "roundf",
    "fmod", "fmodf", "ldexp", "ldexpf", "frexp", "frexpf",
    "sin", "sinf", "cos", "cosf", "tan", "tanf",
    "atan", "atanf", "atan2", "atan2f", "asin", "asinf",
    "acos", "acosf",
    "exp", "expf", "exp2", "exp2f",
    "log", "logf", "log2", "log2f", "log10", "log10f",
    "pow", "powf",
    "hypot", "hypotf", "sinh", "sinhf", "cosh", "coshf",
    "tanh", "tanhf",
    "__rt_isnan", "__rt_isinf", "__rt_isfinite", "__rt_signbit",
    # rt_setjmp.asm - ISO C23 <setjmp.h> (M11b)
    "setjmp", "longjmp",
    # rt_time.c - ISO C23 <time.h> (M11b)
    "clock", "time", "timespec_get", "difftime",
    "gmtime_r", "gmtime", "localtime_r", "localtime",
    "mktime", "timegm", "strftime", "asctime", "ctime",
    # rt_signal.c - ISO C23 <signal.h> (M11b)
    "signal", "raise",
    # rt_libc.c - ISO C23 <inttypes.h> (M15b)
    "imaxabs", "imaxdiv", "strtoimax", "strtoumax",
    # rt_libc.c - ISO C23 <locale.h> (M15b)
    "setlocale", "localeconv",
    # rt_libc.c - ISO C23 <wctype.h> (M15b)
    "iswalnum", "iswalpha", "iswblank", "iswcntrl", "iswdigit", "iswgraph",
    "iswlower", "iswprint", "iswpunct", "iswspace", "iswupper", "iswxdigit",
    "wctype", "iswctype", "towlower", "towupper", "wctrans", "towctrans",
    # rt_fenv.c - real x87 <fenv.h> and FLT_ROUNDS (M15b)
    "feclearexcept", "fetestexcept", "feraiseexcept", "fesetexcept",
    "fegetexceptflag", "fesetexceptflag", "fetestexceptflag",
    "fegetround", "fesetround", "__rt_flt_rounds",
    "fegetenv", "feholdexcept", "fesetenv", "feupdateenv",
    "fegetmode", "fesetmode",
    # rt_libc.c - ISO C23 <ctype.h>/<string.h> gaps (M15c)
    "isblank", "strerror", "strcoll", "strxfrm",
    # rt_libc.c - ISO C23 <stdlib.h> updates (M15c)
    "rand", "srand", "atof", "atol", "atoll", "strtold",
    "_Exit", "at_quick_exit", "quick_exit", "call_once", "getenv", "system",
    "mblen", "mbtowc", "wctomb", "mbstowcs", "wcstombs",
    # rt_malloc.c - ISO C23 aligned/sized allocation (M15c)
    "aligned_alloc", "free_sized", "free_aligned_sized",
    # rt_stdio.c - ISO C23 stream/position/perror additions (M15c)
    "ungetc", "rewind", "fgetpos", "fsetpos", "perror", "remove", "rename",
    "freopen", "setbuf", "setvbuf", "vscanf",
    # rt_time.c - ISO C23 timespec_getres (M15c)
    "timespec_getres",
    # rt_libc.c - ISO C23 <uchar.h> UTF-8/16/32 conversions (M15c)
    "mbrtoc8", "c8rtomb", "mbrtoc16", "c16rtomb", "mbrtoc32", "c32rtomb",
    # rt_libc.c - ISO C23 <wchar.h> wide strings/memory (M15c)
    "wcslen", "wcscpy", "wcsncpy", "wcscat", "wcsncat", "wcscmp", "wcsncmp",
    "wcschr", "wcsrchr", "wcsstr", "wcspbrk", "wcsspn", "wcscspn",
    "wmemcpy", "wmemmove", "wmemset", "wmemcmp", "wmemchr",
    # rt_math.c - ISO C23 <math.h> remaining functions (M15c)
    "fmin", "fminf", "fmax", "fmaxf", "fdim", "fdimf", "fma", "fmaf",
    "cbrt", "cbrtf", "expm1", "expm1f", "log1p", "log1pf",
    "asinh", "asinhf", "acosh", "acoshf", "atanh", "atanhf",
    "remainder", "remainderf", "rint", "rintf", "nearbyint", "nearbyintf",
    "lrint", "lrintf", "llrint", "llrintf", "lround", "lroundf",
    "llround", "llroundf", "scalbn", "scalbnf", "__rt_fpclassify",
    # rt_complex.c - ISO C23 <complex.h> (M15d)
    "creal", "crealf", "cimag", "cimagf", "cabs", "cabsf", "carg", "cargf",
    "conj", "conjf", "cproj", "cprojf",
    "cexp", "cexpf", "clog", "clogf", "csqrt", "csqrtf",
    "cpow", "cpowf", "csin", "csinf", "ccos", "ccosf", "ctan", "ctanf",
    "csinh", "csinhf", "ccosh", "ccoshf", "ctanh", "ctanhf",
    "casin", "casinf", "cacos", "cacosf", "catan", "catanf",
    "casinh", "casinhf", "cacosh", "cacoshf", "catanh", "catanhf",
    # rt_complex.c - code-generator multiply/divide helpers (M15d)
    "__rt_cmul_d", "__rt_cdiv_d", "__rt_cmul_f", "__rt_cdiv_f",
]

# M20: symbols exported by the `--slim` runtime profile.  Keep this list in
# sync with rt/rt_slim_libc.c; --undefined keeps every entry alive through
# --gc-sections.
SLIM_PUBLIC_FUNCTIONS = [
    # rt_malloc.c
    "malloc", "calloc", "realloc", "free",
    # rt_slim_libc.c - string / memory
    "memcpy", "memmove", "memset", "memcmp", "memchr",
    "strlen", "strnlen", "strcmp", "strncmp", "strcpy", "strncpy",
    "strcat", "strncat", "strchr", "strrchr", "strstr", "strdup",
    # rt_slim_libc.c - ctype
    "isdigit", "isxdigit", "isalpha", "isalnum", "isspace", "isprint",
    "isupper", "islower", "toupper", "tolower",
    # rt_slim_libc.c - conversion / sort
    "atoi", "atol", "strtol", "strtoul", "abs", "labs", "qsort",
    # rt_slim_libc.c - formatted output
    "printf", "vprintf", "snprintf", "vsnprintf", "sprintf", "vfprintf",
    "fprintf", "puts", "putchar", "getchar", "fputs", "fputc",
    # rt_slim_libc.c - streams
    "rt_stdin", "rt_stdout", "rt_stderr", "stdin", "stdout", "stderr",
    "fopen", "fclose", "fread", "fwrite", "fseek", "ftell",
    "feof", "ferror", "fflush", "fgets",
    # rt_slim_libc.c - POSIX I/O
    "open", "close", "read", "write", "lseek", "unlink", "remove", "rename",
    # rt_slim_libc.c - lifecycle
    "rt_init", "rt_fini", "__rt_errno_location", "__rt_errno",
    "exit", "_Exit", "abort",
    # rt_slim_libc.c - 64-bit compiler helpers
    "__udivdi3", "__umoddi3", "__divdi3", "__moddi3",
    "__ashldi3", "__lshrdi3", "__ashrdi3",
    # rt_minios.c - MiniOS canvas / task API
    "minios_ticks_ms", "minios_sleep_ms", "minios_spawn",
    "minios_spawn_args", "minios_wait",
    "minios_serial_write", "minios_serial_read", "minios_beep",
    "minios_sync", "minios_getchar_nb",
    "minios_canvas_open", "minios_canvas_close", "minios_canvas_clear",
    "minios_canvas_pixel", "minios_canvas_rect", "minios_canvas_line",
    "minios_canvas_box", "minios_canvas_circle", "minios_canvas_text",
    "minios_canvas_batch", "minios_canvas_present", "minios_canvas_event",
    "minios_canvas_size",
    "minios_win_create_ex", "minios_win_destroy", "minios_win_focus",
    "minios_win_close", "minios_win_hide", "minios_win_show",
    "minios_win_get_info", "minios_win_wait_any",
    "minios_canvas_bind",
    "minios_yield", "minios_abi_version", "minios_getpid",
    "minios_get_console", "minios_kill", "minios_stop", "minios_cont",
    "minios_reboot", "minios_halt", "minios_shutdown", "minios_theme", "minios_get_theme", "minios_open_win",
    "minios_new_console", "minios_console_size", "minios_kdiag", "minios_rtc_get",
    "minios_spawn_ex", "minios_stat",
    "minios_readdir", "minios_mkdir", "minios_rmdir",
    "minios_readdir_path", "minios_disk_info", "minios_sysinfo", "minios_task_list", "minios_pipe",
    "minios_poll_ctrl_c", "minios_canvas_blit", "minios_canvas_blit32", "minios_canvas_capture", "minios_canvas_capture_state", "minios_canvas_config", "minios_canvas_set_title", "minios_clip_set", "minios_clip_get",
    "minios_screen_size",
]

RT_CFLAGS = [
    "--target=i386-unknown-none-elf",
    "-m32",
    "-march=i586",
    "-Oz",
    "-std=c11",
    "-ffreestanding",
    "-fno-builtin",
    "-fno-zero-initialized-in-bss",
    "-fno-pic",
    "-fno-pie",
    "-fno-stack-protector",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-ffunction-sections",
    "-fdata-sections",
    "-mno-sse",
    "-mno-mmx",
    "-m80387",
    "-Wall",
    "-Wextra",
    "-Werror",
    f"-I{RT_INCLUDE}",
    f"-I{RT}",
]

# M20 `--slim` profile flags: same freestanding i386 ABI, but -Oz + -Werror so
# the slim blob is tiny and the warning gate is enforced.
SLIM_CFLAGS = [
    "--target=i386-unknown-none-elf",
    "-m32",
    "-march=i586",
    "-Oz",
    "-std=c11",
    "-ffreestanding",
    "-fno-builtin",
    "-fno-zero-initialized-in-bss",
    "-fno-pic",
    "-fno-pie",
    "-fno-stack-protector",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-ffunction-sections",
    "-fdata-sections",
    "-mno-sse",
    "-mno-mmx",
    "-m80387",
    "-Wall",
    "-Wextra",
    "-Werror",
    f"-I{RT_INCLUDE}",
    f"-I{RT}",
]

RT_SLIM_MAX_BYTES = 16384
RT_SLIM_TARGET_BYTES = 12288


# Cross-platform tool discovery (M19d).  `$NASM` / `$CLANG` / `$LD_LLD` /
# `$OBJDUMP` / `$OBJCOPY` always win, then PATH, then these fallbacks.
TOOL_ENV = {
    "nasm": "NASM",
    "clang": "CLANG",
    "ld.lld": "LD_LLD",
    "ld.lld.exe": "LD_LLD",
    "objdump": "OBJDUMP",
    "objcopy": "OBJCOPY",
}
MSYS_CANDIDATES = [
    Path("C:/msys64/ucrt64/bin"),
    Path("C:/msys64/usr/bin"),
]


def tool_paths(*names: str) -> list[Path]:
    """MSYS2 + Linux install locations searched after PATH."""
    paths: list[Path] = [ROOT / "tools" / "nasm-2.16.03" / "nasm.exe"]
    for directory in MSYS_CANDIDATES:
        for name in names:
            paths.append(directory / (name + EXE_SUFFIX))
    for directory in (Path("/usr/bin"), Path("/usr/local/bin")):
        for name in names:
            paths.append(directory / name)
    return paths


NASM_PATHS = tool_paths("nasm")
CLANG_PATHS = tool_paths("clang")
LD_PATHS = tool_paths("ld.lld")
OBJDUMP_PATHS = tool_paths("objdump")
OBJCOPY_PATHS = tool_paths("objcopy")


def find_tool(names: list[str], extra: list[Path]) -> str:
    """Locate a tool: $ENV override, PATH, then the given fallback paths."""
    for name in names:
        override = os.environ.get(TOOL_ENV.get(name, name.upper()))
        if not override:
            continue
        candidate = Path(override)
        if candidate.is_file():
            return str(candidate)
        found = shutil.which(override)
        if found:
            return found
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    for path in extra:
        if path.exists():
            return str(path)
    raise SystemExit(f"tool not found: {names} / {extra}")


def run(args: list[str]) -> None:
    subprocess.run(args, check=True)


def compiler_sources() -> list[Path]:
    """Every src/*.c file, with required backends verified present."""
    sources = sorted(SRC.glob("*.c"))
    missing = [name for name in CODEGEN_SOURCES
               if not (SRC / name).exists()]
    if missing:
        raise SystemExit(
            "[minicc] missing code generator source(s): " + ", ".join(missing))
    return sources


def runtime_c_sources() -> list[Path]:
    """Registered full-runtime rt/*.c sources (RT_SRCS only).

    M20: this is deliberately explicit instead of globbing the directory so
    rt_slim_libc.c can never leak into rt_blob.bin / CC.BIN, where it would
    duplicate symbols with rt_libc.c and rt_stdio.c.
    """
    listed = [RT / name for name in RT_SRCS]
    missing = [str(p.relative_to(ROOT)) for p in listed if not p.exists()]
    if missing:
        raise SystemExit(
            "[minicc] missing runtime source(s): " + ", ".join(missing))
    return listed


def slim_runtime_c_sources() -> list[Path]:
    """Registered rt/*.c sources for the `--slim` runtime."""
    listed = [RT / name for name in RT_SLIM_SRCS]
    missing = [str(p.relative_to(ROOT)) for p in listed if not p.exists()]
    if missing:
        raise SystemExit(
            "[minicc] missing slim runtime source(s): " + ", ".join(missing))
    return listed


def assemble_runtime_objects(nasm: str, prefix: str, blob_mode: bool,
                             asm_srcs: list[str] | None = None) -> list[Path]:
    """Assemble every requested hand-written NASM runtime module."""
    if asm_srcs is None:
        asm_srcs = RT_ASM_SRCS
    objects: list[Path] = []
    for name in asm_srcs:
        src = RT / name
        if not src.exists():
            raise SystemExit(f"[minicc] missing runtime assembly: {src}")
        obj = BUILD / f"{prefix}_{Path(name).stem}.o"
        cmd = [nasm, "-f", "elf32"]
        if blob_mode and name == "rt_start.asm":
            cmd.append("-DRT_BLOB_MODE")
        cmd += ["-o", str(obj), str(src)]
        run(cmd)
        objects.append(obj)
    return objects


def clean() -> None:
    for path in (BUILD, GEN):
        if path.exists():
            shutil.rmtree(path)
    print("[minicc] cleaned build/ and gen/")


def parse_symbols(objdump: str, elf: Path) -> dict[str, int]:
    """Return global defined symbols in the runtime image."""
    text = subprocess.check_output([objdump, "-t", str(elf)], text=True)
    symbols: dict[str, int] = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) < 5:
            continue
        if not re.fullmatch(r"[0-9a-fA-F]+", parts[0]):
            continue
        try:
            addr = int(parts[0], 16)
        except ValueError:
            continue
        # objdump -t: addr flags type section size name; linker-script
        # symbols may omit the type column, so always take the last token.
        flags = parts[1]
        stype = parts[2]
        section = parts[3]
        name = parts[-1]
        if "g" not in flags and "G" not in flags:
            continue
        if section in ("*UND*", "*ABS*", "ABS", "UND"):
            continue
        if stype not in ("F", "O"):
            continue
        if not (RT_BASE <= addr < RT_BASE + 0x80000):
            continue
        symbols[name] = addr
    return symbols


def build_runtime() -> tuple[int, int]:
    nasm = find_tool(["nasm"], NASM_PATHS)
    clang = find_tool(["clang"], CLANG_PATHS)
    ld = find_tool(["ld.lld", "ld.lld.exe"], LD_PATHS)
    objdump = find_tool(["objdump"], OBJDUMP_PATHS)
    objcopy = find_tool(["objcopy"], OBJCOPY_PATHS)

    BUILD.mkdir(parents=True, exist_ok=True)
    GEN.mkdir(parents=True, exist_ok=True)

    objects = assemble_runtime_objects(nasm, "rt", blob_mode=True)
    for src in runtime_c_sources():
        obj = BUILD / f"obj_{src.stem}.o"
        print(f"[minicc] clang {src.name}")
        run([clang, *RT_CFLAGS, "-c", str(src), "-o", str(obj)])
        objects.append(obj)

    print("[minicc] linking rt_blob.elf")
    link_cmd = [
        ld,
        "-m", "elf_i386",
        "--gc-sections",
        "-T", str(RT / "rt_linker.ld"),
        "-o", str(RT_ELF),
    ]
    for name in PUBLIC_FUNCTIONS:
        link_cmd.append(f"--undefined={name}")
    link_cmd.extend(str(o) for o in objects)
    run(link_cmd)

    run([objcopy, "-O", "binary", str(RT_ELF), str(RT_BIN)])
    raw = RT_BIN.read_bytes()

    if len(raw) < 32 or raw[:4] != b"UMP1":
        raise SystemExit("[minicc] rt_blob.bin has no valid UMP1 header")

    entry_off, image_size, bss_size, heap_size, ro_size = struct.unpack_from(
        "<IIIII", raw, 4
    )
    user_main, magic = struct.unpack_from("<II", raw, 24)

    if image_size < 32:
        raise SystemExit(f"[minicc] bad image_size {image_size}")
    if len(raw) > image_size:
        raw = raw[:image_size]
    elif len(raw) < image_size:
        raw += bytes(image_size - len(raw))
    if bss_size != 0:
        raise SystemExit(f"[minicc] rt_blob must have zero BSS, got {bss_size}")
    if ro_size != 0:
        raise SystemExit(f"[minicc] rt_blob ro_size must be 0, got {ro_size}")
    if magic != RT_MAGIC:
        raise SystemExit(f"[minicc] bad rt_magic 0x{magic:08x}")
    if entry_off < 32 or entry_off >= image_size:
        raise SystemExit(f"[minicc] bad entry_offset {entry_off}")
    if user_main != 0:
        raise SystemExit("[minicc] blob-mode user_main slot must start as 0")
    if heap_size == 0:
        raise SystemExit("[minicc] heap_size hint must be non-zero")

    if len(raw) > RT_MAX_BYTES:
        raise SystemExit(
            f"[minicc] rt_blob.bin is {len(raw)} bytes, limit {RT_MAX_BYTES}"
        )

    RT_BIN.write_bytes(raw)

    symbols = parse_symbols(objdump, RT_ELF)
    missing = [name for name in PUBLIC_FUNCTIONS if name not in symbols]
    if missing:
        raise SystemExit(
            "[minicc] exported symbols stripped or missing: " + ", ".join(missing)
        )

    exports = sorted((name, symbols[name]) for name in PUBLIC_FUNCTIONS)
    slim_raw, slim_exports = build_slim_blob(nasm, clang, ld, objdump, objcopy)
    write_embed(exports, raw, slim_exports, slim_raw)
    print(f"[minicc] rt_blob.bin {len(raw):,} B "
          f"({len(exports)} exports), rt_slim_blob.bin {len(slim_raw):,} B "
          f"({len(slim_exports)} exports)")
    return len(raw), len(exports)


def build_slim_blob(nasm: str, clang: str, ld: str, objdump: str,
                    objcopy: str) -> tuple[bytes, list[tuple[str, int]]]:
    """M20: link the small `--slim` runtime blob (rt_slim_blob.bin)."""
    objects = assemble_runtime_objects(nasm, "rts", blob_mode=True,
                                       asm_srcs=RT_SLIM_ASM_SRCS)
    for src in slim_runtime_c_sources():
        obj = BUILD / f"slim_obj_{src.stem}.o"
        print(f"[minicc] clang --slim {src.name}")
        run([clang, *SLIM_CFLAGS, "-c", str(src), "-o", str(obj)])
        objects.append(obj)

    print("[minicc] linking rt_slim_blob.elf")
    link_cmd = [
        ld,
        "-m", "elf_i386",
        "--gc-sections",
        "-T", str(RT / "rt_linker.ld"),
        "-o", str(RT_SLIM_ELF),
    ]
    for name in SLIM_PUBLIC_FUNCTIONS:
        link_cmd.append(f"--undefined={name}")
    link_cmd.extend(str(o) for o in objects)
    run(link_cmd)

    run([objcopy, "-O", "binary", str(RT_SLIM_ELF), str(RT_SLIM_BIN)])
    raw = RT_SLIM_BIN.read_bytes()

    if len(raw) < 32 or raw[:4] != b"UMP1":
        raise SystemExit("[minicc] rt_slim_blob.bin has no valid UMP1 header")

    entry_off, image_size, bss_size, heap_size, ro_size = struct.unpack_from(
        "<IIIII", raw, 4
    )
    user_main, magic = struct.unpack_from("<II", raw, 24)

    if image_size < 32:
        raise SystemExit(f"[minicc] slim: bad image_size {image_size}")
    if len(raw) > image_size:
        raw = raw[:image_size]
    elif len(raw) < image_size:
        raw += bytes(image_size - len(raw))
    if bss_size != 0:
        raise SystemExit(
            f"[minicc] rt_slim_blob must have zero BSS, got {bss_size}")
    if ro_size != 0:
        raise SystemExit(
            f"[minicc] rt_slim_blob ro_size must be 0, got {ro_size}")
    if magic != RT_MAGIC:
        raise SystemExit(f"[minicc] slim: bad rt_magic 0x{magic:08x}")
    if entry_off < 32 or entry_off >= image_size:
        raise SystemExit(f"[minicc] slim: bad entry_offset {entry_off}")
    if user_main != 0:
        raise SystemExit("[minicc] slim: user_main slot must start as 0")
    if heap_size == 0:
        raise SystemExit("[minicc] slim: heap_size hint must be non-zero")
    if len(raw) > RT_SLIM_MAX_BYTES:
        raise SystemExit(
            f"[minicc] rt_slim_blob.bin is {len(raw)} bytes, hard cap "
            f"{RT_SLIM_MAX_BYTES}")
    if len(raw) > RT_SLIM_TARGET_BYTES:
        print(f"[minicc] WARNING: rt_slim_blob.bin {len(raw)} B exceeds the "
              f"{RT_SLIM_TARGET_BYTES} B target (hard cap {RT_SLIM_MAX_BYTES})")

    RT_SLIM_BIN.write_bytes(raw)

    symbols = parse_symbols(objdump, RT_SLIM_ELF)
    missing = [name for name in SLIM_PUBLIC_FUNCTIONS if name not in symbols]
    if missing:
        raise SystemExit(
            "[minicc] slim exported symbols stripped or missing: "
            + ", ".join(missing))

    exports = sorted((name, symbols[name]) for name in SLIM_PUBLIC_FUNCTIONS)
    return raw, exports


def ensure_runtime() -> None:
    """Make sure build/rt_blob.bin and gen/rt_embed.h are current."""
    if runtime_is_stale():
        print("[minicc] runtime blob/rt_embed.h stale or missing; rebuilding")
        size, count = build_runtime()
        print(f"[minicc] rt_blob.bin: {size} bytes, {count} exported symbols")
    else:
        print("[minicc] rt_embed.h is up to date")


def validate_ump1(raw: bytes, label: str) -> tuple[int, int, int, int, int]:
    """Validate a direct-link UMP1 image and return header fields."""
    if len(raw) < 32 or raw[:4] != b"UMP1":
        raise SystemExit(f"[minicc] {label} has no valid UMP1 header")
    entry_off, image_size, bss_size, heap_size, ro_size = struct.unpack_from(
        "<IIIII", raw, 4
    )
    if entry_off < 32 or entry_off >= image_size:
        raise SystemExit(f"[minicc] {label}: bad entry_offset {entry_off}")
    if ro_size != 0:
        raise SystemExit(f"[minicc] {label}: ro_size must be 0, got {ro_size}")
    if image_size + bss_size > UMP1_MAX_TOTAL:
        raise SystemExit(
            f"[minicc] {label}: image+bss {image_size + bss_size} exceeds "
            f"0x{UMP1_MAX_TOTAL:x}"
        )
    if heap_size == 0:
        raise SystemExit(f"[minicc] {label}: heap_size hint must be non-zero")
    return entry_off, image_size, bss_size, heap_size, ro_size


def build_cc(stage_to_c_build: bool = False) -> Path:
    """Milestone M5: cross-compile the in-guest self-hosted CC.BIN."""
    nasm = find_tool(["nasm"], NASM_PATHS)
    clang = find_tool(["clang"], CLANG_PATHS)
    ld = find_tool(["ld.lld", "ld.lld.exe"], LD_PATHS)
    objcopy = find_tool(["objcopy"], OBJCOPY_PATHS)

    ensure_runtime()
    BUILD.mkdir(parents=True, exist_ok=True)
    GEN.mkdir(parents=True, exist_ok=True)

    sources = runtime_c_sources() + compiler_sources()
    if not sources:
        raise SystemExit("[minicc] no runtime/compiler sources for CC.BIN")

    cflags = CC_CFLAGS + [
        f"-I{RT_INCLUDE}",
        f"-I{RT}",
        f"-I{SRC}",
        f"-I{GEN}",
    ]
    objects = assemble_runtime_objects(nasm, "cc", blob_mode=False)
    for src in sources:
        obj = BUILD / f"cc_obj_{src.parent.name}_{src.stem}.o"
        print(f"[minicc] cc clang {src.relative_to(MINICC)}")
        run([clang, *cflags, "-c", str(src), "-o", str(obj)])
        objects.append(obj)

    print("[minicc] linking cc.elf")
    run([
        ld,
        "-m", "elf_i386",
        "--gc-sections",
        "--icf=all",
        "-T", str(RT / "cc_linker.ld"),
        "-o", str(CC_ELF),
        *map(str, objects),
    ])

    run([objcopy, "-O", "binary", str(CC_ELF), str(CC_BIN)])
    raw = CC_BIN.read_bytes()
    entry_off, image_size, bss_size, _heap, _ro = validate_ump1(raw, "CC.BIN")

    # objcopy stops at the last section's file content, which can be a few
    # alignment bytes short of __image_end.  The kernel insists on
    # image_size <= file size, so pad the file to the exact header size.
    if len(raw) > image_size:
        raw = raw[:image_size]
    elif len(raw) < image_size:
        raw += bytes(image_size - len(raw))
    if len(raw) > CC_MAX_BYTES:
        raise SystemExit(
            f"[minicc] CC.BIN is {len(raw)} bytes, limit {CC_MAX_BYTES}"
        )
    CC_BIN.write_bytes(raw)

    print(f"[minicc] CC.BIN: file={len(raw):,} bytes, "
          f"image_size={image_size:,}, bss_size={bss_size:,}, "
          f"entry_offset={entry_off}")

    if stage_to_c_build:
        CC_STAGE.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(CC_BIN, CC_STAGE)
        print(f"[minicc] staged {CC_STAGE.relative_to(ROOT)} "
              f"({CC_STAGE.stat().st_size:,} bytes)")
    return CC_BIN


def write_embed(exports: list[tuple[str, int]], blob: bytes,
                slim_exports: list[tuple[str, int]], slim_blob: bytes) -> None:
    lines: list[str] = []
    lines.append("/* Auto-generated by build_minicc.py --rt-only. */")
    lines.append("/* 100% original MIT runtime; do not edit by hand. */")
    lines.append("#ifndef MINICC_RT_EMBED_H")
    lines.append("#define MINICC_RT_EMBED_H")
    lines.append("")
    lines.append("typedef struct RtExport {")
    lines.append("    const char *name;")
    lines.append("    unsigned int addr;")
    lines.append("} RtExport;")
    lines.append("")
    lines.append("static const unsigned char rt_blob[] = {")
    for off in range(0, len(blob), 16):
        chunk = blob[off:off + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("static const RtExport rt_exports[] = {")
    for name, addr in exports:
        lines.append(f'    {{ "{name}", 0x{addr:08x}u }},')
    lines.append("};")
    lines.append("")
    lines.append("#define RT_BLOB_SIZE ((unsigned int)sizeof(rt_blob))")
    lines.append(f"#define RT_MAGIC 0x{RT_MAGIC:08x}u")
    lines.append(
        "#define RT_USER_BASE (0x00400000u + (unsigned int)sizeof(rt_blob))"
    )
    lines.append(
        "#define RT_EXPORT_COUNT "
        "((unsigned int)(sizeof(rt_exports) / sizeof(rt_exports[0])))"
    )
    lines.append("")
    lines.append("/* M20 `--slim` profile: integer/string-only lightweight runtime. */")
    lines.append("static const unsigned char rt_slim_blob[] = {")
    for off in range(0, len(slim_blob), 16):
        chunk = slim_blob[off:off + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("static const RtExport rt_slim_exports[] = {")
    for name, addr in slim_exports:
        lines.append(f'    {{ "{name}", 0x{addr:08x}u }},')
    lines.append("};")
    lines.append("")
    lines.append("#define RT_SLIM_BLOB_SIZE ((unsigned int)sizeof(rt_slim_blob))")
    lines.append(
        "#define RT_SLIM_EXPORT_COUNT "
        "((unsigned int)(sizeof(rt_slim_exports) / sizeof(rt_slim_exports[0])))"
    )
    lines.append("")
    lines.append("#endif /* MINICC_RT_EMBED_H */")
    lines.append("")
    RT_EMBED.write_text("\n".join(lines), encoding="ascii")


def runtime_is_stale() -> bool:
    if not RT_EMBED.exists() or not RT_BIN.exists() or not RT_SLIM_BIN.exists():
        return True
    try:
        if "RT_SLIM_BLOB_SIZE" not in RT_EMBED.read_text(encoding="ascii",
                                                         errors="replace"):
            return True
    except OSError:
        return True
    embed_mtime = RT_EMBED.stat().st_mtime
    for path in RT.rglob("*"):
        if path.is_file() and path.stat().st_mtime > embed_mtime:
            return True
    return False


def run_host_build() -> int:
    """Milestone M4: host compiler executable + freestanding warning gate."""
    clang = find_tool(["clang"], CLANG_PATHS)

    if runtime_is_stale():
        print("[minicc] runtime blob/rt_embed.h stale or missing; rebuilding")
        size, count = build_runtime()
        print(f"[minicc] rt_blob.bin: {size} bytes, {count} exported symbols")
    else:
        print("[minicc] rt_embed.h is up to date")

    BUILD.mkdir(parents=True, exist_ok=True)
    host_obj = BUILD / "host_objs"
    x86_obj = BUILD / "m4_i386"
    for path in (host_obj, x86_obj):
        if path.exists():
            shutil.rmtree(path)
        path.mkdir(parents=True, exist_ok=True)

    sources = compiler_sources()
    if not sources:
        raise SystemExit(f"[minicc] no compiler sources in {SRC}")

    print(f"[minicc] host compile: {len(sources)} source file(s)")
    objects: list[Path] = []
    for src in sources:
        obj = host_obj / f"{src.stem}.o"
        run([
            clang, *HOST_CFLAGS, f"-I{SRC}", "-c", str(src), "-o", str(obj),
        ])
        objects.append(obj)

    exe = BUILD / HOST_EXE_NAME
    print(f"[minicc] linking {exe.relative_to(ROOT)}")
    run([clang, *HOST_CFLAGS, f"-I{SRC}", *map(str, objects), "-o", str(exe)])

    print(f"[minicc] freestanding i386 zero-warning check: "
          f"{len(sources)} source file(s)")
    for src in sources:
        run([
            clang, *FREESTANDING_CFLAGS, f"-I{SRC}", "-c", str(src),
            "-o", str(x86_obj / f"{src.stem}.o"),
        ])

    print(f"[minicc] {HOST_EXE_NAME}: {exe.stat().st_size} bytes")
    print("[minicc] --host: host driver built; freestanding gate passed")
    return 0


def host_is_stale() -> bool:
    """True when minicc_host is missing or older than the compiler sources."""
    exe = BUILD / HOST_EXE_NAME
    if not exe.exists():
        return True
    newest = 0.0
    paths = list(SRC.glob("*.c")) + list(SRC.glob("*.h")) + [RT_EMBED]
    for path in paths:
        try:
            newest = max(newest, path.stat().st_mtime)
        except OSError:
            pass
    return exe.stat().st_mtime < newest


def build_host(force: bool = False) -> Path:
    """M4/M19d: return (building when needed) the host MiniCC executable."""
    exe = BUILD / HOST_EXE_NAME
    if not force and not host_is_stale():
        print(f"[minicc] {HOST_EXE_NAME} is up to date")
        return exe
    run_host_build()
    if not exe.exists():
        raise SystemExit(f"[minicc] host build did not produce {exe}")
    return exe


def _compiler_supports_san(cc: str, san_flags: list[str]) -> bool:
    import tempfile
    tmp = Path(tempfile.mkdtemp(prefix="minicc-sanprobe-"))
    try:
        src = tmp / "p.c"
        out = tmp / ("p" + EXE_SUFFIX)
        if any("fuzzer" in f for f in san_flags):
            src.write_text(
                "#include <stdint.h>\n#include <stddef.h>\n"
                "int LLVMFuzzerTestOneInput(const uint8_t *d, size_t s)"
                "{ (void)d; (void)s; return 0; }\n",
                encoding="ascii",
            )
        else:
            src.write_text("int main(void) { return 0; }\n", encoding="ascii")
        res = subprocess.run(
            [cc, *san_flags, str(src), "-o", str(out)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        return res.returncode == 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def run_host_san_build() -> Path:
    """Build ASan+UBSan-instrumented host compiler (build/minicc_host_san)."""
    if runtime_is_stale():
        print("[minicc] runtime blob/rt_embed.h stale or missing; rebuilding")
        build_runtime()
    BUILD.mkdir(parents=True, exist_ok=True)
    san_flags = [
        "-O1", "-g", "-fno-omit-frame-pointer",
        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
    ]
    cc = None
    for cand in ("clang", "gcc-14", "gcc"):
        p = shutil.which(cand)
        if p and _compiler_supports_san(p, san_flags):
            cc = p
            break
    if not cc:
        raise SystemExit("[minicc] no compiler with ASan+UBSan runtime found")

    sources = compiler_sources()
    exe = BUILD / ("minicc_host_san" + EXE_SUFFIX)
    obj_dir = BUILD / "host_san_objs"
    if obj_dir.exists():
        shutil.rmtree(obj_dir)
    obj_dir.mkdir(parents=True, exist_ok=True)

    print(f"[minicc] host-san ({Path(cc).name}) compile: {len(sources)} file(s)")
    objects: list[str] = []
    for src in sources:
        obj = obj_dir / f"{src.stem}.o"
        run([cc, *HOST_CFLAGS, *san_flags, f"-I{SRC}", "-c", str(src),
             "-o", str(obj)])
        objects.append(str(obj))
    run([cc, *HOST_CFLAGS, *san_flags, *objects, "-o", str(exe)])
    print(f"[minicc] {exe.name}: {exe.stat().st_size} bytes")
    return exe


def run_fuzz_target_build() -> Path:
    """Build libFuzzer + ASan + UBSan coverage-guided compiler fuzzer."""
    if runtime_is_stale():
        print("[minicc] runtime blob/rt_embed.h stale or missing; rebuilding")
        build_runtime()
    BUILD.mkdir(parents=True, exist_ok=True)
    clang = find_tool(["clang"], CLANG_PATHS)
    fuzz_flags = [
        "-O1", "-g", "-fno-omit-frame-pointer",
        "-fsanitize=fuzzer,address,undefined", "-fno-sanitize-recover=all",
    ]
    if not _compiler_supports_san(clang, fuzz_flags):
        raise SystemExit(
            "[minicc] clang libFuzzer runtime missing (install libclang-rt-18-dev)"
        )
    target_src = ROOT / "tools" / "fuzz_minicc_target.c"
    if not target_src.is_file():
        raise SystemExit(f"[minicc] missing fuzzer harness: {target_src}")
    sources = [SRC / name for name in FRONTEND_SOURCES]
    exe = BUILD / ("minicc_fuzz" + EXE_SUFFIX)
    obj_dir = BUILD / "fuzz_objs"
    if obj_dir.exists():
        shutil.rmtree(obj_dir)
    obj_dir.mkdir(parents=True, exist_ok=True)
    # Compile library sources with fuzzer-no-link so main/driver links cleanly.
    lib_flags = [
        "-O1", "-g", "-fno-omit-frame-pointer",
        "-fsanitize=fuzzer-no-link,address,undefined",
        "-fno-sanitize-recover=all",
    ]
    print(f"[minicc] libFuzzer build: {len(sources) + 1} source file(s)")
    objects: list[str] = []
    for src in sources:
        obj = obj_dir / f"{src.stem}.o"
        run([clang, *HOST_CFLAGS, *lib_flags, f"-I{SRC}", "-c", str(src),
             "-o", str(obj)])
        objects.append(str(obj))
    tgt_obj = obj_dir / "fuzz_minicc_target.o"
    run([clang, *HOST_CFLAGS, *lib_flags, f"-I{SRC}", "-c", str(target_src),
         "-o", str(tgt_obj)])
    objects.append(str(tgt_obj))
    run([clang, *HOST_CFLAGS, *fuzz_flags, *objects, "-o", str(exe)])
    print(f"[minicc] {exe.name}: {exe.stat().st_size} bytes")
    return exe


def run_frontend_tests() -> int:
    """Milestone M3: dual-compiler warning gate + host frontend test suite."""
    clang = find_tool(["clang"], CLANG_PATHS)

    BUILD.mkdir(parents=True, exist_ok=True)
    host_dir = BUILD / "fe_host"
    x86_dir = BUILD / "fe_i386"
    scratch = BUILD / "fe_scratch"
    for path in (host_dir, x86_dir, scratch):
        if path.exists():
            shutil.rmtree(path)
        path.mkdir(parents=True, exist_ok=True)

    sources = compiler_sources()
    if not sources:
        raise SystemExit(f"[minicc] no frontend sources in {SRC}")

    print(f"[minicc] host compile check: {len(sources)} source file(s)")
    for src in sources:
        run([
            clang, *HOST_CFLAGS, f"-I{SRC}", "-c", str(src),
            "-o", str(host_dir / f"{src.stem}.o"),
        ])

    print(f"[minicc] freestanding i386 compile check: {len(sources)} source file(s)")
    for src in sources:
        run([
            clang, *FREESTANDING_CFLAGS, "-c", str(src),
            "-o", str(x86_dir / f"{src.stem}.o"),
        ])

    frontend = [str(SRC / name) for name in FRONTEND_SOURCES]
    missing = [p for p in frontend if not Path(p).exists()]
    if missing:
        raise SystemExit("[minicc] missing frontend source(s): " + ", ".join(missing))

    exe = BUILD / FRONTEND_EXE_NAME
    print("[minicc] linking host frontend test")
    run([
        clang, *HOST_CFLAGS, f"-I{SRC}", str(FRONTEND_TEST), *frontend,
        "-o", str(exe),
    ])

    print("[minicc] running host frontend test suite", flush=True)
    sys.stdout.flush()
    result = subprocess.run([str(exe), str(scratch)], check=False)
    if result.returncode != 0:
        raise SystemExit(
            f"[minicc] frontend test FAILED (exit {result.returncode})"
        )

    print("\n[minicc] M3 source line counts")
    total = 0
    for path in FRONTEND_FILES_FOR_COUNT:
        if not path.exists():
            continue
        lines = len(path.read_text(encoding="utf-8", errors="replace").splitlines())
        total += lines
        print(f"  {lines:6d}  {path.relative_to(ROOT)}")
    print(f"  {total:6d}  total")

    print("[minicc] --test-frontend: host + freestanding zero-warning gate passed")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="MiniCC build driver")
    parser.add_argument("--rt-only", action="store_true",
                        help="build only the shared runtime blob + rt_embed.h")
    parser.add_argument("--test-frontend", action="store_true",
                        help="dual-compiler M3 frontend checks and host test suite")
    parser.add_argument("--host", action="store_true",
                        help="build build/minicc_host.exe (M4)")
    parser.add_argument("--host-san", action="store_true",
                        help="build ASan+UBSan build/minicc_host_san for fuzzing")
    parser.add_argument("--fuzz-target", action="store_true",
                        help="build libFuzzer+ASan+UBSan build/minicc_fuzz")
    parser.add_argument("--cc", action="store_true",
                        help="cross-compile the in-guest compiler (M5)")
    parser.add_argument("--stage", action="store_true",
                        help="build CC.BIN and copy it to build/cc_staged.bin")
    parser.add_argument("--clean", action="store_true",
                        help="remove build/ and gen/ first")
    args = parser.parse_args()

    if args.clean:
        clean()

    if args.test_frontend:
        if runtime_is_stale():
            print("[minicc] rt_embed.h missing/stale; building runtime first")
            build_runtime()
        return run_frontend_tests()

    if args.host:
        build_host(force=True)
        return 0

    if args.host_san:
        run_host_san_build()
        return 0

    if args.fuzz_target:
        run_fuzz_target_build()
        return 0

    if args.cc or args.stage:
        build_cc(stage_to_c_build=args.stage)
        return 0

    size, count = build_runtime()
    print(f"[minicc] rt_blob.bin: {size} bytes (limit {RT_MAX_BYTES}, "
          f"headroom {RT_MAX_BYTES - size})")
    print(f"[minicc] exported symbols: {count}")
    print(f"[minicc] generated {RT_EMBED.relative_to(ROOT)}")
    if not args.rt_only:
        # Default mode: runtime blob + the in-guest self-hosted compiler.
        build_cc(stage_to_c_build=False)
    return 0


if __name__ == "__main__":
    sys.exit(main())
