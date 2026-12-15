#!/usr/bin/env python3
"""Compositional Modern-C (ISO C11 / C17 / C23) differential generator for MiniCC.

100% original MIT code, Python 3 standard library only.

Designed for continuous 24/7 fuzzing with high structural entropy and minimal
preconceptions:

1. ``c23`` (Compositional Random C11/C17/C23 AST & Type-Matrix Generator):
   For every seed, synthesizes a fresh random type universe (all standard
   integer types, arbitrary-width signed/unsigned ``_BitInt(2..256)``,
   ``float``/``double``, ``float/double _Complex``, fixed-underlying
   ``enum : T``, ``_Atomic`` over integers/floats/doubles/bools/pointers/
   forward-declared structs, normal & ``__attribute__((packed))`` structs with
   arbitrary bit-fields wrapped in guard-byte canaries, unions, anonymous
   aggregates, 1D/2D VLAs and VLA pointers) and builds recursive expression
   trees, cross-type implicit conversions, compound assignments with
   side-effecting lvalues, multi-term comma chains, variadic/by-value/mixed-type
   calls, ``setjmp``/``longjmp`` frames, ``constexpr``/``#if``/line-splice
   compile-time checks, ``<stdbit.h>``, and ``<stdckdint.h>``.

2. ``csmith-c23`` (Deep Csmith -> C11/C17/C23 Semantic Upgrader):
   Takes a real UB-free program from stock ``csmith`` (including
   ``--packed-struct`` by rewriting ``#pragma pack(1)`` blocks to GNU
   ``__attribute__((packed))`` so both GCC and MiniCC honor exact packing),
   upgrades declarations/literals/controls to C23, and injects live
   compositional C23 blocks directly inside Csmith's functions as well as
   ``main()``.

CLI usage:
    python3 tools/csmith_modern.py --mode c23 --seed 42 > test.c
    python3 tools/csmith_modern.py --mode csmith-c23 --seed 42 > test.c
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys

MASK64 = (1 << 64) - 1


class Rng:
    """Deterministic SplitMix64 PRNG."""

    def __init__(self, seed: int):
        self.s = seed & MASK64

    def next64(self) -> int:
        self.s = (self.s + 0x9E3779B97F4A7C15) & MASK64
        z = self.s
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK64
        return (z ^ (z >> 31)) & MASK64

    def rnd(self, n: int) -> int:
        return self.next64() % n

    def randint(self, lo: int, hi: int) -> int:
        return lo + self.rnd(hi - lo + 1)

    def pick(self, seq):
        return seq[self.rnd(len(seq))]

    def chance(self, pct: int) -> bool:
        return self.rnd(100) < pct

    def getbits(self, bits: int) -> int:
        v = 0
        got = 0
        while got < bits:
            v |= self.next64() << got
            got += 64
        return v & ((1 << bits) - 1)


def _bin_literal(value: int, bits: int) -> str:
    s = format(value & ((1 << bits) - 1), "0%db" % bits)
    groups = [s[i:i + 4] for i in range(0, bits, 4)]
    return "0b" + "'".join(groups)


def _dyadic_val(rng: Rng, neg_ok: bool = True, max_num: int = 48,
                max_shift: int = 3) -> float:
    num = rng.rnd(max_num + 1)
    if neg_ok and num and rng.chance(50):
        num = -num
    denom = 1 << rng.rnd(max_shift + 1)
    return num / denom


def _dyadic_str(rng: Rng, neg_ok: bool = True, max_num: int = 48,
                max_shift: int = 3) -> str:
    return "%.4f" % _dyadic_val(rng, neg_ok, max_num, max_shift)


def _pick_bitint_width(rng: Rng, allow_wide: bool = True,
                       min_w: int = 2) -> int:
    """Mix boundary widths with uniform random widths across 2..256."""
    edge_narrow = (2, 3, 5, 7, 8, 9, 13, 15, 16, 17, 24, 31, 32)
    edge_mid = (33, 37, 40, 48, 53, 63, 64)
    edge_wide = (65, 66, 72, 95, 96, 97, 127, 128, 129, 160, 192, 193, 255, 256)
    roll = rng.rnd(100)
    if not allow_wide:
        if roll < 50:
            cands = [w for w in edge_narrow + edge_mid if w >= min_w]
            return rng.pick(cands)
        return rng.randint(max(min_w, 2), 64)
    if roll < 22:
        cands = [w for w in edge_narrow if w >= min_w]
        return rng.pick(cands)
    if roll < 44:
        return rng.pick(edge_mid)
    if roll < 72:
        return rng.pick(edge_wide)
    return rng.randint(max(min_w, 2), 256)


# ===========================================================================
# Shared UB-free C23 preamble
# ===========================================================================

C23_HELPERS = r"""#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <setjmp.h>
#include <stdbit.h>
#include <stdckdint.h>
#include <complex.h>
#include <stdatomic.h>

typedef unsigned long long mc_u64;

static mc_u64 mc_mix(mc_u64 h, mc_u64 v)
{
    h ^= v;
    h *= 1099511628211ULL;
    return h;
}

static mc_u64 mc_dbits(double d)
{
    uint64_t u = 0;
    double t = (d == 0.0) ? 0.0 : d;
    memcpy(&u, &t, sizeof u);
    return (mc_u64)u;
}

static mc_u64 mc_fbits(float f)
{
    uint32_t u = 0;
    float t = (f == 0.0f) ? 0.0f : f;
    memcpy(&u, &t, sizeof u);
    return (mc_u64)u;
}

static mc_u64 mc_zh(mc_u64 h, double _Complex z)
{
    h = mc_mix(h, mc_dbits(creal(z)));
    h = mc_mix(h, mc_dbits(cimag(z)));
    return h;
}

static mc_u64 mc_fh(mc_u64 h, float _Complex z)
{
    h = mc_mix(h, mc_fbits(crealf(z)));
    h = mc_mix(h, mc_fbits(cimagf(z)));
    return h;
}

static mc_u64 mc_bh(mc_u64 h, unsigned _BitInt(256) v, unsigned int bits)
{
    unsigned int n = 0;
    while (n < bits) {
        h = mc_mix(h, (mc_u64)(unsigned long long)v);
        v = v >> 64;
        n += 64;
    }
    return h;
}

static mc_u64 mc_bytes(mc_u64 h, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    for (size_t i = 0; i < n; i++)
        h = mc_mix(h, (mc_u64)b[i] + ((mc_u64)i << 8));
    return h;
}

static double mc_clamp_d(double d, double lo, double hi)
{
    if (!(d >= lo)) return lo;
    if (!(d <= hi)) return hi;
    return d;
}

