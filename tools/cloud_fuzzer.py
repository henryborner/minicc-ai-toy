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

"""Cloud fuzzer for MiniCC.

A single self-contained differential fuzzer for the MiniCC i386 C23 compiler.
It runs up to four independent hunts inside one total time budget:

* Stock Csmith (C99) -- random C99 programs from ``csmith`` are compiled with
  ``gcc -m32`` plus UBSan, then with MiniCC ``-O0`` and ``-O1``, linked with
  ``gcc -m32 -no-pie``, and compared on exit code and ``checksum = ...``.
* Csmith-C23 (C11/C17/C23 upgrader) -- real stock Csmith C99 programs upgraded
  in-place by ``tools/csmith_modern.py`` (``nullptr``, ``auto``, ``typeof``,
  ``typeof_unqual``, ``_Alignas``, ``{}``, ``0b`` / digit separators,
  ``[[maybe_unused]]``, labels before declarations/end-of-block, ``_Generic``,
  plus a live-state C23 mixer) and diffed against ``gcc-14 -m32 -std=c23``
  plus UBSan, linking MiniCC's ``rt_bitint.o`` and ``rt_complex.o``.
* Modern-C (standalone C11/C17/C23) -- UB-free deep torture programs covering
  ``_BitInt(3..256)``, ``_Complex``, x87/IEEE-754 FP, ``<stdbit.h>``,
  ``<stdckdint.h>``, typed ``enum : T``, ``constexpr``, C11 anonymous structs/
  unions, VLAs, ``_Atomic``, and ``va_list``, diffed against ``gcc-14 -std=c23``.
* Dual-syntax inline-asm differential -- random AT&T and Intel inline-asm
  programs compiled by MiniCC ``-O0`` / ``-O1`` and by ``clang -m32 -O2``,
  disassembled for ``(bad)`` bytes, linked and executed natively.

Every failure is archived with the exact reproducer command line.  With
``--minimize`` the saved ``.c`` reproducers are shrunk with ``cvise`` while
staying interesting, and a mobile friendly Markdown report is emitted for
``$GITHUB_STEP_SUMMARY``.

Exit status is 0 for a normal run, even when bugs were found: a hunt that finds
bugs is a successful hunt.  A non-zero status means the toolchain or the MiniCC
binary is missing or broken.
"""

from __future__ import annotations

import argparse
import collections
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

import csmith_modern  # noqa: E402

CSMITH_INCLUDE = "/usr/include/csmith"
CSMITH_FLAGS = [
    "--no-packed-struct",
    "--max-funcs", "6",
    "--max-block-depth", "3",
    "--max-expr-complexity", "6",
]
REF_RUN_TIMEOUT = 2.0
MINICC_RUN_TIMEOUT = 10.0
ASM_RUN_TIMEOUT = 3.0
COMPILE_TIMEOUT = 120
MAX_EMBED_BYTES = 4000
MAX_EMBED_FILES = 10
MAX_EMBED_TOTAL = 20000

ASM_FUNCS_PER_PROGRAM = 4
CSMITH_SHARE = 0.75
ALL_SHARES = (
    ("csmith", 0.30),
    ("csmith-c23", 0.35),
    ("c23", 0.20),
    ("asm", 0.15),
)
FAMILIES = ("csmith", "csmith-c23", "c23", "asm")
C23_MODES = ("all", "csmith-c23", "c23")
CSMITH_MODES = ("all", "both", "csmith", "csmith-c23")
ASM_MODES = ("all", "both", "asm")

ALU_OPS = ["add", "sub", "and", "or", "xor", "adc", "sbb"]
SHIFT_OPS = ["shl", "shr", "sar", "rol", "ror"]
CONDS = ["e", "ne", "l", "le", "g", "ge", "b", "be", "a", "ae", "s", "ns"]
# `bt`/`bts`/`btr`/`btc` only define CF; OF/SF/ZF/PF/AF are undefined
# afterwards, so a `setl`/`setz`/`sets`/`seto` consumer would read garbage.
# Every bit-test template must therefore use a CF-only condition.
BIT_CONDS = ["c", "b", "nc", "ae"]
ASM_KINDS = ["alu", "shift", "cl", "bit", "cmov", "bsx", "x87", "sib"]
ASM_NL = "\\n\\t"


# --------------------------------------------------------------------------
# small helpers
# --------------------------------------------------------------------------
def log(message):
    print(message, flush=True)


