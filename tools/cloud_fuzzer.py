#!/usr/bin/env python3
# MIT License
#
# Copyright (c) 2026 henryborner
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

"""Cloud fuzzer for MiniCC (6-engine continuous differential & coverage fuzzer).

Runs up to six complementary hunts inside one total time budget:

1. ``csmith`` (Multi-profile Csmith C99) -- varies Csmith generator flags per
   seed (packed structs translated to ``__attribute__((packed))``, ``--float``,
   randomised complexity/depth/bitfields/unions/volatiles/paranoid) and diffs
   against ``gcc -m32`` + UBSan, plus UMP1/MEX1 emission checks.
2. ``csmith-c23`` (Deep Csmith -> C11/C17/C23 upgrader) -- upgrades packed and
   unpacked Csmith programs in-place and injects live C23 ``_BitInt`` /
   ``_Complex`` / ``_Atomic`` expressions inside Csmith's hot functions,
   diffed against ``gcc-16/14 -m32 -std=c23`` + UBSan.
3. ``c23`` (Compositional Random Modern-C AST & Type-Matrix Generator) --
   generates fresh type universes, packed & normal bit-fields with canary
   guards, arbitrary ``_BitInt(2..256)``, ``_Complex``, ``_Atomic`` (including
   float/double/forward-declared structs), 2D VLAs + VLA pointer arithmetic,
   recursive cross-type expressions, compound assignments with side-effecting
   lvalues, multi-term comma chains, ``setjmp``/``longjmp``, and compile-time
   ``constexpr``/``#if`` checks.
4. ``asm`` (Compositional Dual-Syntax Inline-ASM & ISA Encoding Differential) --
   both multi-instruction executable inline-asm (ALU chains, shifts, shld/shrd,
   cmov, mul/div, movzx/sx, SIB, "m", "A", x87 "t", ``asm goto`` + VLA,
   top-level ``.L*``) AND non-executable ISA objdump encoding differential
   (``lcall``, ``ljmp``, segment prefixes, system/lock/string insns) vs Clang.
5. ``fuzz`` (Coverage-Guided libFuzzer + ASan + UBSan) -- runs the in-process
   ``build/minicc_fuzz`` target over a persistent growing corpus across C,
   top-level asm, ``-O0``/``-O1``, AT&T/Intel, ELF32/UMP1/MEX1, and full/slim
   modes (falls back to a Python grammar/byte mutator if libFuzzer is absent).
6. ``rt`` (Host-Side MiniCC Runtime Differential) -- compiles MiniCC's own
   ``rt_math.c``, ``rt_complex.c``, ``rt_fenv.c``, ``rt_bitint.c``,
   ``rt_libc.c``, ``rt_stdio.c``, and ``rt_slim_libc.c`` into isolated i386
   ``.so`` libraries and fuzzes them directly against glibc + libm.
"""

from __future__ import annotations

import argparse
import collections
import hashlib
import os
import pathlib
import random
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

_TOOLS_DIR = str(pathlib.Path(__file__).resolve().parent)
if _TOOLS_DIR not in sys.path:
    sys.path.insert(0, _TOOLS_DIR)

import asm_fuzzer     # noqa: E402
import csmith_modern  # noqa: E402
import rt_fuzzer      # noqa: E402

CSMITH_INCLUDE = "/usr/include/csmith"
REF_RUN_TIMEOUT = 2.0
MINICC_RUN_TIMEOUT = 10.0
ASM_RUN_TIMEOUT = 3.0
COMPILE_TIMEOUT = 120
MAX_EMBED_BYTES = 4000
MAX_EMBED_FILES = 10
MAX_EMBED_TOTAL = 20000

ASM_FUNCS_PER_PROGRAM = 5
CSMITH_SHARE = 0.75
ALL_SHARES = (
    ("csmith", 0.14),
    ("csmith-c23", 0.20),
    ("c23", 0.26),
    ("asm", 0.12),
    ("fuzz", 0.18),
    ("rt", 0.10),
)
FAMILIES = ("csmith", "csmith-c23", "c23", "asm", "fuzz", "rt")
C23_MODES = ("all", "csmith-c23", "c23")
CSMITH_MODES = ("all", "both", "csmith", "csmith-c23")
ASM_MODES = ("all", "both", "asm")
FUZZ_MODES = ("all", "fuzz")
RT_MODES = ("all", "rt")

SAN_ENV_OVERRIDES = {
    "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1:halt_on_error=1:symbolize=1",
    "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1",
}

# Seed snippets for the coverage-guided libFuzzer / mutation engine covering
# adversarial frontend, preprocessor, consteval, bitint, atomic, and asm paths.
ADVERSARIAL_SEEDS = [
    b"\x00int main(void){return 0;}\n",
    b"\x01int a[0x40000000]; int main(void){return a[0];}\n",
    b"\x00int a[1 + (int)(1wb / 0wb)];\n",
    b"\x00#if (-9223372036854775807LL - 1LL) / -1LL\n#endif\nint main(void){return 0;}\n",
    b"\x01#define A B\n#define B A\nint x = A;\n",
    b"\x00int main(void){ int x = 1uu + 1lul; double d = 0xp1; return x + (int)d; }\n",
    b"\x04#include <stdio.h>\nint main(void){ printf(\"%d\\n\", 42); return 0; }\n",
    b"\x1c#include <stdio.h>\nint main(void){ puts(\"hi\"); return 0; }\n",
    b"\x00struct S; _Atomic struct S *p; struct S { int a, b; }; int x = sizeof(*p);\n",
    b"\x01// spliced \\\nint x = 1;\nint main(void){return 0;}\n",
    b"\x20.text\n.globl f\nf:\n  lcalll *(%eax)\n  movl %fs:4(%eax), %ecx\n  ret\n",
    b"\x22.text\n.globl f\nf:\n  call fword ptr [eax]\n  mov ecx, dword ptr fs:[eax+4]\n  ret\n",
    b"\x01unsigned _BitInt(128) g(unsigned _BitInt(128) *p){ (*p) <<= 65; return *p; }\n",
    b"\x05#include <complex.h>\nlong long f(double _Complex z){ return z; }\n",
    b"\x00int f(int n){ int a[n][n]; int (*p)[n] = &a[0]; return (*(p+1))[0]; }\n",
]


# --------------------------------------------------------------------------
# small helpers
# --------------------------------------------------------------------------
def log(message):
    print(message, flush=True)


def tail(text, limit=3000):
    return (text or "")[-limit:]


def run_quiet(cmd, timeout, cwd=None, extra_env=None):
    """Run a command and return CompletedProcess with text output."""
    env = None
    if extra_env:
        env = os.environ.copy()
        env.update(extra_env)
    return subprocess.run(
        [str(part) for part in cmd],
        cwd=str(cwd) if cwd else None,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        errors="replace",
        timeout=timeout,
    )


def sha_of_repo(path):
    """Best-effort git commit SHA for the report (never fatal)."""
    for env in ("GITHUB_SHA",):
        if os.environ.get(env):
            return os.environ[env][:12]
    try:
        out = run_quiet(["git", "-C", str(path), "rev-parse", "HEAD"],
                        timeout=20)
        if out.returncode == 0 and out.stdout.strip():
            return out.stdout.strip()[:12]
    except (OSError, subprocess.SubprocessError):
        pass
    return "unknown"


def slug(text, limit=70):
    """Collapse a failure message into a single readable table cell."""
    text = re.sub(r"\s+", " ", (text or "")).strip()
    text = text.replace("|", "/")
    return text[:limit]


def is_sanitizer_crash(returncode, output):
    if returncode < 0:
        return True
    if not output:
        return False
    return ("AddressSanitizer" in output or
            "UndefinedBehaviorSanitizer" in output or
            "runtime error:" in output or
            "SUMMARY: AddressSanitizer" in output)


def pick_csmith_flags(rng: random.Random) -> tuple[list[str], bool]:
    """Randomize Csmith generator flags per seed for broad + high-pressure coverage.

    Returns (flags, rewrite_packed).
    """
    extreme = rng.random() < 0.30
    if extreme:
        # High-pressure C99 profile (fast generation, heavy backend stress):
        # more funcs, deeper pointers/structs, 3D arrays, and inline functions.
        max_funcs = str(rng.choice((10, 12, 14)))
        max_depth = str(rng.choice((3, 4, 5)))
        max_expr = str(rng.choice((6, 8)))
        flags = [
            "--max-funcs", max_funcs,
            "--max-block-depth", max_depth,
            "--max-block-size", str(rng.choice((5, 6))),
            "--max-expr-complexity", max_expr,
            "--max-pointer-depth", str(rng.choice((3, 4))),
            "--max-array-dim", str(rng.choice((2, 3))),
            "--max-array-len-per-dim", str(rng.choice((5, 8))),
            "--max-struct-nested-level", str(rng.choice((3, 4))),
            "--max-struct-fields", str(rng.choice((10, 14, 16))),
        ]
        if rng.random() < 0.50:
            flags.append("--inline-function")
    else:
        max_funcs = str(rng.choice((4, 5, 6, 7, 8)))
        max_depth = str(rng.choice((2, 3, 4, 5)))
        max_expr = str(rng.choice((5, 6, 8, 9)))
        flags = [
            "--max-funcs", max_funcs,
            "--max-block-depth", max_depth,
            "--max-expr-complexity", max_expr,
        ]
        if rng.random() < 0.30:
            flags.extend(["--max-struct-fields", str(rng.choice((6, 10, 14)))])
        if rng.random() < 0.25:
            flags.append("--inline-function")
    # Enable --packed-struct on 40% of seeds (rewritten to __attribute__((packed)))!
    use_packed = rng.random() < 0.40
    flags.append("--packed-struct" if use_packed else "--no-packed-struct")
    # Enable --float on 15% of seeds (Csmith float has higher UBSan filter rate)
    if rng.random() < 0.15:
        flags.append("--float")
    if rng.random() < 0.25:
        flags.append("--paranoid")
    if rng.random() < 0.20:
        flags.append("--no-volatiles")
    return flags, use_packed