static int64_t mc_clamp_s64(int64_t v, int64_t lo, int64_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int mc_side_cnt = 0;
static int mc_side_idx(int mod)
{
    mc_side_cnt++;
    return (mc_side_cnt * 7 + 3) % mod;
}
"""


# ===========================================================================
# Type representation for compositional generation
# ===========================================================================

class Ty:
    """Descriptor for a C23 scalar/arithmetic type."""

    def __init__(self, kind: str, spelling: str, width: int,
                 unsigned: bool = False):
        # kind: 'bool', 'int', 'bitint', 'float', 'double', 'cfloat', 'cdouble', 'enum'
        self.kind = kind
        self.spelling = spelling
        self.width = width        # bit width (for ints/bitint/enum) or 32/64
        self.unsigned = unsigned

    @property
    def is_int_like(self) -> bool:
        return self.kind in ("bool", "int", "bitint", "enum")

    @property
    def is_wide_bitint(self) -> bool:
        return self.kind == "bitint" and self.width > 64

    @property
    def is_mid_bitint(self) -> bool:
        return self.kind == "bitint" and 32 < self.width <= 64

    @property
    def is_fp(self) -> bool:
        return self.kind in ("float", "double")

    @property
    def is_complex(self) -> bool:
        return self.kind in ("cfloat", "cdouble")

    @property
    def is_signed_int(self) -> bool:
        return self.kind in ("int", "bitint", "enum") and not self.unsigned

    def safe_signed_bound(self) -> int:
        if self.width <= 2:
            return 1
        if self.width <= 8:
            return min((1 << (self.width - 2)) - 1, 24)
        if self.width <= 16:
            return min((1 << (self.width - 2)) - 1, 2000)
        return 100000

    def fp_range(self) -> tuple[float, float]:
        """Safe finite integer range representable when converting double -> self."""
        if self.kind == "bool":
            return (-1000.0, 1000.0)
        if self.unsigned:
            if self.width >= 64:
                # Explicitly allow > 2^63 up to 2^64 - 2^12 (exact IEEE-754 double)!
                return (0.0, 18446744073709547520.0)
            if self.width >= 32:
                return (0.0, float((1 << min(self.width, 52)) - 1))
            return (0.0, float((1 << self.width) - 1))
        if self.width >= 64:
            return (-4611686018427387904.0, 4611686018427387904.0)
        if self.width >= 32:
            lim = float((1 << min(self.width - 1, 51)) - 1)
            return (-lim, lim)
        lim = float((1 << (self.width - 1)) - 1)
        return (-lim, lim)


STD_TYPES = [
    Ty("bool", "bool", 1, True),
    Ty("int", "signed char", 8, False),
    Ty("int", "unsigned char", 8, True),
    Ty("int", "short", 16, False),
    Ty("int", "unsigned short", 16, True),
    Ty("int", "int", 32, False),
    Ty("int", "unsigned int", 32, True),
    Ty("int", "int32_t", 32, False),
    Ty("int", "uint32_t", 32, True),
    Ty("int", "long long", 64, False),
    Ty("int", "unsigned long long", 64, True),
    Ty("float", "float", 32, False),
    Ty("double", "double", 64, False),
    Ty("cfloat", "float _Complex", 64, False),
    Ty("cdouble", "double _Complex", 128, False),
]


def _lit_for_type(rng: Rng, ty: Ty, small: bool = False,
                  nonzero: bool = False, high_u64: bool = False) -> str:
    """Emit a UB-free C23 literal of type `ty`."""
    if ty.kind == "bool":
        return "true" if (nonzero or rng.chance(50)) else "false"
    if ty.kind == "float":
        if nonzero:
            v = rng.pick((-4.0, -2.5, -1.5, -0.5, 0.5, 1.25, 2.0, 4.0))
            return "%.4ff" % v
        return _dyadic_str(rng, max_num=16 if small else 64, max_shift=2) + "f"
    if ty.kind == "double":
        if high_u64:
            # Exact IEEE-754 double in [2^63, 2^64 - 2^12]
            step = rng.rnd(1 << 20) * 4096
            base = (1 << 63) + (rng.rnd(1 << 20) << 42) + step
            if base >= (1 << 64) - 4096:
                base = (1 << 63) + 4096 * (1 + rng.rnd(100000))
            return "%.1f" % float(base)
        if nonzero:
            v = rng.pick((-8.0, -2.0, -0.5, 0.5, 1.0, 2.0, 4.0, 8.0))
            return "%.4f" % v
        return _dyadic_str(rng, max_num=16 if small else 128, max_shift=3)
    if ty.kind == "cfloat":
        if nonzero:
            return rng.pick(("CMPLXF(2.0f, 0.0f)", "CMPLXF(0.0f, 2.0f)",
                             "CMPLXF(1.0f, 1.0f)", "CMPLXF(2.0f, -2.0f)"))
        return "CMPLXF(%sf, %sf)" % (
            _dyadic_str(rng, max_num=12, max_shift=2),
            _dyadic_str(rng, max_num=12, max_shift=2),
        )
    if ty.kind == "cdouble":
        if nonzero:
            return rng.pick(("CMPLX(2.0, 0.0)", "CMPLX(0.0, 2.0)",
                             "CMPLX(1.0, 1.0)", "CMPLX(2.0, -2.0)"))
        return "CMPLX(%s, %s)" % (
            _dyadic_str(rng, max_num=24, max_shift=3),
            _dyadic_str(rng, max_num=24, max_shift=3),
        )
    if ty.kind == "bitint":
        if ty.unsigned:
            if small:
                v = rng.randint(1 if nonzero else 0, min(31, (1 << ty.width) - 1))
                return "((%s)%duwb)" % (ty.spelling, v)
            bits = rng.getbits(ty.width)
            if nonzero and bits == 0:
                bits = 1
            if ty.width <= 16 and rng.chance(30):
                return "((%s)%suwb)" % (ty.spelling, _bin_literal(bits, ty.width))
            return "((%s)0x%Xuwb)" % (ty.spelling, bits)
        b = min(7, ty.safe_signed_bound()) if small else ty.safe_signed_bound()
        v = rng.randint(-b, b)
        if nonzero and v == 0:
            v = rng.pick((-1, 1, 2)) if b >= 2 else 1
        return "((%s)(%dwb))" % (ty.spelling, v)
    if ty.kind == "enum":
        return "((%s)%d)" % (ty.spelling, rng.randint(1 if nonzero else 0, 7))
    # Standard integer
    if ty.unsigned:
        if small:
            v = rng.randint(1 if nonzero else 0, min(31, (1 << ty.width) - 1))
        else:
            v = rng.getbits(ty.width)
            if nonzero and v == 0:
                v = 1
        suf = "ULL" if ty.width == 64 else "U"
        if ty.width <= 16 and rng.chance(25):
            return "((%s)%s%s)" % (ty.spelling, _bin_literal(v, ty.width), suf)
        if v >= 10000 and rng.chance(30):
            s = format(v, "X")
            mid = len(s) // 2
            return "((%s)0x%s'%s%s)" % (ty.spelling, s[:mid], s[mid:], suf)
        return "((%s)0x%X%s)" % (ty.spelling, v, suf)
    b = min(7, ty.safe_signed_bound()) if small else ty.safe_signed_bound()
    v = rng.randint(-b, b)
    if nonzero and v == 0:
        v = rng.pick((-2, -1, 1, 2)) if b >= 2 else 1
    suf = "LL" if ty.width == 64 else ""
    return "((%s)(%d%s))" % (ty.spelling, v, suf)


def _hash_expr_stmt(expr: str, ty: Ty) -> str:
    if ty.kind == "double":
        return "h = mc_mix(h, mc_dbits(%s));" % expr
    if ty.kind == "float":
        return "h = mc_mix(h, mc_fbits(%s));" % expr
    if ty.kind == "cdouble":
        return "h = mc_zh(h, %s);" % expr
    if ty.kind == "cfloat":
        return "h = mc_fh(h, %s);" % expr
    if ty.is_wide_bitint:
        return "h = mc_bh(h, (unsigned _BitInt(256))(%s), %du);" % (expr, ty.width)
    if ty.unsigned or ty.kind == "bool":
        return "h = mc_mix(h, (mc_u64)(unsigned long long)(%s));" % expr
    return "h = mc_mix(h, (mc_u64)(long long)(%s));" % expr


def _convert_expr(expr: str, src: Ty, dst: Ty) -> str:
    """Safely convert `expr` (of type `src`) to `dst` without UB."""
    if src.spelling == dst.spelling:
        return expr
    # float/double or complex -> integer/bitint: clamp real part to dst range
    if (src.is_fp or src.is_complex) and dst.is_int_like:
        real_e = expr
        if src.kind == "cdouble":
            real_e = "creal(%s)" % expr
        elif src.kind == "cfloat":
            real_e = "(double)crealf(%s)" % expr
        elif src.kind == "float":
            real_e = "(double)(%s)" % expr
        lo, hi = dst.fp_range()
        if dst.kind == "bool":
            return "(bool)(%s)" % expr
        if src.is_complex:
            # Allow direct complex -> integer conversion when already in range!
            # Use a ternary guard so the compiler still sees the direct cast/conv!
            return "(%s)((%s >= %.1f && %s <= %.1f) ? (%s) : 0)" % (
                dst.spelling, real_e, lo, real_e, hi, expr)
        return "(%s)mc_clamp_d(%s, %.1f, %.1f)" % (dst.spelling, real_e, lo, hi)
    # Real source -> float / float complex: an out-of-range integer or double
    # conversion is UB, and wide _BitInt values exceed FLT_MAX easily.  Clamp
    # in double (exact enough for every _BitInt(<=256), and within its range)
    # before narrowing to float.  Complex -> complex stays a direct conversion.
    if dst.kind in ("float", "cfloat") and not src.is_complex:
        return ("(%s)mc_clamp_d((double)(%s), -3.4028234663852886e38, "
                "3.4028234663852886e38)" % (dst.spelling, expr))
    # Anything else -> float/double/complex/int: direct C conversion.
    return "(%s)(%s)" % (dst.spelling, expr)


def _safe_signed_clamp(expr: str, ty: Ty, bound: int | None = None) -> str:
    """Clamp signed integer expression into a small range to prevent +/-/* UB."""
    b = bound if bound is not None else ty.safe_signed_bound()
    if ty.is_wide_bitint:
        return "((%s)mc_clamp_s64((int64_t)(%s), %dLL, %dLL))" % (
            ty.spelling, expr, -b, b)
    if ty.kind in ("int", "bitint", "enum") and not ty.unsigned:
        return "((%s)mc_clamp_s64((int64_t)(%s), %dLL, %dLL))" % (
            ty.spelling, expr, -b, b)
    return expr


# ===========================================================================
# Compositional Random C23 Program Builder (Engine 1)
# ===========================================================================

class RandomProgramBuilder:
    """Generates a complete, high-entropy, UB-free C11/C17/C23 program."""

    def __init__(self, seed: int, num_funcs: int | None = None):
        self.seed = seed
        self.r = Rng(seed ^ 0xC23F022E12345678)
        self.num_funcs = num_funcs if num_funcs is not None else self.r.randint(8, 16)
        self.file_decls: list[str] = []
        self.func_bodies: list[str] = []
        self.helper_sigs: list[tuple[str, Ty, list[Ty], bool]] = []  # (name, ret, params, variadic)
        self.enums: list[Ty] = []
        self.structs: list[dict] = []
        self.bitint_types: list[Ty] = []
        self.globals: list[tuple[str, Ty, bool]] = []  # (name, ty, is_atomic)
        self.global_arrays: list[tuple[str, Ty, int]] = []  # (name, elem_ty, length)
        self.uid = 0

    def fresh(self, prefix: str) -> str:
        self.uid += 1
        return "%s_%d" % (prefix, self.uid)

    def all_scalar_types(self) -> list[Ty]:
        return STD_TYPES + self.bitint_types + self.enums

    def pick_scalar(self, exclude_complex: bool = False,
                    exclude_wide: bool = False,
                    int_only: bool = False) -> Ty:
        pool = []
        for t in self.all_scalar_types():
            if int_only and not t.is_int_like:
                continue
            if exclude_complex and t.is_complex:
                continue
            if exclude_wide and t.is_wide_bitint:
                continue
            pool.append(t)
        return self.r.pick(pool)

    # ---------------------------------------------------------------- types
    def build_type_universe(self) -> None:
        # 1. Random arbitrary-width _BitInt types (narrow, mid, wide)
        n_bi = self.r.randint(5, 9)
        seen_bi: set[tuple[int, bool]] = set()
        for i in range(n_bi):
            # Guarantee a mix of narrow, mid (33..64), and wide (65..256)
            if i == 0:
                w = _pick_bitint_width(self.r, allow_wide=False, min_w=2)
            elif i == 1:
                w = self.r.randint(33, 64)
            elif i == 2:
                w = self.r.randint(65, 256)
            else:
                w = _pick_bitint_width(self.r, allow_wide=True, min_w=2)
            uns = self.r.chance(55)
            if (w, uns) in seen_bi:
                uns = not uns
            seen_bi.add((w, uns))
            sp = ("unsigned _BitInt(%d)" if uns else "_BitInt(%d)") % w
            self.bitint_types.append(Ty("bitint", sp, w, uns))

        # 2. Fixed-underlying C23 enums (8/16/32/64-bit)
        enum_bases = [
            ("uint8_t", 8, True, [0, 7, 127, 250]),
            ("int8_t", 8, False, [-90, -1, 0, 80]),
            ("uint16_t", 16, True, [0, 300, 40000, 65000]),
            ("int16_t", 16, False, [-25000, -5, 0, 25000]),
            ("int64_t", 64, False, [-5000000000, -1, 0, 7000000000]),
            ("uint64_t", 64, True, [0, 17, 5000000000, 12000000000]),
        ]
        for _ in range(self.r.randint(2, 3)):
            ut, bw, uns, vals = self.r.pick(enum_bases)
            ename = self.fresh("E")
            items = ", ".join(
                "%s_%d = %d%s" % (ename, k, v, "ULL" if (bw == 64 and uns) else ("LL" if bw == 64 else ""))
                for k, v in enumerate(vals)
            )
            self.file_decls.append(
                "enum %s : %s { %s };\nstatic_assert(sizeof(enum %s) == %d);"
                % (ename, ut, items, ename, bw // 8)
            )
            self.enums.append(Ty("enum", "enum " + ename, bw, uns))

        # 3. Forward-declared struct referenced through _Atomic and const BEFORE completion
        fwd = self.fresh("FwdS")
        fwd_ptr_a = self.fresh("g_fwd_a")
        fwd_ptr_c = self.fresh("g_fwd_c")
        n_fields = self.r.randint(2, 5)
        flds = " ".join("int f%d;" % k for k in range(n_fields))
        self.file_decls.append(
            "struct %s;\n"
            "static _Atomic struct %s *%s = nullptr;\n"
            "static const struct %s *%s = nullptr;\n"
            "struct %s { %s };\n"
            "static_assert(sizeof(*%s) == sizeof(struct %s));\n"
            "static_assert(sizeof(*%s) == sizeof(struct %s));"
            % (fwd, fwd, fwd_ptr_a, fwd, fwd_ptr_c, fwd, flds,
               fwd_ptr_a, fwd, fwd_ptr_c, fwd)
        )

        # 4. Random structs: normal, __attribute__((packed)), bit-fields (3B/5B/6B/7B/etc.),
        #    unions, anonymous nested structs/unions, _Alignas
        n_structs = self.r.randint(3, 5)
        for idx in range(n_structs):
            sname = self.fresh("St")
            packed = (idx == 0) or self.r.chance(45)
            has_bf = (idx <= 1) or self.r.chance(55)
            has_anon = (idx == 2) or self.r.chance(40)
            members: list[tuple[str, Ty, bool, int]] = []  # (name, ty, is_bf, bf_w)
            lines = []
            if packed:
                lines.append("struct __attribute__((packed)) %s {" % sname)
            else:
                lines.append("struct %s {" % sname)

            if has_bf:
                # Choose bit-field widths that explore odd byte boundaries (3, 5, 6, 7 bytes, 64-bit bf!)
                bf_style = self.r.rnd(4)
                if bf_style == 0:
                    # Odd 3-byte packed bitfield layout
                    w1 = self.r.randint(5, 13)
                    w2 = 24 - w1
                    t1 = self.r.pick((Ty("int", "unsigned int", w1, True),
                                      Ty("int", "int", w1, False)))
                    t2 = self.r.pick((Ty("int", "unsigned int", w2, True),
                                      Ty("int", "int", w2, False)))
                    lines.append("    %s bf0 : %d;" % (t1.spelling, w1))
                    lines.append("    %s bf1 : %d;" % (t2.spelling, w2))
                    members.append(("bf0", Ty("int", t1.spelling, w1, t1.unsigned), True, w1))
                    members.append(("bf1", Ty("int", t2.spelling, w2, t2.unsigned), True, w2))
                elif bf_style == 1:
                    # 5/6/7-byte 64-bit bitfield layout
                    tot = self.r.pick((40, 48, 56, 64))
                    w1 = self.r.randint(12, tot - 12)
                    w2 = tot - w1
                    u1 = self.r.chance(60)
                    u2 = self.r.chance(60)
                    sp1 = "unsigned long long" if u1 else "long long"
                    sp2 = "unsigned long long" if u2 else "long long"
                    lines.append("    %s bf0 : %d;" % (sp1, w1))
                    lines.append("    %s bf1 : %d;" % (sp2, w2))
                    members.append(("bf0", Ty("int", sp1, w1, u1), True, w1))
                    members.append(("bf1", Ty("int", sp2, w2, u2), True, w2))
                elif bf_style == 2:
                    # Full 64-bit unsigned bitfield (tests double -> u64 bitfield!)
                    lines.append("    unsigned long long bf0 : 64;")
                    lines.append("    unsigned char tag;")
                    members.append(("bf0", Ty("int", "unsigned long long", 64, True), True, 64))
                    members.append(("tag", Ty("int", "unsigned char", 8, True), False, 0))
                else:
                    # Mixed narrow + signed/unsigned bitfields with optional :0
                    for k in range(self.r.randint(2, 4)):
                        bw = self.r.randint(1, 17)
                        u = self.r.chance(55)
                        sp = "unsigned int" if u else "int"
                        lines.append("    %s bf%d : %d;" % (sp, k, bw))
                        members.append(("bf%d" % k, Ty("int", sp, bw, u), True, bw))
                    if not packed and self.r.chance(40):
                        lines.append("    unsigned int : 0;")
                        lines.append("    unsigned int after_z : 7;")
                        members.append(("after_z", Ty("int", "unsigned int", 7, True), True, 7))
            else:
                for k in range(self.r.randint(2, 4)):
                    mt = self.pick_scalar(exclude_wide=packed)
                    lines.append("    %s m%d;" % (mt.spelling, k))
                    members.append(("m%d" % k, mt, False, 0))

            if has_anon and not packed:
                lines.append("    union {")
                lines.append("        struct { uint16_t alo; uint16_t ahi; };")
                lines.append("        uint32_t araw;")
                lines.append("    };")
                members.append(("alo", Ty("int", "unsigned short", 16, True), False, 0))
                members.append(("ahi", Ty("int", "unsigned short", 16, True), False, 0))
                members.append(("araw", Ty("int", "unsigned int", 32, True), False, 0))

            lines.append("};")
            # Guard wrapper catches 1-byte OOB writes on packed/odd-size structs!
            gname = "Guard_" + sname
            lines.append(
                "struct %s { unsigned char pre[3]; struct %s s; unsigned char post[5]; };"
                % (gname, sname)
            )
            self.file_decls.append("\n".join(lines))
            self.structs.append({
                "name": sname,
                "guard": gname,
                "packed": packed,
                "members": members,
            })

        # 5. Random globals (including _Atomic float/double/bool/int/u64 and _Alignas)
        n_glob = self.r.randint(5, 9)
        for i in range(n_glob):
            gname = self.fresh("g")
            # Ensure we get _Atomic float/double/bool/i64 regularly without fixing exact index
            is_atomic = self.r.chance(45)
            if is_atomic:
                # C11/C23 _Atomic on any non-complex, non-wide scalar
                gty = self.pick_scalar(exclude_complex=True, exclude_wide=True)
                init = _lit_for_type(self.r, gty)
                self.file_decls.append("static _Atomic %s %s = %s;" % (gty.spelling, gname, init))
            else:
                gty = self.pick_scalar()
                init = _lit_for_type(self.r, gty)
                al = "_Alignas(%d) " % self.r.pick((8, 16)) if (not gty.is_wide_bitint and self.r.chance(25)) else ""
                self.file_decls.append("static %s%s %s = %s;" % (al, gty.spelling, gname, init))
            self.globals.append((gname, gty, is_atomic))

        # 6. Random global arrays (for side-effecting arr[mc_side_idx(N)] op= rhs!)
        # Avoid static wide _BitInt arrays >64B because GCC-16 emits `.base64`
        # which Ubuntu binutils 2.42 `as` does not recognize.
        for _ in range(self.r.randint(3, 5)):
            aname = self.fresh("ga")
            aty = self.pick_scalar(exclude_wide=True)
            alen = self.r.randint(3, 6)
            inits = ", ".join(_lit_for_type(self.r, aty) for _ in range(alen))
            self.file_decls.append("static %s %s[%d] = { %s };" % (aty.spelling, aname, alen, inits))
            self.global_arrays.append((aname, aty, alen))

    # ------------------------------------------------------------- helpers
    def build_helper_funcs(self) -> None:
        """Emit random callees with mixed parameter & return types + variadic."""
        n_helpers = self.r.randint(4, 7)
        for idx in range(n_helpers):
            fname = self.fresh("hf")
            variadic = (idx == n_helpers - 1) and self.r.chance(70)
            if variadic:
                # Variadic helper consuming mixed int/i64/double/unsigned args
                self.file_decls.append(
                    "static mc_u64 %s(int cnt, ...)\n"
                    "{\n"
                    "    va_list ap;\n"
                    "    va_start(ap, cnt);\n"
                    "    mc_u64 h = 0x517CC1B727220A95ULL;\n"
                    "    for (int i = 0; i < cnt; i++) {\n"
                    "        switch (i & 3) {\n"
                    "        case 0: h = mc_mix(h, (mc_u64)(uint32_t)va_arg(ap, int)); break;\n"
                    "        case 1: h = mc_mix(h, va_arg(ap, unsigned long long)); break;\n"
                    "        case 2: h = mc_mix(h, mc_dbits(va_arg(ap, double))); break;\n"
                    "        default: h = mc_mix(h, (mc_u64)va_arg(ap, unsigned int)); break;\n"
                    "        }\n"
                    "    }\n"
                    "    va_end(ap);\n"
                    "    return h;\n"
                    "}" % fname
                )
                self.helper_sigs.append((fname, Ty("int", "unsigned long long", 64, True), [], True))
                continue

            ret_ty = self.pick_scalar()
            n_params = self.r.randint(2, 6)
            ptys = [self.pick_scalar() for _ in range(n_params)]
            plist = ", ".join("%s p%d" % (pt.spelling, k) for k, pt in enumerate(ptys))
            body = ["static %s %s(%s)" % (ret_ty.spelling, fname, plist), "{",
                    "    mc_u64 h = 0x9E3779B97F4A7C15ULL;"]
            for k, pt in enumerate(ptys):
                body.append("    " + _hash_expr_stmt("p%d" % k, pt))
            # Convert folded hash back to ret_ty cleanly
            if ret_ty.kind == "bool":
                body.append("    return (h & 1ULL) != 0ULL;")
            elif ret_ty.kind == "float":
                body.append("    return (float)((int)(h & 255ULL) - 128) * 0.25f;")
            elif ret_ty.kind == "double":
                body.append("    return (double)((int)(h & 1023ULL) - 512) * 0.125;")
            elif ret_ty.kind == "cfloat":
                body.append("    return CMPLXF((float)((int)(h & 63ULL) - 32) * 0.5f, (float)((int)((h >> 8) & 63ULL) - 32) * 0.5f);")
            elif ret_ty.kind == "cdouble":
                body.append("    return CMPLX((double)((int)(h & 127ULL) - 64) * 0.25, (double)((int)((h >> 8) & 127ULL) - 64) * 0.25);")
            elif ret_ty.is_wide_bitint:
                if ret_ty.unsigned:
                    body.append("    return ((%s)h << 64) ^ (%s)(h * 3ULL);" % (ret_ty.spelling, ret_ty.spelling))
                else:
                    body.append("    return (%s)((int64_t)(h & 0xFFFFULL) - 32768LL);" % ret_ty.spelling)
            elif ret_ty.unsigned:
                body.append("    return (%s)h;" % ret_ty.spelling)
            else:
                b = ret_ty.safe_signed_bound()
                body.append("    return (%s)((int64_t)(h %% %dULL) - %dLL);" % (ret_ty.spelling, b + 1, b // 2))
            body.append("}")
            self.file_decls.append("\n".join(body))
            self.helper_sigs.append((fname, ret_ty, ptys, False))

        # Struct pass-by-value / return-by-value helper for a random struct
        if self.structs:
            st = self.r.pick(self.structs)
            sfn = self.fresh("st_echo")
            self.file_decls.append(
                "static struct %s %s(struct %s x, int delta)\n"
                "{\n"
                "    (void)delta;\n"
                "    return x;\n"
                "}" % (st["name"], sfn, st["name"])
            )
            st["echo_fn"] = sfn

    # --------------------------------------------------- compile-time block
    def build_consteval_block(self) -> None:
        """Emit randomized compile-time constexpr / static_assert / #if / splice tests."""
        a = self.r.randint(1, 50000)
        b = self.r.randint(1, 50000)
        u0 = self.r.getbits(32)
        u1 = self.r.getbits(32)
        # 32-bit unsigned wrap in #if vs _Static_assert / enum (catches 64-bit sign/mask drift)
        u_diff = (u0 - u1) & 0xFFFFFFFF
        u_not = (~u0) & 0xFFFFFFFF
        tag = self.fresh("CE")
        w_bi = self.r.pick((65, 96, 128, 193, 256))
        sh = self.r.randint(1, min(w_bi - 2, 120))
        lines = [
            "/* Compile-time evaluation, preprocessor & line-splice block */",
            "static_assert((0x%Xu - 0x%Xu) == 0x%Xu);" % (u0, u1, u_diff),
            "static_assert((~0x%Xu) == 0x%Xu);" % (u0, u_not),
            "enum { %s_UNEV = (0 ? (1 / 0) : %d) };" % (tag, a ^ b),
            "static_assert(%s_UNEV == %d);" % (tag, a ^ b),
            "constexpr int %s_C1 = %d + %d;" % (tag, a, b),
            "constexpr unsigned _BitInt(%d) %s_BI = ((unsigned _BitInt(%d))1uwb << %d) | 0x5Auwb;"
            % (w_bi, tag, w_bi, sh),
            "static_assert((unsigned long long)(%s_BI & 0xFFuwb) == 0x5AuLL);" % tag,
            "#if (0 ? (1 / 0) : (%d + %d)) == %d" % (a, b, a + b),
            "static_assert(%s_C1 == %d);" % (tag, a + b),
            "#else",
            "static_assert(0);",
            "#endif",
            "#define %s_GLUE(x, y) x##y" % tag,
            "#define %s_OPT(x, ...) (x __VA_OPT__(+ __VA_ARGS__))" % tag,
            "static_assert(%s_OPT(%d) == %d && %s_OPT(%d, %d) == %d);"
            % (tag, a, a, tag, a, b, a + b),
        ]
        self.file_decls.append("\n".join(lines))

    # ---------------------------------------------------- expression engine
    def gen_expr(self, dst_ty: Ty, depth: int,
                 locals_env: list[tuple[str, Ty, bool]]) -> str:
        """Recursively build a UB-free C23 expression yielding type `dst_ty`."""
        if depth <= 0 or self.r.chance(28):
            return self._gen_leaf(dst_ty, locals_env)

        choice = self.r.rnd(100)

        # 1. Cross-type conversion / cast from a randomly chosen source type
        if choice < 18:
            src_ty = self.pick_scalar()
            if dst_ty.is_int_like and dst_ty.unsigned and dst_ty.width >= 64 and self.r.chance(40):
                # Explicitly test large double (> 2^63) -> unsigned 64/wide BitInt!
                dlit = _lit_for_type(self.r, Ty("double", "double", 64), high_u64=True)
                return "(%s)(%s)" % (dst_ty.spelling, dlit)
            sub = self.gen_expr(src_ty, depth - 1, locals_env)
            return _convert_expr(sub, src_ty, dst_ty)

        # 2. Multi-term comma chain mixing FP / complex / wide-BitInt / int!
        if choice < 30:
            n_mid = self.r.randint(2, 10)
            parts = []
            for _ in range(n_mid):
                mty = self.pick_scalar()
                parts.append("(void)(%s)" % self.gen_expr(mty, 0, locals_env)
                             if self.r.chance(25)
                             else self.gen_expr(mty, 0, locals_env))
            parts.append(self.gen_expr(dst_ty, depth - 1, locals_env))
            return "(%s)" % ", ".join(parts)

        # 3. Ternary conditional with potentially distinct branch types
        if choice < 42:
            cty = self.pick_scalar()
            cond = self.gen_expr(cty, 0, locals_env)
            t_e = self.gen_expr(dst_ty, depth - 1, locals_env)
            f_e = self.gen_expr(dst_ty, depth - 1, locals_env)
            return "((%s) ? (%s) : (%s))" % (cond, t_e, f_e)

        # 4. Unary operation
        if choice < 52:
            sub = self.gen_expr(dst_ty, depth - 1, locals_env)
            if dst_ty.is_int_like and dst_ty.kind != "bool":
                op = self.r.pick(("~", "-", "+"))
                if op == "-" and dst_ty.is_signed_int:
                    sub = _safe_signed_clamp(sub, dst_ty)
                if op == "~" and dst_ty.kind == "enum":
                    return "(%s)(~(%s))" % (dst_ty.spelling, sub)
                return "(%s)(%s(%s))" % (dst_ty.spelling, op, sub)
            if dst_ty.is_fp or dst_ty.is_complex:
                op = self.r.pick(("-", "+"))
                return "(%s(%s))" % (op, sub)
            return "(!(%s))" % sub

        # 5. Binary operation (arithmetic / bitwise / shift / comparison / logical)
        if choice < 78:
            return self._gen_binop(dst_ty, depth - 1, locals_env)

        # 6. Function call with randomly mismatched (implicitly converted!) arguments
        if choice < 90 and self.helper_sigs:
            fname, ret_ty, ptys, variadic = self.r.pick(self.helper_sigs)
            if variadic:
                args = [
                    "4",
                    "(int)(%s)" % self.gen_expr(STD_TYPES[5], 0, locals_env),
                    "(unsigned long long)(%s)" % self.gen_expr(STD_TYPES[10], 0, locals_env),
                    "(double)(%s)" % self.gen_expr(STD_TYPES[12], 0, locals_env),
                    "(unsigned int)(%s)" % self.gen_expr(STD_TYPES[6], 0, locals_env),
                ]
                call = "%s(%s)" % (fname, ", ".join(args))
            else:
                args = []
                for pt in ptys:
                    # 45% chance: deliberately pass a DIFFERENT compatible type
                    # (e.g. _Complex -> long long, double -> u64, wide _BitInt -> double)!
                    if self.r.chance(45):
                        at = self.pick_scalar()
                        ae = self.gen_expr(at, 0, locals_env)
                        # Guard range when passing fp/complex into integer param
                        if (at.is_fp or at.is_complex) and pt.is_int_like:
                            if at.is_complex and pt.kind != "bool":
                                lo, hi = pt.fp_range()
                                re_e = ("creal(%s)" if at.kind == "cdouble" else "(double)crealf(%s)") % ae
                                args.append("((%s >= %.1f && %s <= %.1f) ? (%s) : CMPLX(3.0, 4.0))"
                                            % (re_e, lo, re_e, hi, ae))
                            else:
                                args.append(_convert_expr(ae, at, pt))
                        else:
                            args.append(ae)
                    else:
                        args.append(self.gen_expr(pt, 0, locals_env))
                call = "%s(%s)" % (fname, ", ".join(args))
            return _convert_expr(call, ret_ty, dst_ty)

        # 7. _Generic wrapper / <stdbit.h> / compound literal
        if dst_ty.is_int_like and dst_ty.kind != "bool" and self.r.chance(50):
            uexpr = self.gen_expr(STD_TYPES[6], 0, locals_env)
            fn = self.r.pick(("stdc_leading_zeros", "stdc_trailing_zeros",
                              "stdc_count_ones", "stdc_bit_width",
                              "stdc_has_single_bit", "stdc_first_leading_one"))
            return "(%s)(%s((uint32_t)(%s)))" % (dst_ty.spelling, fn, uexpr)
        sub = self.gen_expr(dst_ty, depth - 1, locals_env)
        return "_Generic((%s), %s: (%s), default: (%s))" % (
            sub, dst_ty.spelling, sub, _lit_for_type(self.r, dst_ty))

    def _gen_leaf(self, dst_ty: Ty,
                  locals_env: list[tuple[str, Ty, bool]]) -> str:
        cands = list(locals_env) + list(self.globals)
        if cands and self.r.chance(65):
            name, ty, is_atomic = self.r.pick(cands)
            expr = ("atomic_load(&%s)" % name) if (is_atomic and self.r.chance(50)) else name
            return _convert_expr(expr, ty, dst_ty)
        high_u64 = (dst_ty.kind == "double" and self.r.chance(15))
        return _lit_for_type(self.r, dst_ty, high_u64=high_u64)

    def _gen_binop(self, dst_ty: Ty, depth: int,
                   locals_env: list[tuple[str, Ty, bool]]) -> str:
        # Comparisons & logical -> bool/int
        if dst_ty.kind == "bool" or (dst_ty.is_int_like and self.r.chance(20)):
            cty = self.pick_scalar(exclude_complex=self.r.chance(50))
            a = self.gen_expr(cty, depth, locals_env)
            b = self.gen_expr(cty, depth, locals_env)
            if cty.is_complex:
                op = self.r.pick(("==", "!=", "&&", "||"))
            else:
                op = self.r.pick(("==", "!=", "<", "<=", ">", ">=", "&&", "||"))
            return "(%s)((%s) %s (%s))" % (dst_ty.spelling, a, op, b)

        if dst_ty.is_complex:
            op = self.r.pick(("+", "-", "*", "/"))
            a = self.gen_expr(dst_ty, depth, locals_env)
            if op == "/":
                b = _lit_for_type(self.r, dst_ty, nonzero=True)
            else:
                # Mix complex with real scalar occasionally!
                bty = self.r.pick((dst_ty, STD_TYPES[11], STD_TYPES[12]))
                b = self.gen_expr(bty, depth, locals_env)
            return "((%s) %s (%s))" % (a, op, b)

        if dst_ty.is_fp:
            op = self.r.pick(("+", "-", "*", "/"))
            a = self.gen_expr(dst_ty, depth, locals_env)
            if op == "/":
                b = _lit_for_type(self.r, dst_ty, nonzero=True)
            else:
                # Keep FP operands modest so we never overflow to Inf accidentally
                a = "mc_clamp_d((double)(%s), -1024.0, 1024.0)" % a
                if dst_ty.kind == "float":
                    a = "(float)(%s)" % a
                b = _lit_for_type(self.r, dst_ty, small=True)
            return "((%s)((%s) %s (%s)))" % (dst_ty.spelling, a, op, b)

        # Integer / _BitInt / enum binary op
        op = self.r.pick(("+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>"))
        a = self.gen_expr(dst_ty, depth, locals_env)
        if op in ("<<", ">>"):
            sh = self.r.randint(0, max(0, dst_ty.width - 1))
            if dst_ty.is_signed_int and op == "<<":
                a = "((%s)(((%s) < 0 ? 1 : (%s)) & 15))" % (dst_ty.spelling, a, a)
                sh = min(sh, max(0, dst_ty.width - 6))
            return "((%s)((%s) %s %du))" % (dst_ty.spelling, a, op, sh)

        if op in ("/", "%"):
            b = self.gen_expr(dst_ty, depth, locals_env)
            if dst_ty.is_signed_int:
                # Guard b != 0 and avoid INT_MIN / -1
                a = _safe_signed_clamp(a, dst_ty)
            b_guard = "(((%s) == 0) ? (%s) : (%s))" % (
                b, _lit_for_type(self.r, dst_ty, small=True, nonzero=True), b)
            return "((%s)((%s) %s %s))" % (dst_ty.spelling, a, op, b_guard)

        b = self.gen_expr(dst_ty, depth, locals_env)
        if dst_ty.is_signed_int and op in ("+", "-", "*"):
            lim = 12 if (op == "*" and dst_ty.width >= 16) else (
                4 if op == "*" else dst_ty.safe_signed_bound() // 2)
            lim = max(1, min(lim, dst_ty.safe_signed_bound() // 2))
            a = _safe_signed_clamp(a, dst_ty, lim)
            b = _safe_signed_clamp(b, dst_ty, lim)
        return "((%s)((%s) %s (%s)))" % (dst_ty.spelling, a, op, b)

    # ---------------------------------------------------- statement engine
    def _emit_compound_assign(self, lines: list[str], lhs: str, lty: Ty,
                              locals_env: list[tuple[str, Ty, bool]],
                              is_atomic: bool = False) -> None:
        """Emit a UB-free assignment or cross-type compound assignment."""
        if lty.kind == "bool":
            rty = self.pick_scalar()
            rhs = self.gen_expr(rty, 1, locals_env)
            lines.append("    %s = (%s);" % (lhs, rhs))
            return

        if is_atomic:
            # Exercise BOTH direct atomic operators AND <stdatomic.h> builtins!
            if lty.is_fp:
                mode = self.r.rnd(3)
                rhs = self.gen_expr(lty, 1, locals_env)
                if mode == 0:
                    lines.append("    atomic_store(&%s, %s);" % (lhs, rhs))
                elif mode == 1:
                    tmp = self.fresh("aex")
                    lines.append("    %s %s = atomic_exchange(&%s, %s);" % (lty.spelling, tmp, lhs, rhs))
                    lines.append("    " + _hash_expr_stmt(tmp, lty))
                else:
                    lines.append("    %s = %s;" % (lhs, rhs))
            else:
                mode = self.r.rnd(5)
                if mode == 0:
                    rhs = _lit_for_type(self.r, lty, small=True)
                    if lty.is_signed_int:
                        lines.append("    %s = %s;" % (lhs, rhs))
                    else:
                        lines.append("    %s += %s;" % (lhs, rhs))
                elif mode == 1:
                    lines.append("    %s ^= %s;" % (lhs, _lit_for_type(self.r, lty, small=True)))
                elif mode == 2:
                    if lty.unsigned:
                        lines.append("    %s++;" % lhs)
                    else:
                        lines.append("    atomic_store(&%s, %s);" % (lhs, _lit_for_type(self.r, lty, small=True)))
                elif mode == 3:
                    tmp = self.fresh("aex")
                    lines.append("    %s %s = atomic_exchange(&%s, %s);"
                                 % (lty.spelling, tmp, lhs, _lit_for_type(self.r, lty, small=True)))
                    lines.append("    " + _hash_expr_stmt(tmp, lty))
                else:
                    exp = self.fresh("cexp")
                    lines.append("    %s %s = atomic_load(&%s);" % (lty.spelling, exp, lhs))
                    lines.append("    h = mc_mix(h, (mc_u64)atomic_compare_exchange_strong(&%s, &%s, %s));"
                                 % (lhs, exp, _lit_for_type(self.r, lty, small=True)))
            return

        if lty.is_complex:
            op = self.r.pick(("=", "+=", "-=", "*=", "/="))
            if op == "/=":
                rhs = _lit_for_type(self.r, lty, nonzero=True)
            else:
                rty = self.r.pick((lty, STD_TYPES[11], STD_TYPES[12]))
                rhs = _lit_for_type(self.r, rty, small=True)
            lines.append("    %s %s (%s);" % (lhs, op, rhs))
            return

        if lty.is_fp:
            op = self.r.pick(("=", "+=", "-=", "*=", "/="))
            if op == "/=":
                rhs = _lit_for_type(self.r, lty, nonzero=True)
            else:
                rhs = _lit_for_type(self.r, lty, small=True)
            lines.append("    %s %s (%s);" % (lhs, op, rhs))
            return

        # Integer / _BitInt / enum lvalue: FULL cross-type compound-assignment matrix!
        if lty.kind == "enum":
            lines.append("    %s = %s;" % (lhs, _lit_for_type(self.r, lty)))
            return

        op = self.r.pick(("=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
                          "<<=", ">>=", "++pre", "++post", "--pre", "--post"))

        if op in ("++pre", "++post", "--pre", "--post"):
            if lty.is_signed_int:
                lines.append("    %s = %s;" % (lhs, _lit_for_type(self.r, lty, small=True)))
            if op == "++pre":
                lines.append("    ++(%s);" % lhs)
            elif op == "++post":
                lines.append("    (%s)++;" % lhs)
            elif op == "--pre":
                lines.append("    --(%s);" % lhs)
            else:
                lines.append("    (%s)--;" % lhs)
            return

        if op == "=":
            if lty.unsigned and lty.width >= 64 and self.r.chance(30):
                dlit = _lit_for_type(self.r, Ty("double", "double", 64), high_u64=True)
                lines.append("    %s = %s;" % (lhs, dlit))
            else:
                rty = self.pick_scalar()
                rhs = self.gen_expr(rty, 1, locals_env)
                lines.append("    %s = %s;" % (lhs, _convert_expr(rhs, rty, lty)))
            return

        # Whenever a pre-clamping assignment precedes `lhs op= rhs`, cache a
        # pointer to `lhs` if `lhs` has a side-effecting index (`mc_side_idx`)
        # so both statements operate on the EXACT SAME array element (no UB!).
        has_side = "mc_side_idx" in lhs

        def _with_clamped_lhs(pre_assign: str, op_stmt: str) -> None:
            if has_side:
                lp = self.fresh("lp")
                lines.append("    { %s *%s = &(%s); %s; %s; }" % (
                    lty.spelling, lp, lhs,
                    pre_assign.replace("__LHS__", "(*%s)" % lp),
                    op_stmt.replace("__LHS__", "(*%s)" % lp)))
            else:
                lines.append("    %s;" % pre_assign.replace("__LHS__", lhs))
                lines.append("    %s;" % op_stmt.replace("__LHS__", lhs))

        if op in ("<<=", ">>="):
            if lty.is_signed_int and op == "<<=" and has_side:
                op = ">>="
            sh = self.r.randint(0, max(0, lty.width - 1))
            if lty.is_signed_int and op == "<<=":
                lines.append("    %s = %s;" % (lhs, _lit_for_type(self.r, lty, small=True)))
                lines.append("    if (%s < 0) %s = 1;" % (lhs, lhs))
                sh = min(sh, max(0, lty.width - 6))
            # Sometimes use a runtime shift count expression (including _BitInt count)
            if self.r.chance(40):
                lines.append("    %s %s (unsigned int)((sd + %du) %% %du);"
                             % (lhs, op, sh, max(1, min(lty.width, 4 if (lty.is_signed_int and op == "<<=") else lty.width))))
            else:
                lines.append("    %s %s %du;" % (lhs, op, sh))
            return

        if op in ("/=", "%="):
            # Cross-type divisor matrix! (e.g., unsigned int /= signed long long,
            # short /= unsigned int, unsigned short /= signed int, wide _BitInt /= wide _BitInt)
            if lty.is_wide_bitint:
                rhs = _lit_for_type(self.r, lty, small=True, nonzero=True)
                if lty.is_signed_int:
                    _with_clamped_lhs(
                        "__LHS__ = %s" % _lit_for_type(self.r, lty, small=True),
                        "__LHS__ %s (%s)" % (op, rhs))
                else:
                    lines.append("    %s %s (%s);" % (lhs, op, rhs))
            else:
                # ISO C23 6.5.16.2 performs `/=` and `%=` in the usual
                # arithmetic common type.  A wide _BitInt(>64) divisor must not
                # be truncated to the LHS width first: 2^40 becomes 0 (SIGFPE)
                # and an unsigned divisor changes the signed quotient.  Use
                # such divisors for half of the narrow-LHS cases.
                mode = self.r.rnd(4)
                if mode == 0:
                    w = self.r.pick((65, 80, 96, 128))
                    sh = self.r.randint(32, w - 2)
                    rhs = "((unsigned _BitInt(%d))1uwb << %d)" % (w, sh)
                elif mode == 1:
                    w = self.r.pick((65, 96, 128))
                    rhs = "((unsigned _BitInt(%d))%d)" % (w, self.r.randint(3, 9))
                else:
                    rty = self.pick_scalar(int_only=True, exclude_wide=True)
                    if rty.kind == "bool":
                        rty = STD_TYPES[6]
                    rhs = _lit_for_type(self.r, rty, small=True, nonzero=True)
                if lty.is_signed_int:
                    _with_clamped_lhs(
                        "__LHS__ = %s" % _lit_for_type(self.r, lty, small=True),
                        "__LHS__ %s (%s)" % (op, rhs))
                else:
                    lines.append("    %s %s (%s);" % (lhs, op, rhs))
            return

        if op in ("&=", "|=", "^="):
            rty = lty if lty.is_wide_bitint else self.pick_scalar(int_only=True, exclude_wide=True)
            if rty.kind == "bool":
                rty = STD_TYPES[6]
            rhs = _lit_for_type(self.r, rty, small=True)
            lines.append("    %s %s (%s);" % (lhs, op, rhs))
            return

        # +=, -=, *= : allow cross-type FP AND _Complex RHS on integer LHS!
        # Narrow/mid _BitInt is excluded: its pre-clamp values (-4..11) and
        # 2.5x RHS can leave the representable range, and a real-to-integer
        # conversion out of range is UB (C23 6.3.1.4), not a compiler bug.
        if (not lty.is_wide_bitint and lty.kind != "bitint"
                and self.r.chance(30)):
            rty = self.r.pick((STD_TYPES[11], STD_TYPES[12], STD_TYPES[13], STD_TYPES[14]))
            # Keep LHS bounded so (lhs op rhs) fits cleanly in lty without UB
            if lty.unsigned:
                pre = "__LHS__ = (%s)(10 + (sd & 15u))" % lty.spelling
                rhs = _lit_for_type(self.r, rty, small=True, nonzero=True)
                if op == "-=":
                    # Ensure non-negative result when converting back to unsigned!
                    if rty.is_complex:
                        rhs = "CMPLX(2.5, 3.0)" if rty.kind == "cdouble" else "CMPLXF(2.5f, 3.0f)"
                    else:
                        rhs = "2.5" if rty.kind == "double" else "2.5f"
                elif op in ("+=", "*="):
                    if rty.is_complex:
                        rhs = "CMPLX(1.5, 2.0)" if rty.kind == "cdouble" else "CMPLXF(1.5f, 2.0f)"
                    else:
                        rhs = "1.5" if rty.kind == "double" else "1.5f"
            else:
                pre = "__LHS__ = (%s)((int)(sd & 15u) - 4)" % lty.spelling
                if rty.is_complex:
                    rhs = "CMPLX(%.2f, %.2f)" % (self.r.pick((-2.5, -1.5, 1.5, 2.5)),
                                                 self.r.pick((-3.0, 2.0, 4.0)))
                    if rty.kind == "cfloat":
                        rhs = rhs.replace("CMPLX(", "CMPLXF(").replace(",", "f,").replace(")", "f)")
                else:
                    rhs = "%.2f%s" % (self.r.pick((-2.5, -1.5, 1.5, 2.5)),
                                      "f" if rty.kind == "float" else "")
            _with_clamped_lhs(pre, "__LHS__ %s (%s)" % (op, rhs))
            return

        rty = lty if lty.is_wide_bitint else self.pick_scalar(int_only=True, exclude_wide=True)
        if rty.kind == "bool":
            rty = STD_TYPES[5]
        rhs = _lit_for_type(self.r, rty, small=True)
        if lty.is_signed_int:
            _with_clamped_lhs(
                "__LHS__ = %s" % _lit_for_type(self.r, lty, small=True),
                "__LHS__ %s (%s)" % (op, rhs))
        else:
            lines.append("    %s %s (%s);" % (lhs, op, rhs))

    # --------------------------------------------------- function generator
    def build_function(self, idx: int) -> str:
        fname = "mf_%03d" % idx
        lines = ["static mc_u64 %s(uint32_t sd)" % fname, "{",
                 "    mc_u64 h = 0xCBF29CE484222325ULL ^ (mc_u64)sd;"]
        locals_env: list[tuple[str, Ty, bool]] = []

        # 1. Declare 4..7 random locals (mixing auto, typeof, typeof_unqual, _Alignas, _Atomic, high_u64 double init)
        n_loc = self.r.randint(4, 7)
        for k in range(n_loc):
            vname = "v%d" % k
            is_atomic = self.r.chance(22)
            if is_atomic:
                vty = self.pick_scalar(exclude_complex=True, exclude_wide=True)
                init = _lit_for_type(self.r, vty)
                lines.append("    _Atomic %s %s = %s;" % (vty.spelling, vname, init))
                locals_env.append((vname, vty, True))
                continue

            vty = self.pick_scalar()
            if vty.unsigned and vty.width >= 64 and self.r.chance(30):
                init = _lit_for_type(self.r, Ty("double", "double", 64), high_u64=True)
            else:
                init = self.gen_expr(vty, 1, locals_env) if locals_env and self.r.chance(55) else _lit_for_type(self.r, vty)

            decl_style = self.r.rnd(100)
            if decl_style < 18:
                lines.append("    auto %s = (%s)(%s);" % (vname, vty.spelling, init))
            elif decl_style < 32:
                lines.append("    typeof_unqual(const %s) %s = %s;" % (vty.spelling, vname, init))
            elif decl_style < 44:
                lines.append("    typeof((%s)0) %s = %s;" % (vty.spelling, vname, init))
            elif decl_style < 56 and not vty.is_wide_bitint:
                lines.append("    _Alignas(%d) %s %s = %s;" % (self.r.pick((8, 16)), vty.spelling, vname, init))
            elif decl_style < 66:
                lbl = self.fresh("ld")
                lines.append("    %s: [[maybe_unused]] %s %s = %s;" % (lbl, vty.spelling, vname, init))
            else:
                lines.append("    %s %s = %s;" % (vty.spelling, vname, init))
            locals_env.append((vname, vty, False))

        # 2. Emit 5..9 random compositional statements:
        #    cross-type assignments, pointer-deref compound assigns (forces !assign_off too!),
        #    side-effecting array compound assigns, if/else, loops, switch, ckd_*, expressions
        n_stmts = self.r.randint(5, 9)
        for _ in range(n_stmts):
            sk = self.r.rnd(100)
            if sk < 28:
                # Direct local or global compound assignment
                vname, vty, is_at = self.r.pick(locals_env + self.globals)
                self._emit_compound_assign(lines, vname, vty, locals_env, is_atomic=is_at)
            elif sk < 42:
                # Pointer-dereference compound assignment (*p) op= rhs (exercises stack-saved address paths!)
                non_at = [x for x in locals_env if not x[2]]
                if non_at:
                    vname, vty, _ = self.r.pick(non_at)
                    pname = self.fresh("p")
                    lines.append("    %s *%s = &%s;" % (vty.spelling, pname, vname))
                    self._emit_compound_assign(lines, "(*%s)" % pname, vty, locals_env)
            elif sk < 54 and self.global_arrays:
                # Side-effecting array index compound assignment: ga[mc_side_idx(N)] op= rhs
                aname, aty, alen = self.r.pick(self.global_arrays)
                self._emit_compound_assign(
                    lines, "%s[mc_side_idx(%d)]" % (aname, alen), aty, locals_env)
            elif sk < 68:
                # Deep random expression folded into hash
                ety = self.pick_scalar()
                expr = self.gen_expr(ety, self.r.randint(2, 4), locals_env)
                lines.append("    " + _hash_expr_stmt(expr, ety))
            elif sk < 78:
                # Bounded loop + conditional + compound assign
                vname, vty, is_at = self.r.pick(locals_env)
                cnt = self.r.randint(2, 4)
                it = self.fresh("i")
                lines.append("    for (int %s = 0; %s < %d; %s++) {" % (it, it, cnt, it))
                lines.append("        if ((sd + (uint32_t)%s) & 1u) {" % it)
                sub_l: list[str] = []
                self._emit_compound_assign(sub_l, vname, vty, locals_env, is_atomic=is_at)
                for sl in sub_l:
                    lines.append("        " + sl)
                lines.append("        }")
                lines.append("    }")
            elif sk < 88:
                # Switch with [[fallthrough]] and 64-bit or enum selector
                acc = self.fresh("sw")
                lines.append("    int %s = 0;" % acc)
                lines.append("    switch ((long long)(sd & 3u)) {")
                lines.append("    case 0LL: %s += 11; [[fallthrough]];" % acc)
                lines.append("    case 1LL: %s += 23; break;" % acc)
                lines.append("    case 2LL: %s += 37; break;" % acc)
                lines.append("    default: %s += 53; break;" % acc)
                lines.append("    }")
                lines.append("    h = mc_mix(h, (mc_u64)(uint32_t)%s);" % acc)
            else:
                # <stdckdint.h> checked arithmetic
                r32 = self.fresh("cr32")
                r64 = self.fresh("cr64")
                lines.append("    int32_t %s = 0; int64_t %s = 0;" % (r32, r64))
                lines.append("    bool %s_o1 = ckd_add(&%s, (int32_t)(sd * 2654435761u), (int32_t)(sd ^ 0x55555555u));"
                             % (r32, r32))
                lines.append("    bool %s_o2 = ckd_mul(&%s, (int64_t)(int32_t)sd * 65536LL, 1048577LL);"
                             % (r64, r64))
                lines.append("    h = mc_mix(h, (mc_u64)(uint32_t)%s ^ (mc_u64)%s ^ (mc_u64)(%s_o1 + 2 * %s_o2));"
                             % (r32, r64, r32, r64))

        # 3. Randomly inject 1..2 specialized structural blocks:
        #    (A) Guarded struct / packed bit-field init + mutation + by-value call
        if self.structs and self.r.chance(55):
            st = self.r.pick(self.structs)
            gvar = self.fresh("gw")
            lines.append("    {")
            lines.append("        struct %s %s;" % (st["guard"], gvar))
            lines.append("        memset(&%s, 0xA5, sizeof(%s));" % (gvar, gvar))
            # Brace-init (including nested braces or empty {}) + field writes
            if self.r.chance(40):
                lines.append("        %s.s = (struct %s){};" % (gvar, st["name"]))
            for mname, mty, is_bf, bf_w in st["members"]:
                if is_bf and mty.unsigned and bf_w == 64 and self.r.chance(50):
                    # Explicitly test double (> 2^63) -> 64-bit unsigned bit-field!
                    dlit = _lit_for_type(self.r, Ty("double", "double", 64), high_u64=True)
                    lines.append("        %s.s.%s = %s;" % (gvar, mname, dlit))
                elif is_bf and mty.unsigned and self.r.chance(25):
                    # Wide _BitInt RHS into a narrow bit-field lvalue.
                    lines.append("        %s.s.%s = (unsigned _BitInt(128))3uwb;"
                                 % (gvar, mname))
                else:
                    lines.append("        %s.s.%s = %s;" % (gvar, mname, _lit_for_type(self.r, mty)))
                if is_bf and self.r.chance(50):
                    # Compound op or ++ on bit-field!
                    if mty.unsigned and self.r.chance(50):
                        # A wide _BitInt divisor must be widened, not truncated
                        # to the bit-field's storage unit (C23 6.5.16.2).
                        w = self.r.pick((65, 96, 128))
                        sh = self.r.randint(32, w - 2)
                        op = self.r.pick(("/=", "%="))
                        lines.append("        %s.s.%s %s (((unsigned _BitInt(%d))1uwb << %d));"
                                     % (gvar, mname, op, w, sh))
                    elif mty.unsigned:
                        lines.append("        %s.s.%s += 3u;" % (gvar, mname))
                    else:
                        lines.append("        %s.s.%s ^= 1;" % (gvar, mname))
            if "echo_fn" in st:
                lines.append("        %s.s = %s(%s.s, (int)(sd & 7u));" % (gvar, st["echo_fn"], gvar))
            for mname, mty, _, _ in st["members"]:
                lines.append("        " + _hash_expr_stmt("%s.s.%s" % (gvar, mname), mty))
            # Hash canary guard bytes (detects 1-byte OOB write in packed bit-fields!)
            lines.append("        h = mc_bytes(h, %s.pre, sizeof(%s.pre));" % (gvar, gvar))
            lines.append("        h = mc_bytes(h, %s.post, sizeof(%s.post));" % (gvar, gvar))
            lines.append("    }")

        #    (B) 2D VLA + VLA pointer arithmetic (p + k, q - k, p += k, p - q) + goto unwind
        if self.r.chance(45):
            r_v = self.fresh("vr")
            c_v = self.fresh("vc")
            mat = self.fresh("vm")
            vp = self.fresh("vp")
            vq = self.fresh("vq")
            vout = self.fresh("vout")
            ety = self.r.pick((STD_TYPES[3], STD_TYPES[5], STD_TYPES[9], STD_TYPES[12]))
            lines.append("    {")
            lines.append("        int %s = 4 + (int)(sd & 1u);" % r_v)
            lines.append("        int %s = 3 + (int)((sd >> 1) & 3u);" % c_v)
            lines.append("        %s %s[%s][%s];" % (ety.spelling, mat, r_v, c_v))
            lines.append("        for (int i = 0; i < %s; i++)" % r_v)
            lines.append("            for (int j = 0; j < %s; j++)" % c_v)
            lines.append("                %s[i][j] = (%s)(i * 19 + j * 5 + (int)(sd & 7u));"
                         % (mat, ety.spelling))
            lines.append("        %s (*%s)[%s] = &%s[0];" % (ety.spelling, vp, c_v, mat))
            lines.append("        %s (*%s)[%s] = %s + 2;" % (ety.spelling, vq, c_v, vp))
            lines.append("        %s += 3;" % vp)
            lines.append("        %s -= 1;" % vq)
            lines.append("        " + _hash_expr_stmt("(*%s)[1]" % vp, ety))
            lines.append("        " + _hash_expr_stmt("(*%s)[%s - 1]" % (vq, c_v), ety))
            lines.append("        h = mc_mix(h, (mc_u64)(%s - %s) ^ (mc_u64)sizeof(%s) ^ (mc_u64)sizeof(*%s));"
                         % (vp, vq, mat, vp))
            lines.append("        if (sd & 4u) goto %s;" % vout)
            lines.append("        h = mc_mix(h, 0x13579BDFULL);")
            lines.append("    }")
            lines.append("    %s:" % vout)

        #    (C) setjmp/longjmp frame with volatile 64-bit / double / int assignment RHS
        if self.r.chance(30):
            jb = self.fresh("jb")
            vj = self.fresh("vj")
            v64 = self.fresh("v64")
            vd = self.fresh("vd")
            lines.append("    {")
            lines.append("        jmp_buf %s;" % jb)
            lines.append("        volatile int %s = 0;" % vj)
            lines.append("        volatile long long %s = 100LL;" % v64)
            lines.append("        volatile double %s = 1.5;" % vd)
            lines.append("        %s = setjmp(%s);" % (vj, jb))
            lines.append("        if (%s == 0) {" % vj)
            lines.append("            %s = (long long)(sd + 7u);" % v64)
            lines.append("            %s = 3.25;" % vd)
            lines.append("            longjmp(%s, 1 + (int)(sd & 7u));" % jb)
            lines.append("        }")
            lines.append("        h = mc_mix(h, (mc_u64)(uint32_t)%s ^ (mc_u64)%s ^ mc_dbits(%s));"
                         % (vj, v64, vd))
            lines.append("    }")

        #    (D) // comment line-splice check + 1.0/0.0 isinf check
        if self.r.chance(25):
            spv = self.fresh("sp")
            lines.append("    int %s = 7;" % spv)
            lines.append("    // C phase-2 spliced comment \\")
            lines.append("    %s = 999;" % spv)
            lines.append("    h = mc_mix(h, (mc_u64)(uint32_t)%s + (mc_u64)isinf(1.0 / 0.0));" % spv)

        # 4. Fold all locals + globals + side-effect counter into h
        for vname, vty, is_at in locals_env:
            expr = ("atomic_load(&%s)" % vname) if is_at else vname
            lines.append("    " + _hash_expr_stmt(expr, vty))
        lines.append("    h = mc_mix(h, (mc_u64)(uint32_t)mc_side_cnt);")
        lines.append("    return h;")
        lines.append("}")
        return "\n".join(lines)

    def build_program(self) -> str:
        self.build_type_universe()
        self.build_helper_funcs()
        self.build_consteval_block()
        for i in range(self.num_funcs):
            self.func_bodies.append(self.build_function(i))

        calls = []
        for i in range(self.num_funcs):
            s_i = self.r.next64() & 0xFFFFFFFF
            calls.append("    total = mc_mix(total, mf_%03d(0x%08Xu));" % (i, s_i))
        for gname, gty, is_at in self.globals:
            expr = ("atomic_load(&%s)" % gname) if is_at else gname
            calls.append("    " + _hash_expr_stmt(expr, gty).replace("h =", "total =").replace("mc_mix(h,", "mc_mix(total,").replace("mc_zh(h,", "mc_zh(total,").replace("mc_fh(h,", "mc_fh(total,").replace("mc_bh(h,", "mc_bh(total,"))
        for aname, aty, alen in self.global_arrays:
            for k in range(alen):
                calls.append("    " + _hash_expr_stmt("%s[%d]" % (aname, k), aty).replace("h =", "total =").replace("mc_mix(h,", "mc_mix(total,").replace("mc_zh(h,", "mc_zh(total,").replace("mc_fh(h,", "mc_fh(total,").replace("mc_bh(h,", "mc_bh(total,"))

        parts = [
            "/* MiniCC Compositional Modern-C (C11/C17/C23) differential fuzzer - seed=%d */"
            % self.seed,
            C23_HELPERS,
            "\n\n".join(self.file_decls),
            "\n\n".join(self.func_bodies),
            "int main(void)\n{\n"
            "    mc_u64 total = 0x84222325CBF29CE4ULL;\n"
            + "\n".join(calls) + "\n"
            "    uint32_t chk = (uint32_t)(total ^ (total >> 32));\n"
            "    printf(\"checksum = %08X\\n\", chk);\n"
            "    return 0;\n"
            "}\n",
        ]
        return "\n\n".join(parts)


def generate_c23_program(seed: int, num_funcs: int | None = None) -> str:
    """Generate one complete, UB-free, compositional ISO C11/C17/C23 program."""
    return RandomProgramBuilder(seed, num_funcs=num_funcs).build_program()


# ===========================================================================
# Engine 2: Deep Csmith -> C11/C17/C23 Semantic Upgrader (csmith-c23)
# ===========================================================================

_LOCAL_SCALAR_DECL_RE = re.compile(
    r"^(    )(int8_t|uint8_t|int16_t|uint16_t|int32_t|uint32_t|int64_t|uint64_t)"
    r"(\s+)(l_\d+)(\s*=\s*)([^;{}]+)(;\s*)$"
)
_LOCAL_PTR_DECL_RE = re.compile(
    r"^(    )((?:int8_t|uint8_t|int16_t|uint16_t|int32_t|uint32_t|int64_t|uint64_t)\s*\*)"
    r"(\s*)(l_\d+)(\s*=\s*)(&g_\d+|&l_\d+)(;\s*)$"
)
_GLOBAL_SCALAR_RE = re.compile(
    r"^(static\s+)(int16_t|uint16_t|int32_t|uint32_t|int64_t|uint64_t)"
    r"(\s+g_\d+\s*=\s*[^;{}]+;\s*)$"
)
_HEX_ANY_RE = re.compile(r"\b0x([0-9A-Fa-f]{2,8})([UuLl]*)\b")
_ZERO_BRACE_RE = re.compile(r"=\s*\{0[UuLl]*\}")
_VOID_NULL_RE = re.compile(r"\(void\*\)0\b")
_SAFE_GLOBAL_NAME_RE = re.compile(
    r"^static\s+(?:int8_t|uint8_t|int16_t|uint16_t|int32_t|uint32_t|int64_t|uint64_t)\s+(g_\d+)\s*="
)
_PACKED_STRUCT_DECL_RE = re.compile(r"^(\s*struct)(\s+\w+\s*\{)")


def rewrite_pragma_pack_to_gnu(csmith_src: str) -> str:
    """Convert Csmith `#pragma pack(1)` struct blocks into `__attribute__((packed))`.

    MiniCC implements GNU `__attribute__((packed))` rather than MSVC
    `#pragma pack(1)`.  Translating Csmith's packed struct blocks lets BOTH
    GCC and MiniCC test real packed bit-fields and odd-size structs identically!
    """
    out: list[str] = []
    pack_depth = 0
    for ln in csmith_src.splitlines():
        s = ln.strip()
        if s.startswith("#pragma pack(push)") or s == "#pragma pack(1)":
            if s == "#pragma pack(1)":
                pack_depth += 1
            continue
        if s.startswith("#pragma pack(pop)") or s == "#pragma pack()":
            if pack_depth > 0:
                pack_depth -= 1
            continue
        if pack_depth > 0:
            m = _PACKED_STRUCT_DECL_RE.match(ln)
            if m and "__attribute__" not in ln:
                ln = m.group(1) + " __attribute__((packed))" + m.group(2) + ln[m.end():]
        out.append(ln)
    return "\n".join(out) + "\n"


def _upgrade_hex_digits(line: str, rng: Rng) -> str:
    if '"' in line or "'" in line:
        return line

    def repl_hex(m: re.Match) -> str:
        digits = m.group(1)
        suf = m.group(2)
        if len(digits) == 2:
            if not rng.chance(25):
                return m.group(0)
            return _bin_literal(int(digits, 16), 8) + suf
        if len(digits) >= 4:
            if not rng.chance(35):
                return m.group(0)
            mid = len(digits) // 2
            return "0x" + digits[:mid] + "'" + digits[mid:] + suf
        return m.group(0)

    return _HEX_ANY_RE.sub(repl_hex, line)


def _build_live_c23_mixer(seed: int, live_globals: list[str]) -> str:
    """Emit a compositional C11/C17/C23 mixer driven by live Csmith state."""
    b = RandomProgramBuilder(seed ^ 0x51A7C230DEADBEEF, num_funcs=3)
    b.build_type_universe()
    b.build_helper_funcs()
    b.build_consteval_block()
    bodies = [b.build_function(i) for i in range(3)]
    extra_fold = []
    for g in live_globals[:4]:
        extra_fold.append("    seed_in ^= (uint32_t)(%s);" % g)
    return (
        "\n/* --- Csmith-C23 Live Compositional Modern-C Mixer --- */\n"
        + "\n\n".join(b.file_decls) + "\n\n"
        + "\n\n".join(bodies) + "\n\n"
        "static uint32_t c23_live_mix(uint32_t seed_in)\n"
        "{\n"
        + ("\n".join(extra_fold) + "\n" if extra_fold else "")
        + "    mc_u64 r = mf_000(seed_in);\n"
        "    r = mc_mix(r, mf_001((uint32_t)(r ^ seed_in)));\n"
        "    r = mc_mix(r, mf_002((uint32_t)((r >> 32) ^ seed_in)));\n"
        "    return (uint32_t)(r ^ (r >> 32));\n"
        "}\n"
    )


def upgrade_csmith_to_c23(csmith_src: str, seed: int) -> str:
    """Semantically upgrade a stock Csmith program into ISO C11/C17/C23."""
    rng = Rng(seed ^ 0xA11CE23C5317F00D)
    csmith_src = rewrite_pragma_pack_to_gnu(csmith_src)
    lines = csmith_src.splitlines()

    live_globals: list[str] = []
    safe_ptr_targets: set[str] = set()
    for ln in lines:
        if "volatile" in ln or "[" in ln or "*" in ln or "const " in ln:
            continue
        m = _SAFE_GLOBAL_NAME_RE.match(ln)
        if m:
            live_globals.append(m.group(1))
            safe_ptr_targets.add("&" + m.group(1))

    preamble = (
        "/* Upgraded from stock Csmith to ISO C11/C17/C23 by csmith_modern.py */\n"
        "#include \"csmith.h\"\n"
        + C23_HELPERS
        + "constexpr uint32_t C23_MAGIC_MASK = 0x5A3C'96F0U;\n"
        "static_assert(C23_MAGIC_MASK != 0U);\n"
        "enum c23_tag_u8 : uint8_t { C23_T0 = 0b0000'0101U, C23_T1 = 0b1010'0011U };\n"
        "static_assert(sizeof(enum c23_tag_u8) == 1);\n"
        "static _Atomic uint64_t c23_live_acc = 0x123456789ABCDEF0ULL;\n"
        "#define C23_GEN_ID(x) _Generic((x), \\\n"
        "    int8_t: (x), uint8_t: (x), int16_t: (x), uint16_t: (x), \\\n"
        "    int32_t: (x), uint32_t: (x), int64_t: (x), uint64_t: (x), \\\n"
        "    default: (x))\n"
    )

    out: list[str] = []
    in_main = False
    replaced_include = False
    lbl_counter = 0
    mixer_inserted = False
    mixer_code = _build_live_c23_mixer(seed, live_globals)
    injected_in_func = 0

    for ln in lines:
        if not replaced_include and ln.strip() == '#include "csmith.h"':
            out.append(preamble)
            replaced_include = True
            continue

        if ln.startswith("int main ") or ln.startswith("int main("):
            if not mixer_inserted:
                out.append(mixer_code)
                mixer_inserted = True
            in_main = True

        if in_main and "platform_main_end(" in ln:
            out.append("    transparent_crc(c23_live_mix(crc32_context ^ (uint32_t)c23_live_acc), \"c23_live\", print_hash_value);")
            out.append("    transparent_crc((uint32_t)(c23_live_acc >> 32), \"c23_acc_hi\", print_hash_value);")
            out.append(ln)
            continue

        stripped = ln.lstrip()
        if stripped.startswith("/*") or stripped.startswith("*") or stripped.startswith("//"):
            out.append(ln)
            continue

        # Global scalar _Alignas(8/16) upgrades
        mg = _GLOBAL_SCALAR_RE.match(ln)
        if mg and "volatile" not in ln and rng.chance(25):
            al = rng.pick((8, 16))
            ln = "%s_Alignas(%d) %s%s" % (mg.group(1), al, mg.group(2), mg.group(3))
            ln = _upgrade_hex_digits(ln, rng)
            out.append(ln)
            continue

        # Local scalar declaration upgrades + in-function live C23 pressure!
        ms = _LOCAL_SCALAR_DECL_RE.match(ln)
        if ms and not in_main:
            indent, ty, sp, name, eq, init_expr, semi = ms.groups()
            init_expr_mut = _upgrade_hex_digits(init_expr, rng)
            pick = rng.rnd(100)
            if pick < 22:
                ln = "%sauto %s%s(%s)(%s)%s" % (indent, name, eq, ty, init_expr_mut, semi)
            elif pick < 42:
                ln = "%stypeof_unqual(const %s)%s%s%sC23_GEN_ID((%s)(%s))%s" % (
                    indent, ty, sp, name, eq, ty, init_expr_mut, semi)
            elif pick < 58:
                ln = "%stypeof((%s)0)%s%s%s%s%s" % (
                    indent, ty, sp, name, eq, init_expr_mut, semi)
            elif pick < 72:
                al = rng.pick((8, 16))
                ln = "%s_Alignas(%d) %s%s%s%s%s%s" % (
                    indent, al, ty, sp, name, eq, init_expr_mut, semi)
            elif pick < 84:
                lbl_counter += 1
                ln = "%sc23_ld_%d:\n%s[[maybe_unused]] %s%s%s%s%s%s" % (
                    indent, lbl_counter, indent, ty, sp, name, eq, init_expr_mut, semi)
            else:
                ln = "%s%s%s%s%s%s%s" % (indent, ty, sp, name, eq, init_expr_mut, semi)
            out.append(ln)
            # Inject live cross-type C23 computation right inside Csmith's hot functions
            # so _BitInt / _Complex / _Atomic collide with Csmith's stack frames & -O1!
            if injected_in_func < 6 and rng.chance(25):
                injected_in_func += 1
                w_bi = rng.pick((40, 65, 97, 128))
                out.append(
                    "%s{ unsigned _BitInt(%d) _cb = (unsigned _BitInt(%d))(uint64_t)(%s);"
                    " _cb <<= ((unsigned int)(%s) & 7u); _cb ^= 0x5A5Auwb;"
                    " double _Complex _cz = CMPLX((double)((int)(%s) & 15), 1.5);"
                    " c23_live_acc ^= (uint64_t)_cb ^ mc_dbits(creal(_cz * CMPLX(0.5, 0.25))); }"
                    % (indent, w_bi, w_bi, name, name, name)
                )
            continue

        # Local pointer declaration upgrades
        mp = _LOCAL_PTR_DECL_RE.match(ln)
        if mp and not in_main and mp.group(6) in safe_ptr_targets and rng.chance(40):
            indent, pty, sp, name, eq, rhs, semi = mp.groups()
            if rng.chance(50):
                ln = "%sauto %s%s%s%s" % (indent, name, eq, rhs, semi)
            else:
                ln = "%stypeof(%s) %s%s%s%s" % (indent, rhs, name, eq, rhs, semi)
            out.append(ln)
            continue

        if "(void*)0" in ln:
            def _null_repl(m: re.Match) -> str:
                return "nullptr" if rng.chance(60) else m.group(0)
            ln = _VOID_NULL_RE.sub(_null_repl, ln)

        if "{0" in ln:
            def _zb_repl(m: re.Match) -> str:
                return "= {}" if rng.chance(60) else m.group(0)
            ln = _ZERO_BRACE_RE.sub(_zb_repl, ln)

        ln = _upgrade_hex_digits(ln, rng)

        if ln == "    }" and not in_main and rng.chance(15):
            lbl_counter += 1
            out.append("    c23_eb_%d:" % lbl_counter)

        out.append(ln)

    return "\n".join(out) + "\n"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="MiniCC Compositional Modern-C (C11/C17/C23) generator")
    ap.add_argument("--mode", choices=["c23", "csmith-c23"], default="c23")
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--funcs", type=int, default=0,
                    help="number of functions (0 = randomized 8..16)")
    ap.add_argument("--csmith", default="csmith")
    args = ap.parse_args(argv)

    if args.mode == "c23":
        nf = args.funcs if args.funcs > 0 else None
        sys.stdout.write(generate_c23_program(args.seed, num_funcs=nf))
        return 0

    cp = subprocess.run(
        [args.csmith, "--packed-struct", "--max-funcs", "6",
         "--max-block-depth", "3", "--max-expr-complexity", "6",
         "--seed", str(args.seed)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, check=True,
    )
    sys.stdout.write(upgrade_csmith_to_c23(cp.stdout, args.seed))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