def tail(text, limit=3000):
    return (text or "")[-limit:]


def run_quiet(cmd, timeout, cwd=None):
    """Run a command and return CompletedProcess with text output."""
    return subprocess.run(
        [str(part) for part in cmd],
        cwd=str(cwd) if cwd else None,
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


# --------------------------------------------------------------------------
# fuzzer
# --------------------------------------------------------------------------
class CloudFuzzer:
    def __init__(self, args):
        self.args = args
        self.repo_dir = pathlib.Path(__file__).resolve().parent.parent
        self.minicc = pathlib.Path(args.minicc).resolve()
        self.bug_dir = pathlib.Path(args.bug_dir).resolve()
        self.gcc = shutil.which("gcc")
        self.gcc_c23 = None
        self.clang = shutil.which("clang")
        self.objdump = shutil.which("objdump")
        self.csmith = shutil.which("csmith")
        self.cvise = shutil.which("cvise")
        self.rt_dir = None
        self.rt_objs = []

        self.lock = threading.Lock()
        self.stats = {
            "csmith": {"tested": 0, "filtered": 0, "valid": 0, "pass": 0,
                       "archived": 0, "dedup": 0},
            "csmith-c23": {"tested": 0, "filtered": 0, "valid": 0, "pass": 0,
                           "archived": 0, "dedup": 0},
            "c23": {"tested": 0, "filtered": 0, "valid": 0, "pass": 0,
                    "archived": 0, "dedup": 0},
            "asm": {"tested": 0, "pass": 0, "archived": 0, "dedup": 0},
        }
        self.signatures = collections.Counter()
        self.samples = {}
        self.minimized = []
        self.started = time.time()
        self.last_report = [0.0]

    def _find_gcc_c23(self):
        """Find a 32-bit GCC with ISO C23 + UBSan support (e.g. gcc-14)."""
        raw = [
            os.environ.get("MINICC_C23_GCC"),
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
        self.rt_dir = pathlib.Path(tempfile.mkdtemp(prefix="minicc-c23rt-"))
        objs = []
        for src in rt_sources:
            obj = self.rt_dir / (src.stem + ".o")
            try:
                out = run_quiet(
                    [self.clang, "-m32", "-O2", "-w", "-c", str(src),
                     "-o", str(obj)],
                    timeout=60)
            except (OSError, subprocess.SubprocessError) as exc:
                return "Failed to compile %s: %r" % (src.name, exc)
            if out.returncode != 0:
                return ("Failed to compile %s:\n%s"
                        % (src.name, tail(out.stdout + out.stderr, 800)))
            objs.append(str(obj))
        self.rt_objs = objs
        return None

    def _cleanup_runtime(self):
        if self.rt_dir:
            shutil.rmtree(self.rt_dir, ignore_errors=True)
            self.rt_dir = None
            self.rt_objs = []

    # ---------------------------------------------------------------- setup
    def check_toolchain(self):
        """Fail loudly only when the environment itself cannot work."""
        problems = []
        if not self.minicc.is_file():
            problems.append("MiniCC binary not found: %s" % self.minicc)
        elif not os.access(str(self.minicc), os.X_OK):
            problems.append("MiniCC binary is not executable: %s" % self.minicc)
        else:
            try:
                probe = self.minicc.parent / "_minicc_probe_.c"
                probe.write_text("int main(void) { return 0; }\n",
                                 encoding="utf-8")
                try:
                    out = run_quiet([str(self.minicc), "-O0", "-c", str(probe),
                                     "-o", str(probe.with_suffix(".o"))],
                                    timeout=60)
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

        if self.args.mode in CSMITH_MODES:
            if not self.csmith:
                problems.append("csmith not found in PATH")
        if self.args.mode in ("all", "both", "csmith", "asm"):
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
            match = re.search(r"(error|fatal error):\s*(.+)", line)
            if match:
                return "%s [%s]: %s" % (kind, mode_token,
                                        slug(match.group(2), 90))
        return "%s [%s]" % (kind, mode_token)

    def save_bug(self, family, seed, kind, mode_token, source_bytes, log_text):
        """Archive a reproducer unless this signature is already saturated."""
        signature = self._signature(kind, mode_token, log_text)
        with self.lock:
            self.signatures[signature] += 1
            seen = self.signatures[signature]
            if self.args.max_same_sig and seen > self.args.max_same_sig:
                self.stats[family]["dedup"] += 1
                return None

            stem = "%s_%s_seed%d" % (kind, mode_token, seed)
            src_path = self.bug_dir / (stem + ".c")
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

    def _diff_c_program(self, family, seed, blob, scratch, oracle_gcc,
                        std_flags, inc_flags, rt_objs, repro_gen_cmd,
                        family_desc):
        """Diff one C program: oracle_gcc (+ UBSan) vs MiniCC -O0 and -O1."""
        src = scratch / ("%s_seed%d.c" % (family.replace("-", "_"), seed))
        if isinstance(blob, bytes):
            src.write_bytes(blob)
        else:
            src.write_text(blob, encoding="utf-8")

        with self.lock:
            self.stats[family]["tested"] += 1

        ref_bin = scratch / ("ref_%s_%d" % (family.replace("-", "_"), seed))
        ref_cmd = [oracle_gcc, "-m32", *std_flags, "-O0", "-w", *inc_flags,
                   "-fsanitize=undefined", "-fno-sanitize-recover=all",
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

        link_gcc = self.gcc or oracle_gcc
        std_str = (" ".join(std_flags) + " ") if std_flags else ""
        inc_str = (" ".join(inc_flags) + " ") if inc_flags else ""
        rt_hint = ("rt_bitint.o rt_complex.o " if rt_objs else "")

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
                % (self.minicc, opt, inc_str),
                "  %s -m32 -no-pie -w bug.o %s-lm -o bug && ./bug"
                % (link_gcc, rt_hint),
                "  %s -m32 %s-O0 -w %s-fsanitize=undefined "
                "-fno-sanitize-recover=all bug.c -lm -o ref && ./ref"
                % (oracle_gcc, std_str, inc_str),
                "",
            ]
            try:
                build = run_quiet([str(self.minicc), opt, *inc_flags,
                                   "-c", str(src), "-o", str(obj)],
                                  timeout=COMPILE_TIMEOUT)
            except subprocess.SubprocessError as exc:
                log_lines += ["MiniCC invocation failed: %r" % (exc,)]
                self.save_bug(family, seed, "compile-error", mode_token,
                              blob, "\n".join(log_lines))
                continue
            if build.returncode != 0:
                log_lines += [
                    "MiniCC compile FAILED (exit %d)" % build.returncode,
                    tail(build.stdout + build.stderr), "",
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

    def csmith_once(self, seed, scratch):
        """Generate one stock Csmith C99 program and diff against gcc -m32."""
        try:
            gen = subprocess.run(
                [self.csmith, *CSMITH_FLAGS, "--seed", str(seed)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120,
            )
        except (OSError, subprocess.SubprocessError):
            return
        if gen.returncode != 0 or not gen.stdout:
            return
        self._diff_c_program(
            family="csmith",
            seed=seed,
            blob=gen.stdout,
            scratch=scratch,
            oracle_gcc=self.gcc,
            std_flags=[],
            inc_flags=["-I" + CSMITH_INCLUDE],
            rt_objs=[],
            repro_gen_cmd="csmith %s --seed %d > bug.c"
                          % (" ".join(CSMITH_FLAGS), seed),
            family_desc="csmith C99 differential (MiniCC vs gcc -m32 + UBSan)",
        )

    def csmith_c23_once(self, seed, scratch):
        """Upgrade one stock Csmith program to C11/C17/C23 and diff."""
        try:
            gen = subprocess.run(
                [self.csmith, *CSMITH_FLAGS, "--seed", str(seed)],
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
            repro_gen_cmd="python3 tools/csmith_modern.py --mode csmith-c23 "
                          "--seed %d > bug.c" % seed,
            family_desc="csmith-c23 differential (MiniCC vs gcc -m32 "
                        "-std=c23 + UBSan)",
        )

    def c23_once(self, seed, scratch):
        """Generate one standalone Modern-C (C11/C17/C23) program and diff."""
        src_text = csmith_modern.generate_c23_program(seed, num_funcs=16)
        self._diff_c_program(
            family="c23",
            seed=seed,
            blob=src_text,
            scratch=scratch,
            oracle_gcc=self.gcc_c23,
            std_flags=["-std=c23"],
            inc_flags=[],
            rt_objs=self.rt_objs,
            repro_gen_cmd="python3 tools/csmith_modern.py --mode c23 "
                          "--seed %d > bug.c" % seed,
            family_desc="modern-c C11/C17/C23 differential (MiniCC vs gcc "
                        "-m32 -std=c23 + UBSan)",
        )

    # ---------------------------------------------------------------- asm
    @staticmethod
    def asm_text(dialect, lines):
        head = [".att_syntax prefix"] if dialect == "att" else []
        return ASM_NL.join(head + lines)

    def emit_asm_func(self, rng, idx, dialect):
        """Return (C source for one inline-asm test function, printed call)."""
        kind = rng.choice(ASM_KINDS)

        if kind == "alu":
            op = rng.choice(ALU_OPS)
            pre = ["stc"] if op in ("adc", "sbb") else []
            if dialect == "att":
                body = self.asm_text(dialect,
                                     pre + ["movl %1, %0", f"{op}l %2, %0"])
            else:
                body = self.asm_text(dialect,
                                     pre + ["mov %0, %1", f"{op} %0, %2"])
            src = ('static int f%d(int a, int b)\n{\n    int r;\n'
                   '    __asm__ __volatile__("%s"\n'
                   '                     : "=&r"(r) : "r"(a), "r"(b) : "cc");\n'
                   '    return r;\n}\n') % (idx, body)
            return src, "f%d(%d, %d)" % (idx, rng.randrange(-5000, 5000),
                                         rng.randrange(1, 4096))

        if kind == "shift":
            op = rng.choice(SHIFT_OPS)
            imm = rng.randrange(0, 32)
            if dialect == "att":
                body = self.asm_text(dialect,
                                     ["movl %1, %0", f"{op}l ${imm}, %0"])
            else:
                body = self.asm_text(dialect,
                                     ["mov %0, %1", f"{op} %0, {imm}"])
            src = ('static int f%d(int a)\n{\n    int r;\n'
                   '    __asm__ __volatile__("%s"\n'
                   '                     : "=&r"(r) : "r"(a) : "cc");\n'
                   '    return r;\n}\n') % (idx, body)
            return src, "f%d(0x%08X)" % (idx, rng.getrandbits(32))

        if kind == "cl":
            op = rng.choice(SHIFT_OPS)
            imm = rng.randrange(0, 32)
            if dialect == "att":
                body = self.asm_text(dialect,
                                     ["movl %1, %0", f"movl ${imm}, %%ecx",
                                      f"{op}l %%cl, %0"])
            else:
                body = self.asm_text(dialect,
                                     ["mov %0, %1", f"mov ecx, {imm}",
                                      f"{op} %0, cl"])
            src = ('static int f%d(int a)\n{\n    int r;\n'
                   '    __asm__ __volatile__("%s"\n'
                   '                     : "=&r"(r) : "r"(a) : "ecx", "cc");\n'
                   '    return r;\n}\n') % (idx, body)
            return src, "f%d(0x%08X)" % (idx, rng.getrandbits(32))

        if kind == "bit":
            bit = rng.randrange(0, 32)
            cc = rng.choice(BIT_CONDS)
            if dialect == "att":
                body = self.asm_text(dialect,
                                     [f"btl ${bit}, %1", f"set{cc} %0"])
            else:
                body = self.asm_text(dialect,
                                     [f"bt %1, {bit}", f"set{cc} %0"])
            src = ('static int f%d(unsigned v)\n{\n    unsigned char c;\n'
                   '    __asm__ __volatile__("%s"\n'
                   '                     : "=q"(c) : "r"(v) : "cc");\n'
                   '    return (int)c;\n}\n') % (idx, body)
            return src, "f%d(0x%08X)" % (idx, rng.getrandbits(32))

        if kind == "cmov":
            cc = rng.choice(CONDS)
            if dialect == "att":
                body = self.asm_text(dialect,
                                     ["cmpl %2, %1", f"cmov{cc}l %2, %0"])
            else:
                body = self.asm_text(dialect,
                                     ["cmp %1, %2", f"cmov{cc} %0, %2"])
            src = ('static int f%d(int a, int b)\n{\n    int r;\n'
                   '    __asm__ __volatile__("%s"\n'
                   '                     : "=&r"(r) : "0"(a), "r"(b) : "cc");\n'
                   '    return r;\n}\n') % (idx, body)
            return src, "f%d(%d, %d)" % (idx, rng.randrange(-1000, 1000),
                                         rng.randrange(-1000, 1000))

        if kind == "bsx":
            op = rng.choice(["bsf", "bsr"])
            if dialect == "att":
                body = self.asm_text(dialect, [f"{op} %1, %0"])
            else:
                body = self.asm_text(dialect, [f"{op} %0, %1"])
            src = ('static int f%d(unsigned v)\n{\n    unsigned r;\n'
                   '    __asm__ __volatile__("%s"\n'
                   '                     : "=&r"(r) : "r"(v | 1u) : "cc");\n'
                   '    return (int)r;\n}\n') % (idx, body)
            return src, "f%d(0x%08X)" % (idx, rng.getrandbits(32))

        if kind == "x87":
            if dialect == "att":
                body = self.asm_text(
                    dialect, ["flds (%0)", "fadds 4(%0)", "fstps 8(%0)"])
            else:
                body = self.asm_text(
                    dialect, ["fld dword ptr [%0]",
                              "fadd dword ptr [%0+4]",
                              "fstp dword ptr [%0+8]"])
            src = ('static int f%d(float a, float b)\n{\n    float v[4];\n'
                   '    v[0] = a;\n    v[1] = b;\n    v[2] = 0.0f;\n'
                   '    v[3] = 0.0f;\n'
                   '    __asm__ __volatile__("%s"\n'
                   '                     : : "r"(&v[0]) : "st", "memory");\n'
                   '    return (int)(v[2] * 1000.0f);\n}\n') % (idx, body)
            return src, "f%d(%d.5f, %d.25f)" % (idx, rng.randrange(1, 100),
                                                rng.randrange(1, 100))

        # sib: memory operand with base + scaled index
        if dialect == "att":
            body = self.asm_text(dialect, ["movl (%1,%2,4), %0",
                                           "addl %3, %0"])
        else:
            body = self.asm_text(dialect, ["mov %0, [%1 + %2*4]",
                                           "add %0, %3"])
        src = ('static int f%d(const int *p, int idx, int extra)\n'
               '{\n    int r;\n'
               '    __asm__ __volatile__("%s"\n'
               '                     : "=&r"(r) : "r"(p), "r"(idx),'
               ' "r"(extra));\n'
               '    return r;\n}\n') % (idx, body)
        return src, "__SIB__%d" % idx

    def generate_asm_program(self, rng, dialect, nfuncs):
        parts = ["#include <stdio.h>\n\n"]
        calls = []
        for idx in range(nfuncs):
            src, call = self.emit_asm_func(rng, idx, dialect)
            parts.append(src)
            if call.startswith("__SIB__"):
                parts.append(
                    ("static int sib_case_%d(void)\n{\n"
                     "    int arr[8];\n"
                     "    int i;\n"
                     "    for (i = 0; i < 8; i++)\n"
                     "        arr[i] = i * 3 + 1;\n"
                     "    return f%d(arr, 2, 5);\n}\n") % (idx, idx))
                calls.append("sib_case_%d()" % idx)
            else:
                calls.append(call)
        parts.append("\nint main(void)\n{\n")
        for idx, call in enumerate(calls):
            parts.append('    printf("%d: %%d\\n", %s);\n' % (idx, call))
        parts.append("    return 0;\n}\n")
        return "".join(parts)

    def asm_once(self, seed, dialect, scratch):
        """Build, disassemble, link and run one dual-syntax program."""
        rng = random.Random(seed)
        src_text = self.generate_asm_program(rng, dialect,
                                             ASM_FUNCS_PER_PROGRAM)
        src = scratch / ("asm_%d.c" % seed)
        src.write_text(src_text, encoding="utf-8")
        with self.lock:
            self.stats["asm"]["tested"] += 1

        masm = ["-masm=intel"] if dialect == "intel" else []
        results = {}
        for name, is_minicc, opt in (("MiniCC -O0", True, "-O0"),
                                     ("MiniCC -O1", True, "-O1"),
                                     ("clang -O2", False, "-O2")):
            obj = scratch / ("%s_%d.o" % (name.replace(" ", "").lower(), seed))
            binp = scratch / ("%s_%d"
                              % (name.replace(" ", "").lower(), seed))
            if is_minicc:
                cmd = [str(self.minicc), opt, *masm, "-c", str(src),
                       "-o", str(obj)]
                shown = "%s %s %s -c bug.c -o bug.o" % (
                    self.minicc, opt, " ".join(masm))
            else:
                cmd = [self.clang, "-m32", "-O2", "-w", *masm, "-c", str(src),
                       "-o", str(obj)]
                shown = "%s -m32 -O2 -w %s -c %s -o bug.o" % (
                    self.clang, " ".join(masm), src.name)
            try:
                build = run_quiet(cmd, timeout=COMPILE_TIMEOUT)
            except subprocess.SubprocessError as exc:
                self.save_bug_for_asm(seed, dialect, src_text, "compile-error",
                                      "MiniCC", "%s\n\ninvocation failed: %r"
                                      % (shown, exc))
                return
            if build.returncode != 0:
                self.save_bug_for_asm(
                    seed, dialect, src_text, "compile-error", name,
                    "reproduce:\n  %s\nexit %d\n\n%s"
                    % (shown, build.returncode,
                       tail(build.stdout + build.stderr)))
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
                    % (self.minicc, name.split()[-1], " ".join(masm),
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

    # ------------------------------------------------------------- workers
    def _csmith_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="csmith-w%d-"
                                                % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                self.csmith_once(rng.randrange(1, 2 ** 31 - 1), scratch)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001 - keep other workers alive
            log("[warn] csmith worker %d stopped: %r" % (worker_id, exc))
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def _csmith_c23_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="csmithc23-w%d-"
                                                % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                self.csmith_c23_once(rng.randrange(1, 2 ** 31 - 1), scratch)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001 - keep other workers alive
            log("[warn] csmith-c23 worker %d stopped: %r" % (worker_id, exc))
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def _c23_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="c23-w%d-"
                                                % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                self.c23_once(rng.randrange(1, 2 ** 31 - 1), scratch)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001 - keep other workers alive
            log("[warn] c23 worker %d stopped: %r" % (worker_id, exc))
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    def _asm_worker(self, worker_id, deadline):
        scratch = pathlib.Path(tempfile.mkdtemp(prefix="asm-w%d-"
                                                % worker_id))
        rng = random.Random()
        try:
            while time.time() < deadline:
                seed = rng.randrange(1, 2 ** 31 - 1)
                dialect = rng.choice(["att", "intel"])
                self.asm_once(seed, dialect, scratch)
                self.progress(worker_id)
        except Exception as exc:  # noqa: BLE001 - keep other workers alive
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
            parts.append("asm t=%d p=%d b=%d"
                         % (asm["tested"], asm["pass"], asm["archived"]))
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
            "csmith": (self._csmith_worker, "csmith (C99)"),
            "csmith-c23": (self._csmith_c23_worker, "csmith-c23 (C11/C17/C23)"),
            "c23": (self._c23_worker, "modern-c (C11/C17/C23)"),
            "asm": (self._asm_worker, "inline-asm"),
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
                # "all": run all 4 engines inside the total budget.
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
        """Write a cvise interestingness test for one archived reproducer.

        The test exits 0 only when the candidate file still fails in the same
        way (same family, same failing step, same failure class) as the
        original reproducer.  Without that fingerprint cvise happily "reduces"
        an inline-asm mismatch into an unrelated empty-asm compile error.
        """
        masm = "-masm=intel" if meta["dialect"] == "intel" else ""
        oracle_gcc = self.gcc_c23 if meta["family"] in ("csmith-c23", "c23") \
            else self.gcc
        link_gcc = self.gcc or oracle_gcc
        rt_str = " ".join(shlex.quote(obj) for obj in self.rt_objs) \
            if meta["family"] in ("csmith-c23", "c23") else ""
        std_flag = "-std=c23" if meta["family"] in ("csmith-c23", "c23") else ""
        inc_flag = ("-I" + CSMITH_INCLUDE) \
            if meta["family"] in ("csmith", "csmith-c23") else ""
        body = """#!/bin/sh
# cvise interestingness test for a MiniCC fuzz reproducer.
# Exit 0 means: this file still shows the SAME failure class.
set -u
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
    # Reference oracle: gcc -m32 (+ -std=c23 for modern modes) + UBSan
    # must run clean and print a checksum.
    "$ORACLE" -m32 $STD -O0 -w $INC -fsanitize=undefined \\
        -fno-sanitize-recover=all "$SRC" -lm -o "$TMP/ref" \\
        >"$TMP/ref.log" 2>&1 || exit 1
    timeout 2 "$TMP/ref" >"$TMP/ref.out" 2>/dev/null || exit 1
    grep -q 'checksum = ' "$TMP/ref.out" || exit 1

    "$MINICC" "$MODE" $INC -c "$SRC" -o "$TMP/m.o" \\
        >"$TMP/m.log" 2>&1 || CLASS=compile-error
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
    # Keep the bug in its family: a reduction that deletes the inline
    # assembly is not the bug this fuzzer is hunting.
    grep -q '__asm__' "$SRC" || exit 1
    # One clang build doubles as the oracle and as an undefined-behaviour
    # gate: a reduced file that trips a UB-shaped warning is not interesting.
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
       shlex.quote(self.clang or ""), shlex.quote(str(self.minicc)),
       shlex.quote(self.objdump or ""), shlex.quote(rt_str))
        path.write_text(body, encoding="utf-8", newline="\n")
        os.chmod(path, 0o755)

    @staticmethod
    def _bug_meta(path):
        """Describe an archived reproducer: family, dialect, kind, step, mode."""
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
        """Recover (family, mode token) from an archived reproducer name.

        Archived names look like ``<kind>_<mode>_seed<S>.c`` where ``mode`` is:
          * ``O0`` / ``O1`` for stock Csmith (C99)
          * ``csmithc23-O0`` / ``csmithc23-O1`` for Csmith-C23
          * ``c23-O0`` / ``c23-O1`` for standalone Modern-C (C11/C17/C23)
          * ``att`` / ``intel`` for inline asm
        """
        stem = pathlib.Path(name).stem.rsplit("_seed", 1)[0]
        mode_token = stem.rsplit("_", 1)[-1]
        if mode_token in ("att", "intel"):
            family = "asm"
        elif mode_token.startswith("csmithc23-"):
            family = "csmith-c23"
        elif mode_token.startswith("c23-"):
            family = "c23"
        else:
            family = "csmith"
        return family, mode_token

    @staticmethod
    def _kind_of(name):
        stem = pathlib.Path(name).stem.rsplit("_seed", 1)[0]
        return stem.rsplit("_", 1)[0]

    @staticmethod
    def _rank(path):
        """Order minimization work: semantic bugs first, small files first."""
        kind = CloudFuzzer._kind_of(path.name)
        priority = {
            "checksum-mismatch": 0,
            "output-mismatch": 1,
            "bad-encoding": 2,
            "run-timeout": 3,
            "link-error": 4,
            "compile-error": 5,
        }.get(kind, 6)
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
            if meta["family"] == "asm" and meta["step"] != "minicc":
                # "clang rejects what MiniCC accepts" cases have no reliable
                # cvise interestingness test; keep the original file.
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
                        log("  (per-file budget reached, keeping best "
                            "reduction)")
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
                    log("  cvise produced no output")
                    continue
                candidate = target.read_text(encoding="utf-8",
                                             errors="replace")
                if len(candidate) >= len(original):
                    log("  no smaller result (%d bytes); keeping original"
                        % len(candidate))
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
                    log("  verification failed; discarding minimized result")
                    continue
                if verify.returncode != 0:
                    log("  minimized file no longer reproduces; discarding")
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
        lines = []
        lines.append("# MiniCC cloud fuzz report\n")
        lines.append("| Field | Value |")
        lines.append("|---|---|")
        lines.append("| Commit | `%s` |" % commit)
        lines.append("| Mode | `%s` |" % self.args.mode)
        if self.args.mode == "all":
            lines.append("| Time split | %s |" % " / ".join(
                "%.0f%% %s" % (share * 100, fam) for fam, share in ALL_SHARES))
        elif self.args.mode == "both":
            lines.append("| Time split | %.0f%% Csmith / %.0f%% inline-asm |"
                         % (CSMITH_SHARE * 100, (1 - CSMITH_SHARE) * 100))
        if self.gcc_c23:
            lines.append("| C23 oracle | `%s` |" % self.gcc_c23)
        lines.append("| Duration requested | %s min |"
                     % self.args.duration_min)
        lines.append("| Wall clock | %.1f s |" % elapsed)
        lines.append("| Workers | %d |" % self.args.workers)
        lines.append("| Max reproducers per signature | %s |"
                     % ("unlimited" if not self.args.max_same_sig
                        else self.args.max_same_sig))
        lines.append("| Csmith (C99) tested / valid / pass | %d / %d / %d |"
                     % (csmith["tested"], csmith["valid"], csmith["pass"]))
        lines.append("| Csmith (C99) archived / dedup-filtered | %d / %d |"
                     % (csmith["archived"], csmith["dedup"]))
        lines.append("| Csmith-C23 tested / valid / pass | %d / %d / %d |"
                     % (csmith_c23["tested"], csmith_c23["valid"],
                        csmith_c23["pass"]))
        lines.append("| Csmith-C23 archived / dedup-filtered | %d / %d |"
                     % (csmith_c23["archived"], csmith_c23["dedup"]))
        lines.append("| Modern-C (C23) tested / valid / pass | %d / %d / %d |"
                     % (c23["tested"], c23["valid"], c23["pass"]))
        lines.append("| Modern-C (C23) archived / dedup-filtered | %d / %d |"
                     % (c23["archived"], c23["dedup"]))
        lines.append("| Inline-asm tested / pass | %d / %d |"
                     % (asm["tested"], asm["pass"]))
        lines.append("| Inline-asm archived / dedup-filtered | %d / %d |"
                     % (asm["archived"], asm["dedup"]))
        lines.append("| Minimized reproducers | %d |" % len(self.minimized))
        lines.append("")

        total = sum(snapshot[f]["archived"] for f in FAMILIES)
        if total == 0:
            lines.append("## Result\n")
            lines.append("No differential failure was observed in this run.")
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
            if self.args.minimize_budget_sec:
                lines.append(
                    "_Each file was reduced with `cvise` and re-checked so it "
                    "still reproduces. Files larger than %d bytes are not "
                    "inlined._\n" % MAX_EMBED_BYTES)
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

        lines.append("## Reproducer commands\n")
        lines.append("```sh")
        lines.append("# Stock Csmith (C99) differential")
        lines.append("gcc -m32 -O0 -w -I%s -fsanitize=undefined \\" % CSMITH_INCLUDE)
        lines.append("    -fno-sanitize-recover=all bug.c -lm -o ref && ./ref")
        lines.append("./build/minicc_host -O0 -I%s -c bug.c -o bug.o"
                     % CSMITH_INCLUDE)
        lines.append("gcc -m32 -no-pie bug.o -lm -o bug && ./bug")
        lines.append("")
        lines.append("# Csmith-C23 / Modern-C (C11/C17/C23) differential")
        lines.append("gcc-14 -m32 -std=c23 -O0 -w -I%s -fsanitize=undefined \\"
                     % CSMITH_INCLUDE)
        lines.append("    -fno-sanitize-recover=all bug.c -lm -o ref && ./ref")
        lines.append("clang -m32 -O2 -w -c rt/rt_bitint.c -o rt_bitint.o")
        lines.append("clang -m32 -O2 -w -c rt/rt_complex.c -o rt_complex.o")
        lines.append("./build/minicc_host -O0 -I%s -c bug.c -o bug.o"
                     % CSMITH_INCLUDE)
        lines.append("gcc -m32 -no-pie bug.o rt_bitint.o rt_complex.o -lm -o bug && ./bug")
        lines.append("")
        lines.append("# Dual-syntax inline asm (add -masm=intel for Intel)")
        lines.append("clang -m32 -O2 -w -c bug.c -o clang.o")
        lines.append("gcc -m32 -no-pie clang.o -o cfg && ./cfg")
        lines.append("./build/minicc_host -O1 -c bug.c -o bug.o")
        lines.append("objdump -d -M intel bug.o | grep '(bad)'")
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
        description="MiniCC cloud fuzzer: stock Csmith (C99), Csmith-C23, "
                    "standalone Modern-C (C11/C17/C23), and dual-syntax "
                    "inline-asm differential testing.",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    parser.add_argument("--minicc", default="build/minicc_host",
                        help="path to the MiniCC host compiler binary")
    parser.add_argument("--bug-dir", default="bugs",
                        help="directory for archived reproducers")
    parser.add_argument("--mode", default="all",
                        choices=["all", "both", "csmith", "csmith-c23",
                                 "c23", "asm"],
                        help="which fuzzer(s) to run")
    parser.add_argument("--duration-min", type=float, default=60.0,
                        help="total fuzzing budget in minutes")
    parser.add_argument("--workers", type=int, default=os.cpu_count() or 2,
                        help="parallel worker threads per phase")
    parser.add_argument("--max-same-sig", type=int, default=3,
                        help="archive at most N reproducers per signature "
                             "(0 = unlimited)")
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
    log("MiniCC cloud fuzzer")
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