# --------------------------------------------------------------------------
# fuzzer
# --------------------------------------------------------------------------
class CloudFuzzer:
    def __init__(self, args):
        self.args = args
        self.repo_dir = pathlib.Path(__file__).resolve().parent.parent
        self.minicc = pathlib.Path(args.minicc).resolve()
        self.minicc_san = None
        if args.minicc_san:
            cand = pathlib.Path(args.minicc_san).resolve()
            if cand.is_file() and os.access(str(cand), os.X_OK):
                self.minicc_san = cand
        else:
            auto_san = self.minicc.parent / (self.minicc.stem + "_san" + self.minicc.suffix)
            if auto_san.is_file() and os.access(str(auto_san), os.X_OK):
                self.minicc_san = auto_san

        self.fuzz_bin = None
        if args.fuzz_bin:
            cand = pathlib.Path(args.fuzz_bin).resolve()
            if cand.is_file() and os.access(str(cand), os.X_OK):
                self.fuzz_bin = cand
        else:
            auto_fb = self.minicc.parent / ("minicc_fuzz" + self.minicc.suffix)
            if auto_fb.is_file() and os.access(str(auto_fb), os.X_OK):
                self.fuzz_bin = auto_fb

        self.corpus_dir = (pathlib.Path(args.corpus_dir).resolve()
                           if args.corpus_dir else None)
        self.bug_dir = pathlib.Path(args.bug_dir).resolve()
        self.gcc = shutil.which("gcc")
        self.gcc_c23 = None
        self.clang = shutil.which("clang")
        self.objdump = shutil.which("objdump")
        self.csmith = shutil.which("csmith")
        self.cvise = shutil.which("cvise")
        self.rt_dir = None
        self.rt_objs = []
        self.rt_harness = None

        self.lock = threading.Lock()
        self.stats = {
            "csmith": {"tested": 0, "filtered": 0, "valid": 0, "pass": 0,
                       "ump1": 0, "archived": 0, "dedup": 0},
            "csmith-c23": {"tested": 0, "filtered": 0, "valid": 0, "pass": 0,
                           "ump1": 0, "archived": 0, "dedup": 0},
            "c23": {"tested": 0, "filtered": 0, "valid": 0, "pass": 0,
                    "ump1": 0, "archived": 0, "dedup": 0},
            "asm": {"tested": 0, "pass": 0, "enc_pass": 0,
                    "archived": 0, "dedup": 0},
            "fuzz": {"tested": 0, "pass": 0, "cov": 0, "corpus": 0,
                     "archived": 0, "dedup": 0},
            "rt": {"tested": 0, "pass": 0, "archived": 0, "dedup": 0},
        }
        self.signatures = collections.Counter()
        self.samples = {}
        self.minimized = []
        self.started = time.time()
        self.last_report = [0.0]

    def _active_minicc(self):
        """Prefer sanitizer-instrumented minicc_host_san when available."""
        return self.minicc_san or self.minicc

    def _find_gcc_c23(self):
        """Find a 32-bit GCC with ISO C23 + UBSan support (e.g. gcc-16/14)."""
        raw = [
            os.environ.get("MINICC_C23_GCC"),
            shutil.which("gcc-16"),
            shutil.which("gcc-15"),
            shutil.which("gcc-14"),
            "/usr/bin/gcc-14",
            shutil.which("gcc"),
        ]
        seen = set()
        candidates = []
        for cand in raw:
            if not cand:
                continue
            resolved = shutil.which(cand) or cand
            if resolved in seen:
                continue
            if os.path.isfile(resolved) and os.access(resolved, os.X_OK):
                seen.add(resolved)
                candidates.append(resolved)

        probe_src = (
            "#include <stdbit.h>\n"
            "#include <stdckdint.h>\n"
            "int main(void) {\n"
            "    unsigned _BitInt(13) x = 1uwb;\n"
            "    unsigned int r = 0;\n"
            "    (void)ckd_add(&r, 1u, 2u);\n"
            "    return (int)x + (int)stdc_count_ones(r) - 3;\n"
            "}\n"
        )
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="minicc-c23probe-"))
        try:
            src = tmp / "probe.c"
            exe = tmp / "probe"
            src.write_text(probe_src, encoding="utf-8")
            for cand in candidates:
                try:
                    build = run_quiet(
                        [cand, "-m32", "-std=c23", "-O0", "-w",
                         "-fsanitize=undefined", "-fno-sanitize-recover=all",
                         str(src), "-lm", "-o", str(exe)],
                        timeout=60)
                    if build.returncode != 0:
                        continue
                    run = run_quiet([str(exe)], timeout=10)
                    if run.returncode == 0:
                        return cand
                except (OSError, subprocess.SubprocessError):
                    continue
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        return None

    def _build_c23_runtime(self):
        """Precompile MiniCC's native i386 C23 runtime objects once."""
        rt_sources = [
            self.repo_dir / "rt" / "rt_bitint.c",
            self.repo_dir / "rt" / "rt_complex.c",
        ]
        missing = [str(p) for p in rt_sources if not p.is_file()]
        if missing:
            return "Missing C23 runtime source(s): " + ", ".join(missing)
        self.rt_dir = self.repo_dir / "build" / "c23rt"
        if self.rt_dir.exists():
            shutil.rmtree(self.rt_dir, ignore_errors=True)
        self.rt_dir.mkdir(parents=True, exist_ok=True)
        objs = []
        for src in rt_sources:
            obj = self.rt_dir / (src.stem + ".o")
            try:
                out = run_quiet(
                    [self.clang, "-m32", "-O2", "-w", "-msse2",
                     "-mfpmath=sse", "-mstackrealign", "-c", str(src),
                     "-o", str(obj)],
                    timeout=60)
            except (OSError, subprocess.SubprocessError) as exc:
                return "Failed to compile %s: %r" % (src.name, exc)
            if out.returncode != 0:
                return ("Failed to compile %s:\n%s"
                        % (src.name, tail(out.stdout + out.stderr, 800)))
            objs.append(str(obj))
        # Also compile tiny __rt_isinf/__rt_isnan/__rt_isfinite/__rt_signbit
        # shims so MiniCC's built-in <math.h> classification macros link cleanly
        # against Linux glibc/libm in -c mode.
        pred_src = self.rt_dir / "rt_math_pred.c"
        pred_obj = self.rt_dir / "rt_math_pred.o"
        pred_src.write_text(
            "int __rt_isnan(double x) { return __builtin_isnan(x); }\n"
            "int __rt_isinf(double x) { return __builtin_isinf(x); }\n"
            "int __rt_isfinite(double x) { return __builtin_isfinite(x); }\n"
            "int __rt_signbit(double x) { return __builtin_signbit(x); }\n",
            encoding="utf-8",
        )
        try:
            pout = run_quiet(
                [self.clang, "-m32", "-O2", "-w", "-msse2", "-mfpmath=sse",
                 "-mstackrealign", "-c", str(pred_src), "-o", str(pred_obj)],
                timeout=60)
        except (OSError, subprocess.SubprocessError) as exc:
            return "Failed to compile rt_math_pred.c: %r" % (exc,)
        if pout.returncode != 0:
            return ("Failed to compile rt_math_pred.c:\n%s"
                    % tail(pout.stdout + pout.stderr, 800))
        objs.append(str(pred_obj))

        # Assemble MiniCC's own 24-byte rt_setjmp.asm so MiniCC's built-in
        # <setjmp.h> (`jmp_buf[6]`) matches ABI when linked on Linux x86!
        nasm = shutil.which("nasm")
        sj_src = self.repo_dir / "rt" / "rt_setjmp.asm"
        if nasm and sj_src.is_file():
            sj_obj = self.rt_dir / "rt_setjmp.o"
            try:
                sj_out = run_quiet(
                    [nasm, "-f", "elf32", str(sj_src), "-o", str(sj_obj)],
                    timeout=60)
                if sj_out.returncode == 0 and sj_obj.is_file():
                    objs.append(str(sj_obj))
            except (OSError, subprocess.SubprocessError):
                pass

        missing = [p for p in objs if not pathlib.Path(p).is_file()]
        if missing:
            return ("C23 runtime objects were not created: "
                    + ", ".join(missing))
        self.rt_objs = objs
        return None

    def _cleanup_runtime(self):
        if self.rt_dir:
            shutil.rmtree(self.rt_dir, ignore_errors=True)
            self.rt_dir = None
            self.rt_objs = []
        if self.rt_harness:
            self.rt_harness.cleanup()
            self.rt_harness = None

    # ---------------------------------------------------------------- setup
    def check_toolchain(self):
        """Fail loudly only when the environment itself cannot work."""
        problems = []
        active_cc = self._active_minicc()
        if not active_cc.is_file():
            problems.append("MiniCC binary not found: %s" % active_cc)
        elif not os.access(str(active_cc), os.X_OK):
            problems.append("MiniCC binary is not executable: %s" % active_cc)
        else:
            try:
                probe = active_cc.parent / "_minicc_probe_.c"
                probe.write_text("int main(void) { return 0; }\n",
                                 encoding="utf-8")
                try:
                    out = run_quiet([str(active_cc), "-O0", "-c", str(probe),
                                     "-o", str(probe.with_suffix(".o"))],
                                    timeout=60, extra_env=SAN_ENV_OVERRIDES)
                finally:
                    for path in (probe, probe.with_suffix(".o")):
                        try:
                            path.unlink()
                        except OSError:
                            pass
                if out.returncode != 0:
                    problems.append("MiniCC cannot compile a trivial file:\n"
                                    + tail(out.stdout + out.stderr, 800))
            except (OSError, subprocess.SubprocessError) as exc:
                problems.append("MiniCC failed to run: %r" % (exc,))

        if self.minicc_san:
            log("  san-cc : %s (ASan+UBSan active)" % self.minicc_san)
        if self.fuzz_bin:
            log("  libfuzz: %s (SanitizerCoverage+ASan+UBSan)" % self.fuzz_bin)

        if self.args.mode in CSMITH_MODES:
            if not self.csmith:
                problems.append("csmith not found in PATH")
        if self.args.mode in ("all", "both", "csmith", "asm", "rt"):
            if not self.gcc:
                problems.append("gcc not found in PATH")
        if self.args.mode in C23_MODES:
            self.gcc_c23 = self._find_gcc_c23()
            if not self.gcc_c23:
                problems.append(
                    "No 32-bit ISO C23 GCC oracle found (install gcc-14 and "
                    "gcc-14-multilib, or set MINICC_C23_GCC)")
            else:
                log("  c23-gcc: %s" % self.gcc_c23)
            if not self.clang:
                problems.append(
                    "clang not found in PATH (required to compile rt_complex.c)")
            else:
                rt_err = self._build_c23_runtime()
                if rt_err:
                    problems.append(rt_err)
            if not self.gcc and self.gcc_c23:
                self.gcc = self.gcc_c23
        if self.args.mode in ASM_MODES:
            if not self.clang:
                problems.append("clang not found in PATH")
            if not self.objdump:
                problems.append("objdump not found in PATH")
            if not self.gcc:
                problems.append("gcc not found in PATH")
        if self.args.mode in RT_MODES:
            # The rt driver is 32-bit C linked against glibc/libm.  Prefer the
            # system multilib GCC: the service-local GCC 16 wrapper emits
            # `.base64` for some constant pools, which the installed older
            # binutils `as` cannot assemble.
            rt_gcc = shutil.which("gcc-13") or self.gcc
            if not self.clang or not rt_gcc:
                problems.append("clang and gcc -m32 required for rt mode")
            else:
                self.rt_harness = rt_fuzzer.RuntimeDiffHarness(
                    self.repo_dir, self.clang, rt_gcc)
                rt_build_err = self.rt_harness.build()
                if rt_build_err:
                    log("[warn] rt differential harness disabled: %s"
                        % rt_build_err)
                    self.rt_harness = None
                    if self.args.mode == "rt":
                        problems.append(rt_build_err)

        if problems:
            self._cleanup_runtime()
            for line in problems:
                log("[fail] " + line)
            return False

        self.bug_dir.mkdir(parents=True, exist_ok=True)
        return True

    # ------------------------------------------------------------ archiving
    def _signature(self, kind, mode_token, text):
        for line in (text or "").splitlines():
            if line.startswith("signature: "):
                return line[len("signature: "):].strip()
        for line in (text or "").splitlines():
            if "RT_BUG " in line:
                tag = line.split("RT_BUG ", 1)[1].split("(", 1)[0].strip()
                return "%s [%s]: %s" % (kind, mode_token, slug(tag, 90))
        for line in (text or "").splitlines():
            if "AddressSanitizer:" in line or "runtime error:" in line:
                return "%s [%s]: %s" % (kind, mode_token, slug(line, 90))
        for line in (text or "").splitlines():
            match = re.search(r"(error|fatal error):\s*(.+)", line)
            if match:
                return "%s [%s]: %s" % (kind, mode_token,
                                        slug(match.group(2), 90))
        return "%s [%s]" % (kind, mode_token)

    def save_bug(self, family, seed, kind, mode_token, source_bytes, log_text,
                 ext=".c"):
        """Archive a reproducer unless this signature is already saturated."""
        signature = self._signature(kind, mode_token, log_text)
        with self.lock:
            self.signatures[signature] += 1
            seen = self.signatures[signature]
            if self.args.max_same_sig and seen > self.args.max_same_sig:
                self.stats[family]["dedup"] += 1
                return None

            stem = "%s_%s_seed%d" % (kind, mode_token, seed)
            src_path = self.bug_dir / (stem + ext)
            log_path = self.bug_dir / (stem + ".log")
            if isinstance(source_bytes, bytes):
                src_path.write_bytes(source_bytes)
            else:
                src_path.write_text(source_bytes, encoding="utf-8")
            log_path.write_text(
                "bug class: %s\nsignature: %s\n\n%s\n"
                % (kind, signature, log_text),
                encoding="utf-8", errors="replace")
            self.stats[family]["archived"] += 1
            archived = self.stats[family]["archived"]
            self.samples.setdefault(signature, src_path.name)

        log("\033[1;31m[BUG #%d %s]\033[0m %s -> %s"
            % (archived, family, signature, src_path.name))
        return src_path

    # -------------------------------------------------------------- csmith / c23
    def _mode_token_for(self, family, opt):
        base = opt[1:]
        if family == "csmith":
            return base
        if family == "csmith-c23":
            return "csmithc23-" + base
        return "c23-" + base

    def _smoke_ump1_emit(self, family, seed, src, blob, inc_flags, opt,
                         scratch, rng):
        """Periodically verify UMP1 / MEX1 emission path under ASan+UBSan."""
        # Only run UMP1 emit on standalone programs that don't depend on Csmith's
        # host-only csmith.h runtime (or test c23 directly where RT headers match).
        if family != "c23":
            return
        if rng.random() >= 0.25:
            return
        active_cc = self._active_minicc()
        use_mex = rng.random() < 0.5
        out_path = scratch / ("ump1_%d.%s" % (seed, "mex" if use_mex else "bin"))
        cmd = [str(active_cc), opt, *inc_flags]
        if use_mex:
            cmd.append("--mex")
        cmd.extend([str(src), "-o", str(out_path)])
        try:
            res = run_quiet(cmd, timeout=COMPILE_TIMEOUT,
                            extra_env=SAN_ENV_OVERRIDES)
        except subprocess.SubprocessError as exc:
            self.save_bug(family, seed, "ump1-error",
                          self._mode_token_for(family, opt), blob,
                          "UMP1/MEX1 invocation failed: %r\ncmd: %s" % (exc, cmd))
            return
        out_txt = res.stdout + res.stderr
        if is_sanitizer_crash(res.returncode, out_txt):
            self.save_bug(family, seed, "sanitizer-crash",
                          self._mode_token_for(family, opt), blob,
                          "UMP1/MEX1 sanitizer crash (exit %d)\ncmd: %s\n\n%s"
                          % (res.returncode, " ".join(cmd), tail(out_txt)))
            return
        if res.returncode == 0 and out_path.is_file():
            raw = out_path.read_bytes()
            magic = raw[:4]
            expected = b"MEX1" if use_mex else b"UMP1"
            if magic != expected:
                self.save_bug(family, seed, "ump1-bad-header",
                              self._mode_token_for(family, opt), blob,
                              "Expected magic %r, got %r (len=%d)"
                              % (expected, magic, len(raw)))
                return
            with self.lock:
                self.stats[family]["ump1"] += 1

    def _diff_c_program(self, family, seed, blob, scratch, oracle_gcc,
                        std_flags, inc_flags, rt_objs, repro_gen_cmd,
                        family_desc, rng):
        """Diff one C program: oracle_gcc (+ UBSan) vs MiniCC -O0 and -O1."""
        src = scratch / ("%s_seed%d.c" % (family.replace("-", "_"), seed))
        if isinstance(blob, bytes):
            src.write_bytes(blob)
        else:
            src.write_text(blob, encoding="utf-8")

        with self.lock:
            self.stats[family]["tested"] += 1

        ref_bin = scratch / ("ref_%s_%d" % (family.replace("-", "_"), seed))
        ref_cmd = [oracle_gcc, "-m32", *std_flags, "-O0", "-Werror=return-type",
                   "-msse2", "-mfpmath=sse",
                   *inc_flags, "-fsanitize=undefined", "-fno-sanitize=alignment",
                   "-fno-sanitize-recover=all",
                   str(src), "-lm", "-o", str(ref_bin)]
        try:
            ref_build = run_quiet(ref_cmd, timeout=COMPILE_TIMEOUT)
        except subprocess.SubprocessError:
            return
        if ref_build.returncode != 0:
            with self.lock:
                self.stats[family]["filtered"] += 1
            return
        ref_t0 = time.monotonic()
        try:
            ref_run = run_quiet([str(ref_bin)], timeout=REF_RUN_TIMEOUT)
        except (subprocess.SubprocessError, subprocess.TimeoutExpired):
            with self.lock:
                self.stats[family]["filtered"] += 1
            return
        ref_elapsed = time.monotonic() - ref_t0
        mini_timeout = max(MINICC_RUN_TIMEOUT, ref_elapsed * 6.0)
        if ref_run.returncode != 0 or "checksum = " not in ref_run.stdout:
            with self.lock:
                self.stats[family]["filtered"] += 1
            return

        with self.lock:
            self.stats[family]["valid"] += 1

        active_cc = self._active_minicc()
        link_gcc = self.gcc or oracle_gcc
        std_str = (" ".join(std_flags) + " ") if std_flags else ""
        inc_str = (" ".join(inc_flags) + " ") if inc_flags else ""
        rt_hint = ("rt_bitint.o rt_complex.o rt_math_pred.o " if rt_objs else "")

        for opt in ("-O0", "-O1"):
            mode_token = self._mode_token_for(family, opt)
            obj = scratch / ("mini_%s_%d.o" % (mode_token, seed))
            log_lines = [
                "seed: %d" % seed,
                "family: %s" % family_desc,
                "MiniCC optimization: %s" % opt,
                "",
                "reproduce:",
                "  %s" % repro_gen_cmd,
                "  %s %s %s-c bug.c -o bug.o"
                % (active_cc, opt, inc_str),
                "  %s -m32 -no-pie -w bug.o %s-lm -o bug && ./bug"
                % (link_gcc, rt_hint),
                "  %s -m32 %s-O0 -Werror=return-type -msse2 -mfpmath=sse %s-fsanitize=undefined "
                "-fno-sanitize-recover=all bug.c -lm -o ref && ./ref"
                % (oracle_gcc, std_str, inc_str),
                "",
            ]
            try:
                build = run_quiet([str(active_cc), opt, *inc_flags,
                                   "-c", str(src), "-o", str(obj)],
                                  timeout=COMPILE_TIMEOUT,
                                  extra_env=SAN_ENV_OVERRIDES)
            except subprocess.SubprocessError as exc:
                log_lines += ["MiniCC invocation failed: %r" % (exc,)]
                self.save_bug(family, seed, "compile-error", mode_token,
                              blob, "\n".join(log_lines))
                continue
            combined_out = build.stdout + build.stderr
            if is_sanitizer_crash(build.returncode, combined_out):
                log_lines += [
                    "MiniCC SANITIZER/CRASH (exit %d)" % build.returncode,
                    tail(combined_out),
                ]
                self.save_bug(family, seed, "sanitizer-crash", mode_token,
                              blob, "\n".join(log_lines))
                continue
            if build.returncode != 0:
                log_lines += [
                    "MiniCC compile FAILED (exit %d)" % build.returncode,
                    tail(combined_out), "",
                    "reference run: exit %d" % ref_run.returncode,
                    tail(ref_run.stdout),
                ]
                self.save_bug(family, seed, "compile-error", mode_token,
                              blob, "\n".join(log_lines))
                continue

            mini_bin = scratch / ("mini_%s_%d" % (mode_token, seed))
            try:
                link = run_quiet([link_gcc, "-m32", "-no-pie", "-w", str(obj),
                                  *rt_objs, "-lm", "-o", str(mini_bin)],
                                 timeout=COMPILE_TIMEOUT)
            except subprocess.SubprocessError as exc:
                log_lines += ["gcc link invocation failed: %r" % (exc,)]
                self.save_bug(family, seed, "link-error", mode_token,
                              blob, "\n".join(log_lines))
                continue
            if link.returncode != 0:
                log_lines += [
                    "gcc -m32 link FAILED (exit %d)" % link.returncode,
                    tail(link.stdout + link.stderr), "",
                ]
                self.save_bug(family, seed, "link-error", mode_token,
                              blob, "\n".join(log_lines))
                continue

            try:
                run = run_quiet([str(mini_bin)], timeout=mini_timeout)
            except subprocess.TimeoutExpired:
                log_lines += [
                    "MiniCC binary timed out after %.1fs (ref %.2fs)"
                    % (mini_timeout, ref_elapsed),
                    "",
                    "reference stdout:", tail(ref_run.stdout),
                ]
                self.save_bug(family, seed, "run-timeout", mode_token,
                              blob, "\n".join(log_lines))
                continue

            ref_checksums = [ln for ln in ref_run.stdout.splitlines()
                             if "checksum" in ln]
            mini_checksums = [ln for ln in run.stdout.splitlines()
                              if "checksum" in ln]
            if run.returncode != ref_run.returncode or \
                    mini_checksums != ref_checksums:
                log_lines += [
                    "MiniCC exit %d, gcc exit %d"
                    % (run.returncode, ref_run.returncode),
                    "",
                    "--- gcc -m32 stdout ---", tail(ref_run.stdout),
                    "--- MiniCC stdout ---", tail(run.stdout),
                    "--- MiniCC stderr ---", tail(run.stderr),
                ]
                self.save_bug(family, seed, "checksum-mismatch", mode_token,
                              blob, "\n".join(log_lines))
                continue

            with self.lock:
                self.stats[family]["pass"] += 1

            self._smoke_ump1_emit(family, seed, src, blob, inc_flags, opt,
                                  scratch, rng)

    def csmith_once(self, seed, scratch, rng):
        """Generate one multi-profile Csmith program and diff against gcc."""
        flags, rewrite_packed = pick_csmith_flags(rng)
        try:
            gen = subprocess.run(
                [self.csmith, *flags, "--seed", str(seed)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120,
            )
        except (OSError, subprocess.SubprocessError):
            return
        if gen.returncode != 0 or not gen.stdout:
            return
        blob = gen.stdout
        if rewrite_packed:
            text = gen.stdout.decode("utf-8", errors="replace")
            blob = csmith_modern.rewrite_pragma_pack_to_gnu(text)
        self._diff_c_program(
            family="csmith",
            seed=seed,
            blob=blob,
            scratch=scratch,
            oracle_gcc=self.gcc,
            std_flags=[],
            inc_flags=["-I" + CSMITH_INCLUDE],
            rt_objs=[],
            repro_gen_cmd="csmith %s --seed %d > bug.c%s"
                          % (" ".join(flags), seed,
                             "  # + rewrite_pragma_pack_to_gnu" if rewrite_packed else ""),
            family_desc="multi-profile csmith differential (MiniCC vs gcc -m32 + UBSan)",
            rng=rng,
        )

    def csmith_c23_once(self, seed, scratch, rng):
        """Upgrade one multi-profile Csmith program to C11/C17/C23 and diff."""
        flags, _ = pick_csmith_flags(rng)
        try:
            gen = subprocess.run(
                [self.csmith, *flags, "--seed", str(seed)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120,
            )
        except (OSError, subprocess.SubprocessError):
            return
        if gen.returncode != 0 or not gen.stdout:
            return
        csmith_text = gen.stdout.decode("utf-8", errors="replace")
        upgraded = csmith_modern.upgrade_csmith_to_c23(csmith_text, seed)
        self._diff_c_program(
            family="csmith-c23",
            seed=seed,
            blob=upgraded,
            scratch=scratch,
            oracle_gcc=self.gcc_c23,
            std_flags=["-std=c23"],
            inc_flags=["-I" + CSMITH_INCLUDE],
            rt_objs=self.rt_objs,
            repro_gen_cmd="csmith %s --seed %d | upgrade_csmith_to_c23 -> bug.c"
                          % (" ".join(flags), seed),
            family_desc="deep csmith-c23 differential (MiniCC vs gcc -m32 -std=c23 + UBSan)",
            rng=rng,
        )

    def c23_once(self, seed, scratch, rng):
        """Generate one compositional Modern-C (C11/C17/C23) program and diff."""
        src_text = csmith_modern.generate_c23_program(seed)
        self._diff_c_program(
            family="c23",
            seed=seed,
            blob=src_text,
            scratch=scratch,
            oracle_gcc=self.gcc_c23,
            std_flags=["-std=c23"],
            inc_flags=[],
            rt_objs=self.rt_objs,
            repro_gen_cmd="python3 tools/csmith_modern.py --mode c23 --seed %d > bug.c" % seed,
            family_desc="compositional modern-c C11/C17/C23 differential (MiniCC vs gcc -m32 -std=c23 + UBSan)",
            rng=rng,
        )

    # ---------------------------------------------------------------- asm
    def asm_encoding_once(self, seed, dialect, scratch):
        """Compare objdump encodings for non-executable ISA instructions vs Clang."""
        rng = random.Random(seed ^ 0x51A7E2C0)
        src_text = asm_fuzzer.generate_encoding_asm_program(
            rng, dialect, count=rng.randint(8, 18))
        src = scratch / ("asmenc_%d.c" % seed)
        src.write_text(src_text, encoding="utf-8")
        with self.lock:
            self.stats["asm"]["tested"] += 1

        masm = ["-masm=intel"] if dialect == "intel" else []
        active_cc = self._active_minicc()
        m_obj = scratch / ("asmenc_mini_%d.o" % seed)
        c_obj = scratch / ("asmenc_clang_%d.o" % seed)

        c_build = run_quiet([self.clang, "-m32", "-O0", "-w", *masm,
                             "-c", str(src), "-o", str(c_obj)],
                            timeout=COMPILE_TIMEOUT)
        if c_build.returncode != 0:
            return  # Skip if clang itself rejects a dialect quirk

        m_build = run_quiet([str(active_cc), "-O0", *masm, "-c", str(src),
                             "-o", str(m_obj)],
                            timeout=COMPILE_TIMEOUT,
                            extra_env=SAN_ENV_OVERRIDES)
        m_out = m_build.stdout + m_build.stderr
        if is_sanitizer_crash(m_build.returncode, m_out):
            self.save_bug_for_asm(seed, dialect, src_text, "sanitizer-crash",
                                  "minicc-enc", tail(m_out))
            return
        if m_build.returncode != 0:
            self.save_bug_for_asm(seed, dialect, src_text, "compile-error",
                                  "minicc-enc",
                                  "MiniCC failed on valid ISA asm (%s):\n%s"
                                  % (dialect, tail(m_out)))
            return

        dis_c = run_quiet([self.objdump, "-d", "-M", "intel", str(c_obj)],
                          timeout=COMPILE_TIMEOUT)
        dis_m = run_quiet([self.objdump, "-d", "-M", "intel", str(m_obj)],
                          timeout=COMPILE_TIMEOUT)
        ins_c = asm_fuzzer.extract_objdump_mnemonics(dis_c.stdout, "enc_probe")
        ins_m = asm_fuzzer.extract_objdump_mnemonics(dis_m.stdout, "enc_probe")
        bad = [ln for ln in dis_m.stdout.splitlines() if "(bad)" in ln]
        if bad:
            self.save_bug_for_asm(seed, dialect, src_text, "bad-encoding",
                                  "minicc-enc", "\n".join(bad[:30]))
            return
        if ins_c != ins_m:
            diff_lines = ["ISA encoding mismatch vs clang (%s):" % dialect]
            for idx in range(max(len(ins_c), len(ins_m))):
                a = ins_c[idx] if idx < len(ins_c) else "<missing>"
                b = ins_m[idx] if idx < len(ins_m) else "<missing>"
                if a != b:
                    diff_lines.append("  [%d] clang: %s  !=  minicc: %s"
                                      % (idx, a, b))
            self.save_bug_for_asm(seed, dialect, src_text, "encoding-mismatch",
                                  "minicc-enc", "\n".join(diff_lines[:40]))
            return

        with self.lock:
            self.stats["asm"]["pass"] += 1
            self.stats["asm"]["enc_pass"] += 1

    def asm_once(self, seed, dialect, scratch):
        """Build, disassemble, link and run one compositional dual-syntax program."""
        rng = random.Random(seed)
        if rng.random() < 0.30:
            self.asm_encoding_once(seed, dialect, scratch)
            return

        src_text = asm_fuzzer.generate_exec_asm_program(
            rng, dialect, ASM_FUNCS_PER_PROGRAM)
        src = scratch / ("asm_%d.c" % seed)
        src.write_text(src_text, encoding="utf-8")
        with self.lock:
            self.stats["asm"]["tested"] += 1

        masm = ["-masm=intel"] if dialect == "intel" else []
        active_cc = self._active_minicc()
        results = {}
        for name, is_minicc, opt in (("clang -O2", False, "-O2"),
                                     ("MiniCC -O0", True, "-O0"),
                                     ("MiniCC -O1", True, "-O1")):
            obj = scratch / ("%s_%d.o" % (name.replace(" ", "").lower(), seed))
            binp = scratch / ("%s_%d"
                              % (name.replace(" ", "").lower(), seed))
            if is_minicc:
                cmd = [str(active_cc), opt, *masm, "-c", str(src),
                       "-o", str(obj)]
                shown = "%s %s %s -c bug.c -o bug.o" % (
                    active_cc, opt, " ".join(masm))
            else:
                cmd = [self.clang, "-m32", "-O2", "-w", *masm, "-c", str(src),
                       "-o", str(obj)]
                shown = "%s -m32 -O2 -w %s -c %s -o bug.o" % (
                    self.clang, " ".join(masm), src.name)
            try:
                build = run_quiet(cmd, timeout=COMPILE_TIMEOUT,
                                  extra_env=SAN_ENV_OVERRIDES if is_minicc else None)
            except subprocess.SubprocessError as exc:
                if not is_minicc:
                    return
                self.save_bug_for_asm(seed, dialect, src_text, "compile-error",
                                      "MiniCC", "%s\n\ninvocation failed: %r"
                                      % (shown, exc))
                return
            out_txt = build.stdout + build.stderr
            if is_minicc and is_sanitizer_crash(build.returncode, out_txt):
                self.save_bug_for_asm(seed, dialect, src_text, "sanitizer-crash",
                                      name, "%s\nexit %d\n\n%s"
                                      % (shown, build.returncode, tail(out_txt)))
                return
            if build.returncode != 0:
                if not is_minicc:
                    return  # Skip generator edge case if clang itself rejects it
                self.save_bug_for_asm(
                    seed, dialect, src_text, "compile-error", name,
                    "reproduce:\n  %s\nexit %d\n\n%s"
                    % (shown, build.returncode, tail(out_txt)))
                return

            dis = run_quiet([self.objdump, "-d", "-M", "intel", str(obj)],
                            timeout=COMPILE_TIMEOUT)
            bad = [ln for ln in dis.stdout.splitlines() if "(bad)" in ln]
            if bad:
                self.save_bug_for_asm(
                    seed, dialect, src_text, "bad-encoding", name,
                    "reproduce:\n  %s\n  %s -d -M intel bug.o\nexit 0\n\n"
                    "objdump decoded (bad) bytes:\n%s"
                    % (shown, self.objdump, "\n".join(bad[:40])))
                return

            try:
                link = run_quiet([self.gcc, "-m32", "-no-pie", "-w", str(obj),
                                  "-lm", "-o", str(binp)],
                                 timeout=COMPILE_TIMEOUT)
            except subprocess.SubprocessError as exc:
                self.save_bug_for_asm(seed, dialect, src_text, "link-error",
                                      name, "%s\n\nlink invocation failed: %r"
                                      % (shown, exc))
                return
            if link.returncode != 0:
                if not is_minicc:
                    return
                self.save_bug_for_asm(
                    seed, dialect, src_text, "link-error", name,
                    "reproduce:\n  %s\n  %s -m32 -no-pie -w bug.o -lm -o bug\n"
                    "exit %d\n\n%s"
                    % (shown, self.gcc, link.returncode,
                       tail(link.stdout + link.stderr)))
                return

            try:
                run = run_quiet([str(binp)], timeout=ASM_RUN_TIMEOUT)
            except subprocess.SubprocessError:
                if not is_minicc:
                    return
                self.save_bug_for_asm(seed, dialect, src_text, "run-timeout",
                                      name, "reproduce:\n  %s\ntimeout %.1fs"
                                      % (shown, ASM_RUN_TIMEOUT))
                return
            results[name] = (run.returncode, run.stdout)

        base = results["clang -O2"]
        for name in ("MiniCC -O0", "MiniCC -O1"):
            if results[name] != base:
                self.save_bug_for_asm(
                    seed, dialect, src_text, "output-mismatch", name,
                    "reproduce:\n  %s %s %s -c bug.c -o bug.o\n"
                    "  %s -m32 -no-pie -w bug.o -lm -o bug\n\n"
                    "%s: exit %d\n%s\n\nclang -O2: exit %d\n%s"
                    % (active_cc, name.split()[-1], " ".join(masm),
                       self.gcc, name, results[name][0],
                       tail(results[name][1]), base[0], tail(base[1])))
                return

        with self.lock:
            self.stats["asm"]["pass"] += 1

    def save_bug_for_asm(self, seed, dialect, src_text, kind, check, detail):
        mode_token = dialect
        if check and (" " in check or check.islower()):
            check_token = check.lower().replace(" ", "")
        else:
            check_token = check
        log_text = ("family: dual-syntax inline-asm differential\n"
                    "dialect: %s\ncheck: %s\n\n%s"
                    % (dialect, check_token, detail))
        self.save_bug("asm", seed, kind, mode_token, src_text, log_text)

    # ---------------------------------------------- coverage-guided libFuzzer
    def _seed_corpus(self, corpus: pathlib.Path):
        corpus.mkdir(parents=True, exist_ok=True)
        existing = list(corpus.iterdir())
        if len(existing) >= len(ADVERSARIAL_SEEDS):
            return
        for idx, data in enumerate(ADVERSARIAL_SEEDS):
            (corpus / ("seed_adv_%02d" % idx)).write_bytes(data)
        # Seed with a couple of small generated C23 and ASM programs too!
        for k in range(3):
            c23_src = csmith_modern.generate_c23_program(1000 + k, num_funcs=2)
            flag_b = bytes([k & 0x1F])
            (corpus / ("seed_c23_%02d" % k)).write_bytes(
                flag_b + c23_src.encode("utf-8"))
        rng = random.Random(2026)
        for k, dialect in enumerate(("att", "intel")):
            asm_src = asm_fuzzer.generate_exec_asm_program(rng, dialect, 2)
            flag_b = bytes([0x02 if dialect == "intel" else 0x00])
            (corpus / ("seed_asm_%02d" % k)).write_bytes(
                flag_b + asm_src.encode("utf-8"))

    def _run_libfuzzer_phase(self, deadline):
        """Run native LLVM libFuzzer + ASan + UBSan against build/minicc_fuzz."""
        corpus = self.corpus_dir or pathlib.Path(
            tempfile.mkdtemp(prefix="minicc-corpus-"))
        own_corpus = self.corpus_dir is None
        art_dir = pathlib.Path(tempfile.mkdtemp(prefix="minicc-fuzzart-"))
        n_jobs = max(1, min(self.args.workers, os.cpu_count() or 1))
        seen_art_hashes = set()
        try:
            self._seed_corpus(corpus)
            # Run in bounded multi-core fork slices with -ignore_crashes=1 so
            # a reproducible crash is archived once without terminating or
            # stalling coverage exploration across all CPU cores.
            while time.time() < deadline - 3:
                slice_sec = max(5, min(120, int(deadline - time.time())))
                t0 = time.time()
                cmd = [
                    str(self.fuzz_bin),
                    str(corpus),
                    "-fork=" + str(n_jobs),
                    "-ignore_crashes=1",
                    "-ignore_timeouts=1",
                    "-ignore_ooms=1",
                    "-artifact_prefix=" + str(art_dir) + "/",
                    "-max_total_time=" + str(slice_sec),
                    "-timeout=5",
                    "-rss_limit_mb=512",
                    "-max_len=16384",
                    "-print_final_stats=1",
                ]
                try:
                    res = run_quiet(cmd, timeout=slice_sec + 60,
                                    extra_env=SAN_ENV_OVERRIDES)
                except subprocess.TimeoutExpired:
                    break
                out = res.stdout + res.stderr
                m_exec = re.search(r"stat::number_of_executed_units:\s*(\d+)", out)
                fork_execs = re.findall(r"#(\d+):\s+cov:\s*(\d+)", out)
                covs = re.findall(r"\bcov:\s*(\d+)", out)
                exec_delta = 0
                if m_exec:
                    exec_delta = int(m_exec.group(1))
                elif fork_execs:
                    exec_delta = int(fork_execs[-1][0])
                with self.lock:
                    if exec_delta:
                        self.stats["fuzz"]["tested"] += exec_delta
                        self.stats["fuzz"]["pass"] += exec_delta
                    if covs:
                        self.stats["fuzz"]["cov"] = max(
                            self.stats["fuzz"]["cov"], int(covs[-1]))
                    self.stats["fuzz"]["corpus"] = sum(
                        1 for _ in corpus.iterdir())

                # Archive any crash / timeout / OOM artifact produced by libFuzzer
                for art in sorted(art_dir.iterdir()):
                    if not art.is_file():
                        continue
                    raw = art.read_bytes()
                    digest = hashlib.sha256(raw).hexdigest()
                    if digest not in seen_art_hashes:
                        seen_art_hashes.add(digest)
                        kind = "libfuzzer-crash"
                        if art.name.startswith("timeout-"):
                            kind = "libfuzzer-timeout"
                        elif art.name.startswith("oom-"):
                            kind = "libfuzzer-oom"
                        seed = int(digest[:8], 16) & 0x7FFFFFFF
                        log_txt = (
                            "family: coverage-guided libFuzzer (ASan+UBSan, fork=%d)\n"
                            "artifact: %s (%d bytes, flags=0x%02x, sha256=%s)\n"
                            "reproduce:\n"
                            "  %s %s\n\n%s"
                            % (n_jobs, art.name, len(raw), raw[0] if raw else 0,
                               digest[:16], self.fuzz_bin, art.name,
                               tail(out, 4000))
                        )
                        self.save_bug("fuzz", seed, kind, "libfuzzer", raw,
                                      log_txt, ext=".bin")
                    try:
                        art.unlink()
                    except OSError:
                        pass
                self.progress(0)
                if time.time() - t0 < 2.0 and exec_delta == 0:
                    time.sleep(1.0)
        finally:
            shutil.rmtree(art_dir, ignore_errors=True)
            if own_corpus:
                shutil.rmtree(corpus, ignore_errors=True)

    def _mutate_bytes(self, rng: random.Random, data: bytes) -> bytes:
        """Fallback Python grammar/token/byte mutator when libFuzzer is absent."""
        arr = bytearray(data)
        if not arr:
            return b"int main(void){return 0;}\n"
        ops = rng.randint(1, 5)
        tokens = [
            b" _BitInt(256) ", b" _Atomic ", b" _Complex ", b" constexpr ",
            b" typeof(x) ", b" __attribute__((packed)) ", b" sizeof ",
            b" 0x7FFFFFFF ", b" 0xFFFFFFFFu ", b" 1wb / 0wb ", b" 1uu ",
            b" 0xp1 ", b" // \\\n", b" #if 0\n", b" #define X X\n",
            b" __asm__(\"lcalll *(%eax)\"); ", b" <<= ", b" /= ", b" ... ",
        ]
        for _ in range(ops):
            m = rng.randrange(4)
            pos = rng.randrange(0, len(arr))
            if m == 0:
                tok = rng.choice(tokens)
                arr[pos:pos] = tok
            elif m == 1 and len(arr) > 4:
                end = min(len(arr), pos + rng.randint(1, 24))
                del arr[pos:end]
            elif m == 2:
                arr[pos] = rng.randrange(0, 256)
            else:
                chunk = arr[pos:min(len(arr), pos + rng.randint(1, 16))]
                ins = rng.randrange(0, len(arr) + 1)
                arr[ins:ins] = chunk
        return bytes(arr[:16384])

    def _fuzz_worker(self, worker_id, deadline):
        if self.fuzz_bin:
            if worker_id == 0:
                self._run_libfuzzer_phase(deadline)
            return
        # Fallback: Python mutation fuzzing against minicc_host_san / minicc_host
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="mutfuzz-w%d-" % worker_id))
        rng = random.Random()
        active_cc = self._active_minicc()
        pool = [s[1:] for s in ADVERSARIAL_SEEDS]
        try:
            while time.time() < deadline:
                seed = rng.randrange(1, 2 ** 31 - 1)
                base = rng.choice(pool)
                mutated = self._mutate_bytes(rng, base)
                src = scratch / ("mut_%d.c" % seed)
                obj = scratch / ("mut_%d.o" % seed)
                src.write_bytes(mutated)
                opt = rng.choice(("-O0", "-O1"))
                extra = rng.choice((["-c"], [], ["--mex"], ["--mex", "--slim"]))
                cmd = [str(active_cc), opt, *extra, str(src), "-o", str(obj)]
                with self.lock:
                    self.stats["fuzz"]["tested"] += 1
                try:
                    res = run_quiet(cmd, timeout=8, extra_env=SAN_ENV_OVERRIDES)
                except subprocess.TimeoutExpired:
                    self.save_bug("fuzz", seed, "compiler-timeout", opt[1:],
                                  mutated, "MiniCC hung (>8s)\ncmd: %s" % " ".join(cmd))
                    continue
                out_txt = res.stdout + res.stderr
                if is_sanitizer_crash(res.returncode, out_txt):
                    self.save_bug("fuzz", seed, "sanitizer-crash", opt[1:],
                                  mutated, "MiniCC crash (exit %d)\ncmd: %s\n\n%s"
                                  % (res.returncode, " ".join(cmd), tail(out_txt)))
                else:
                    with self.lock:
                        self.stats["fuzz"]["pass"] += 1
                self.progress(worker_id)
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    # ------------------------------------------------- runtime differential
    def _rt_worker(self, worker_id, deadline):
        if not self.rt_harness:
            return
        rng = random.Random()
        while time.time() < deadline:
            seed = rng.randrange(1, 2 ** 31 - 1)
            with self.lock:
                self.stats["rt"]["tested"] += 1
            ok, detail = self.rt_harness.run_seed(seed, iters=300, timeout=15.0)
            if ok:
                with self.lock:
                    self.stats["rt"]["pass"] += 1
            else:
                self.save_bug("rt", seed, "rt-mismatch", "i386",
                              ("/* Runtime differential seed=%d */\n" % seed).encode("utf-8"),
                              "family: MiniCC runtime differential (full+slim vs glibc/libm)\n"
                              "seed: %d\n\n%s" % (seed, detail))
            self.progress(worker_id)

    # ------------------------------------------------------------- workers
    def _csmith_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="csmith-w%d-" % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                self.csmith_once(rng.randrange(1, 2 ** 31 - 1), scratch, rng)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001
            log("[warn] csmith worker %d stopped: %r" % (worker_id, exc))
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def _csmith_c23_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="csmithc23-w%d-" % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                self.csmith_c23_once(rng.randrange(1, 2 ** 31 - 1), scratch, rng)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001
            log("[warn] csmith-c23 worker %d stopped: %r" % (worker_id, exc))
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def _c23_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="c23-w%d-" % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                self.c23_once(rng.randrange(1, 2 ** 31 - 1), scratch, rng)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001
            log("[warn] c23 worker %d stopped: %r" % (worker_id, exc))
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def _asm_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="asm-w%d-" % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                seed = rng.randrange(1, 2 ** 31 - 1)
                dialect = rng.choice(["att", "intel"])
                self.asm_once(seed, dialect, scratch)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001
            log("[warn] asm worker %d stopped: %r" % (worker_id, exc))
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def progress(self, worker_id):
        now = time.time()
        with self.lock:
            if now - self.last_report[0] < 15.0:
                return
            self.last_report[0] = now
            snapshot = {family: dict(values)
                        for family, values in self.stats.items()}
        parts = []
        for fam in ("csmith", "csmith-c23", "c23"):
            st = snapshot[fam]
            if st["tested"] or self.args.mode in ("all", fam) or \
                    (self.args.mode == "both" and fam == "csmith"):
                parts.append("%s t=%d v=%d p=%d b=%d"
                             % (fam, st["tested"], st["valid"],
                                st["pass"], st["archived"]))
        asm = snapshot["asm"]
        if asm["tested"] or self.args.mode in ASM_MODES:
            parts.append("asm t=%d p=%d(e=%d) b=%d"
                         % (asm["tested"], asm["pass"], asm["enc_pass"],
                            asm["archived"]))
        fz = snapshot["fuzz"]
        if fz["tested"] or self.args.mode in FUZZ_MODES:
            parts.append("fuzz exec=%d cov=%d b=%d"
                         % (fz["tested"], fz["cov"], fz["archived"]))
        rt = snapshot["rt"]
        if rt["tested"] or self.args.mode in RT_MODES:
            parts.append("rt t=%d p=%d b=%d"
                         % (rt["tested"], rt["pass"], rt["archived"]))
        log("[%s] w=%-2s %s"
            % (time.strftime("%H:%M:%S"), worker_id, " | ".join(parts)))

    def _phase(self, target, deadline, label):
        workers = max(1, self.args.workers)
        log("[..] %s phase: %d worker(s), %d s"
            % (label, workers, max(0, int(deadline - time.time()))))
        threads = [threading.Thread(target=target, args=(idx, deadline),
                                    daemon=True) for idx in range(workers)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()

    def run(self):
        duration = max(0.05, float(self.args.duration_min)) * 60.0
        start = time.time()
        end = start + duration

        phase_map = {
            "csmith": (self._csmith_worker, "csmith (multi-profile C99)"),
            "csmith-c23": (self._csmith_c23_worker, "csmith-c23 (deep C23)"),
            "c23": (self._c23_worker, "modern-c (compositional C23)"),
            "asm": (self._asm_worker, "inline-asm + ISA encoding"),
            "fuzz": (self._fuzz_worker, "coverage-guided libFuzzer"),
            "rt": (self._rt_worker, "runtime differential (full+slim)"),
        }

        try:
            if self.args.mode in phase_map:
                fn, label = phase_map[self.args.mode]
                self._phase(fn, end, label)
            elif self.args.mode == "both":
                split = start + duration * CSMITH_SHARE
                self._phase(self._csmith_worker, split, "csmith (C99)")
                if time.time() < end:
                    self._phase(self._asm_worker, end, "inline-asm")
                else:
                    log("[warn] no time left for the inline-asm phase")
            else:
                cursor = start
                for idx, (fam, share) in enumerate(ALL_SHARES):
                    fn, label = phase_map[fam]
                    if idx == len(ALL_SHARES) - 1:
                        phase_end = end
                    else:
                        cursor += duration * share
                        phase_end = min(end, cursor)
                    if time.time() < phase_end:
                        self._phase(fn, phase_end, label)
                    else:
                        log("[warn] no time left for the %s phase" % label)

            elapsed = time.time() - self.started
            with self.lock:
                snapshot = {family: dict(values)
                            for family, values in self.stats.items()}
                signatures = self.signatures.most_common()
                samples = dict(self.samples)
            log("\n[ok] fuzzing finished in %.1f s" % elapsed)
            for family in FAMILIES:
                log("  %-10s %s" % (family, snapshot[family]))

            if self.args.minimize:
                self.minimize()

            if self.args.summary_md:
                self.write_summary(snapshot, signatures, samples, elapsed)
            return 0
        finally:
            self._cleanup_runtime()

    # -------------------------------------------------------- minimization
    def _interesting_script(self, path, meta):
        """Write a cvise interestingness test for one archived reproducer."""
        masm = "-masm=intel" if meta["dialect"] == "intel" else ""
        oracle_gcc = self.gcc_c23 if meta["family"] in ("csmith-c23", "c23") \
            else self.gcc
        link_gcc = self.gcc or oracle_gcc
        active_cc = self._active_minicc()
        rt_str = " ".join(shlex.quote(obj) for obj in self.rt_objs) \
            if meta["family"] in ("csmith-c23", "c23") else ""
        std_flag = "-std=c23" if meta["family"] in ("csmith-c23", "c23") else ""
        inc_flag = ("-I" + CSMITH_INCLUDE) \
            if meta["family"] in ("csmith", "csmith-c23") else ""
        body = """#!/bin/sh
set -u
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=1:halt_on_error=1
export UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
SRC=bug.c
FAMILY=%s
KIND=%s
MODE=%s
STEP=%s
MASM=%s
STD=%s
INC=%s
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT
ORACLE=%s
GCC=%s
CLANG=%s
MINICC=%s
OBJDUMP=%s
RT_OBJS=%s
CLASS=
RC=0

if [ "$FAMILY" != "asm" ]; then
    "$ORACLE" -m32 $STD -O0 -Werror=return-type -msse2 -mfpmath=sse $INC -fsanitize=undefined \\
        -fno-sanitize=alignment -fno-sanitize-recover=all "$SRC" -lm -o "$TMP/ref" \\
        >"$TMP/ref.log" 2>&1 || exit 1
    timeout 2 "$TMP/ref" >"$TMP/ref.out" 2>/dev/null || exit 1
    grep -q 'checksum = ' "$TMP/ref.out" || exit 1

    "$MINICC" "$MODE" $INC -c "$SRC" -o "$TMP/m.o" \\
        >"$TMP/m.log" 2>&1
    RC=$?
    if [ "$RC" -ne 0 ]; then
        if grep -Eq 'AddressSanitizer|UndefinedBehaviorSanitizer|runtime error:' "$TMP/m.log" || [ "$RC" -gt 128 ]; then
            CLASS=sanitizer-crash
        else
            CLASS=compile-error
        fi
    fi
    if [ -z "$CLASS" ]; then
        "$GCC" -m32 -no-pie -w "$TMP/m.o" $RT_OBJS -lm -o "$TMP/m" \\
            >"$TMP/l.log" 2>&1 || CLASS=link-error
    fi
    if [ -z "$CLASS" ]; then
        timeout 10 "$TMP/m" >"$TMP/m.out" 2>/dev/null
        RC=$?
        if [ "$RC" -eq 124 ]; then
            CLASS=run-timeout
        elif [ "$RC" -ne 0 ]; then
            CLASS=checksum-mismatch
        elif ! cmp -s "$TMP/ref.out" "$TMP/m.out"; then
            CLASS=checksum-mismatch
        fi
    fi
else
    grep -q '__asm__' "$SRC" || exit 1
    "$CLANG" -m32 -O2 -Wall -Wextra -no-pie $MASM "$SRC" -lm \\
        -o "$TMP/c" >"$TMP/c.log" 2>&1 || exit 1
    if grep -Eq 'uninitialized|format|int-conversion|incompatible pointer|return-type|implicit-function' "$TMP/c.log"; then
        exit 1
    fi
    timeout 3 "$TMP/c" >"$TMP/c.out" 2>/dev/null
    [ $? -eq 0 ] || exit 1

    "$MINICC" "$MODE" $MASM -c "$SRC" -o "$TMP/m.o" \\
        >"$TMP/m.log" 2>&1 || CLASS=compile-error
    if [ -z "$CLASS" ] && [ "$KIND" = "bad-encoding" ]; then
        "$OBJDUMP" -d -M intel "$TMP/m.o" | grep -q '(bad)' \\
            && CLASS=bad-encoding
    fi
    if [ -z "$CLASS" ]; then
        "$GCC" -m32 -no-pie -w "$TMP/m.o" -lm -o "$TMP/m" \\
            >"$TMP/l2.log" 2>&1 || CLASS=link-error
    fi
    if [ -z "$CLASS" ]; then
        timeout 10 "$TMP/m" >"$TMP/m.out" 2>/dev/null
        RC=$?
        if [ "$RC" -eq 124 ]; then
            CLASS=run-timeout
        elif [ "$RC" -ne 0 ]; then
            CLASS=output-mismatch
        elif ! cmp -s "$TMP/c.out" "$TMP/m.out"; then
            CLASS=output-mismatch
        fi
    fi
fi

[ "$CLASS" = "$KIND" ] && exit 0
exit 1
""" % (shlex.quote(meta["family"]), shlex.quote(meta["kind"]),
       shlex.quote(meta["mode"]), shlex.quote(meta["step"]),
       shlex.quote(masm), shlex.quote(std_flag), shlex.quote(inc_flag),
       shlex.quote(oracle_gcc or ""), shlex.quote(link_gcc or ""),
       shlex.quote(self.clang or ""), shlex.quote(str(active_cc)),
       shlex.quote(self.objdump or ""), shlex.quote(rt_str))
        path.write_text(body, encoding="utf-8", newline="\n")
        os.chmod(path, 0o755)

    @staticmethod
    def _bug_meta(path):
        name = path.name
        family, mode_token = CloudFuzzer._family_mode(name)
        kind = CloudFuzzer._kind_of(name)
        log_path = path.with_suffix(".log")
        text = ""
        if log_path.is_file():
            text = log_path.read_text(encoding="utf-8", errors="replace")
        mode = "-O0"
        step = "minicc"
        if family != "asm":
            match = re.search(r"MiniCC optimization: (-O\d)", text)
            if match:
                mode = match.group(1)
            elif mode_token.endswith("O1"):
                mode = "-O1"
        else:
            match = re.search(r"check: (minicc|clang)-o(\d)", text)
            if match:
                step = match.group(1)
                mode = "-O" + match.group(2)
            if "check: minicc\n" in text or text.endswith("check: minicc"):
                step, mode = "minicc", "-O0"
        return {"family": family, "dialect": mode_token,
                "mode_token": mode_token, "kind": kind,
                "step": step, "mode": mode, "log": text}

    @staticmethod
    def _family_mode(name):
        stem = pathlib.Path(name).stem.rsplit("_seed", 1)[0]
        mode_token = stem.rsplit("_", 1)[-1]
        if mode_token in ("att", "intel"):
            family = "asm"
        elif mode_token.startswith("csmithc23-"):
            family = "csmith-c23"
        elif mode_token.startswith("c23-"):
            family = "c23"
        elif mode_token in ("libfuzzer", "i386"):
            family = "fuzz" if mode_token == "libfuzzer" else "rt"
        else:
            family = "csmith"
        return family, mode_token

    @staticmethod
    def _kind_of(name):
        stem = pathlib.Path(name).stem.rsplit("_seed", 1)[0]
        return stem.rsplit("_", 1)[0]

    @staticmethod
    def _rank(path):
        kind = CloudFuzzer._kind_of(path.name)
        priority = {
            "sanitizer-crash": 0,
            "checksum-mismatch": 1,
            "output-mismatch": 2,
            "encoding-mismatch": 3,
            "bad-encoding": 4,
            "run-timeout": 5,
            "link-error": 6,
            "compile-error": 7,
        }.get(kind, 8)
        try:
            size = path.stat().st_size
        except OSError:
            size = 1 << 30
        return (priority, size)

    def minimize(self):
        if not self.cvise:
            log("[warn] cvise is not installed; skipping --minimize")
            return
        sources = sorted(self.bug_dir.glob("*.c"))
        sources = [path for path in sources
                   if not path.name.startswith("minimized_")]
        unique = {}
        for path in sources:
            meta = self._bug_meta(path)
            if meta["family"] in ("fuzz", "rt"):
                continue
            if meta["family"] == "asm" and (
                    meta["step"] != "minicc" or
                    meta["kind"] in ("encoding-mismatch", "sanitizer-crash")):
                continue
            if meta["kind"] in ("ump1-error", "ump1-bad-header"):
                continue
            signature = self._signature(meta["kind"], meta["mode_token"],
                                        meta["log"])
            current = unique.get(signature)
            if current is None or self._rank(path) < self._rank(current):
                unique[signature] = path
        selected = sorted(unique.values(), key=self._rank)[:10]
        log("[..] cvise available: %s" % self.cvise)
        log("[..] %d reproducer(s), %d distinct signature(s), minimizing %d"
            % (len(sources), len(unique), len(selected)))

        deadline = time.time() + max(0, self.args.minimize_budget_sec)
        per_file = 150
        work = pathlib.Path(tempfile.mkdtemp(prefix="minicc-cvise-"))
        try:
            for index, src in enumerate(selected, 1):
                remaining = deadline - time.time()
                if remaining <= 5:
                    log("[warn] minimization budget exhausted")
                    break
                meta = self._bug_meta(src)
                original = src.read_text(encoding="utf-8", errors="replace")
                log("[%d/%d] minimizing %s (%d bytes, %s %s %s)"
                    % (index, len(selected), src.name, len(original),
                       meta["kind"], meta["step"], meta["mode"]))
                run_dir = work / ("job%d" % index)
                run_dir.mkdir(parents=True, exist_ok=True)
                script = run_dir / "interesting.sh"
                self._interesting_script(script, meta)
                target = run_dir / "bug.c"
                target.write_text(original, encoding="utf-8")

                timeout = min(per_file, max(10, int(remaining)))
                try:
                    proc = subprocess.Popen(
                        [self.cvise, "--no-timing", "--timeout", "25",
                         str(script), "bug.c"],
                        cwd=str(run_dir),
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                        start_new_session=True,
                    )
                    try:
                        proc.wait(timeout=timeout)
                    except subprocess.TimeoutExpired:
                        log("  (per-file budget reached, keeping best reduction)")
                        try:
                            os.killpg(proc.pid, signal.SIGTERM)
                        except OSError:
                            proc.terminate()
                        try:
                            proc.wait(timeout=15)
                        except subprocess.TimeoutExpired:
                            try:
                                os.killpg(proc.pid, signal.SIGKILL)
                            except OSError:
                                proc.kill()
                            proc.wait(timeout=10)
                except (OSError, subprocess.SubprocessError) as exc:
                    log("  cvise failed: %r" % (exc,))
                    continue

                if not target.is_file():
                    continue
                candidate = target.read_text(encoding="utf-8", errors="replace")
                if len(candidate) >= len(original):
                    continue

                verify_dir = work / ("verify%d" % index)
                verify_dir.mkdir(parents=True, exist_ok=True)
                verify_script = verify_dir / "interesting.sh"
                self._interesting_script(verify_script, meta)
                (verify_dir / "bug.c").write_text(candidate, encoding="utf-8")
                try:
                    verify = subprocess.run(["sh", str(verify_script)],
                                            cwd=str(verify_dir), timeout=180,
                                            stdout=subprocess.DEVNULL,
                                            stderr=subprocess.DEVNULL)
                except (OSError, subprocess.SubprocessError):
                    continue
                if verify.returncode != 0:
                    continue

                dst = self.bug_dir / ("minimized_" + src.name)
                dst.write_text(candidate, encoding="utf-8")
                self.minimized.append((dst.name, len(original), len(candidate)))
                log("  -> %s (%d -> %d bytes)" % (dst.name, len(original),
                                                 len(candidate)))
        finally:
            shutil.rmtree(work, ignore_errors=True)

    # ------------------------------------------------------------- reports
    def write_summary(self, snapshot, signatures, samples, elapsed):
        path = pathlib.Path(self.args.summary_md)
        if path.parent and not path.parent.exists():
            path.parent.mkdir(parents=True, exist_ok=True)
        commit = sha_of_repo(self.repo_dir)
        csmith = snapshot["csmith"]
        csmith_c23 = snapshot["csmith-c23"]
        c23 = snapshot["c23"]
        asm = snapshot["asm"]
        fz = snapshot["fuzz"]
        rt = snapshot["rt"]
        lines = []
        lines.append("# MiniCC cloud fuzz report\n")
        lines.append("| Field | Value |")
        lines.append("|---|---|")
        lines.append("| Commit | `%s` |" % commit)
        lines.append("| Mode | `%s` |" % self.args.mode)
        lines.append("| Compiler under test | `%s`%s |" % (
            self._active_minicc(),
            " (ASan+UBSan)" if self.minicc_san else ""))
        if self.args.mode == "all":
            lines.append("| Time split | %s |" % " / ".join(
                "%.0f%% %s" % (share * 100, fam) for fam, share in ALL_SHARES))
        elif self.args.mode == "both":
            lines.append("| Time split | %.0f%% Csmith / %.0f%% inline-asm |"
                         % (CSMITH_SHARE * 100, (1 - CSMITH_SHARE) * 100))
        if self.gcc_c23:
            lines.append("| C23 oracle | `%s` |" % self.gcc_c23)
        lines.append("| Duration requested | %s min |" % self.args.duration_min)
        lines.append("| Wall clock | %.1f s |" % elapsed)
        lines.append("| Workers | %d |" % self.args.workers)
        lines.append("| Csmith (multi-profile) tested / valid / pass | %d / %d / %d |"
                     % (csmith["tested"], csmith["valid"], csmith["pass"]))
        lines.append("| Csmith archived / dedup | %d / %d |"
                     % (csmith["archived"], csmith["dedup"]))
        lines.append("| Csmith-C23 tested / valid / pass | %d / %d / %d |"
                     % (csmith_c23["tested"], csmith_c23["valid"],
                        csmith_c23["pass"]))
        lines.append("| Csmith-C23 archived / dedup | %d / %d |"
                     % (csmith_c23["archived"], csmith_c23["dedup"]))
        lines.append("| Modern-C (compositional) tested / valid / pass / ump1 | %d / %d / %d / %d |"
                     % (c23["tested"], c23["valid"], c23["pass"], c23["ump1"]))
        lines.append("| Modern-C archived / dedup | %d / %d |"
                     % (c23["archived"], c23["dedup"]))
        lines.append("| Inline-ASM + ISA enc tested / pass (enc) | %d / %d (%d) |"
                     % (asm["tested"], asm["pass"], asm["enc_pass"]))
        lines.append("| Inline-ASM archived / dedup | %d / %d |"
                     % (asm["archived"], asm["dedup"]))
        lines.append("| libFuzzer execs / peak cov / corpus | %d / %d / %d |"
                     % (fz["tested"], fz["cov"], fz["corpus"]))
        lines.append("| libFuzzer archived / dedup | %d / %d |"
                     % (fz["archived"], fz["dedup"]))
        lines.append("| Runtime diff (full+slim) batches / pass | %d / %d |"
                     % (rt["tested"], rt["pass"]))
        lines.append("| Runtime diff archived / dedup | %d / %d |"
                     % (rt["archived"], rt["dedup"]))
        lines.append("| Minimized reproducers | %d |" % len(self.minimized))
        lines.append("")

        total = sum(snapshot[f]["archived"] for f in FAMILIES)
        if total == 0:
            lines.append("## Result\n")
            lines.append("No differential failure or sanitizer crash was observed in this run.")
            lines.append("")
        else:
            lines.append("## Top failure signatures\n")
            lines.append("| Count | Kind | Sample file | Signature |")
            lines.append("|---:|---|---|---|")
            for signature, count in signatures[:15]:
                kind = signature.split(" ", 1)[0]
                sample = samples.get(signature, "-")
                lines.append("| %d | `%s` | `%s` | %s |"
                             % (count, kind, sample, slug(signature, 110)))
            lines.append("")

        if self.minimized:
            lines.append("## Minimized reproducers\n")
            shown = 0
            budget = MAX_EMBED_TOTAL
            for name, before, after in self.minimized:
                if shown >= MAX_EMBED_FILES or budget <= 0:
                    break
                text = (self.bug_dir / name).read_text(encoding="utf-8",
                                                       errors="replace")
                if len(text) > MAX_EMBED_BYTES or len(text) > budget:
                    lines.append("- `%s` (%d -> %d bytes, too large to inline)"
                                 % (name, before, after))
                    lines.append("")
                    continue
                budget -= len(text)
                shown += 1
                lines.append("### `%s` (%d -> %d bytes)\n"
                             % (name, before, after))
                lines.append("```c")
                lines.append(text.rstrip("\n"))
                lines.append("```")
                lines.append("")

        lines.append("_MiniCC is an AI-generated experiment; this report is a "
                     "fuzzing artifact, not a compiler reference._")

        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        log("[ok] summary written to %s" % path)


# --------------------------------------------------------------------------
# entry point
# --------------------------------------------------------------------------
def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description="MiniCC 6-engine continuous differential & coverage fuzzer.",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    parser.add_argument("--minicc", default="build/minicc_host",
                        help="path to the MiniCC host compiler binary")
    parser.add_argument("--minicc-san", default=None,
                        help="path to ASan+UBSan MiniCC binary (auto-detected if present)")
    parser.add_argument("--fuzz-bin", default=None,
                        help="path to libFuzzer binary build/minicc_fuzz (auto-detected if present)")
    parser.add_argument("--corpus-dir", default=None,
                        help="persistent libFuzzer corpus directory")
    parser.add_argument("--bug-dir", default="bugs",
                        help="directory for archived reproducers")
    parser.add_argument("--mode", default="all",
                        choices=["all", "both", "csmith", "csmith-c23",
                                 "c23", "asm", "fuzz", "rt"],
                        help="which fuzzer engine(s) to run")
    parser.add_argument("--duration-min", type=float, default=60.0,
                        help="total fuzzing budget in minutes")
    parser.add_argument("--workers", type=int, default=os.cpu_count() or 2,
                        help="parallel worker threads per phase")
    parser.add_argument("--max-same-sig", type=int, default=3,
                        help="archive at most N reproducers per signature (0 = unlimited)")
    parser.add_argument("--minimize", action="store_true",
                        help="run cvise on saved C reproducers after fuzzing")
    parser.add_argument("--minimize-budget-sec", type=int, default=900,
                        help="total wall-clock budget for minimization")
    parser.add_argument("--summary-md", default=None,
                        help="write a Markdown report to this path")
    args = parser.parse_args(argv)

    if args.workers < 1:
        parser.error("--workers must be >= 1")
    if args.duration_min <= 0:
        parser.error("--duration-min must be > 0")
    if args.max_same_sig < 0:
        parser.error("--max-same-sig must be >= 0")
    if args.minimize_budget_sec < 0:
        parser.error("--minimize-budget-sec must be >= 0")
    return args


def main(argv=None):
    args = parse_args(argv)
    fuzzer = CloudFuzzer(args)
    log("MiniCC cloud fuzzer (6-engine)")
    log("  minicc : %s" % fuzzer.minicc)
    log("  bugs   : %s" % fuzzer.bug_dir)
    log("  mode   : %s" % args.mode)
    log("  budget : %s min, %d worker(s)" % (args.duration_min, args.workers))
    if not fuzzer.check_toolchain():
        log("[fail] toolchain check failed; aborting")
        return 2
    try:
        return fuzzer.run()
    except KeyboardInterrupt:
        log("\n[info] interrupted")
        return 0


if __name__ == "__main__":
    sys.exit(main())
