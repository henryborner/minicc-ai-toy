#!/usr/bin/env python3
"""Compositional Dual-Syntax (AT&T & Intel) Inline-ASM & ISA Encoder Fuzzer.

100% original MIT code, Python 3 standard library only.

Two complementary engines:
1. Executable Multi-Instruction Inline-ASM Differential:
   Randomly composes 1..5 interacting x86-32 instructions per function across
   ALU, shifts/rotates (imm and %cl), shld/shrd, bit-test/scan, cmovcc/setcc,
   movzx/movsx (8/16-bit), bswap, imul/mul/div/idiv, lea/SIB with signed
   displacements, "A" (64-bit EDX:EAX), "m" memory operands, x87 with "t"/"f"
   constraints, `asm goto` (including inside VLA scopes), and top-level
   `asm(...)` with `.L*` local labels.  Compared at -O0/-O1 against Clang -m32.

2. Non-Executable ISA Encoding Differential (Objdump Oracle):
   Generates valid x86-32 instructions that cannot execute safely in Ring-3
   (`lcall *mem`, `ljmp *mem`, `%fs:`/`%gs:`/`%es:` segment overrides on
   `mov`/`movzx`/`movsx`/`add`/`cmp`/`fld`/`fstp`, `cli`/`sti`/`hlt`/`in`/`out`,
   `lgdt`/`lidt`/`mov cr0/cr3`, `lock cmpxchg`/`lock xadd`, `rep movsb/stosd`),
   compiles `-c` with both MiniCC and Clang `-m32`, and compares normalized
   `objdump -d -M intel` decoded instructions to catch opcode/ModRM/prefix bugs.
"""
from __future__ import annotations

import random
import re

ASM_NL = "\\n\\t"

ALU_OPS = ("add", "sub", "and", "or", "xor", "adc", "sbb")
SHIFT_OPS = ("shl", "shr", "sar", "rol", "ror")
CONDS = ("e", "ne", "l", "le", "g", "ge", "b", "be", "a", "ae", "s", "ns")
BIT_OPS = ("bt", "bts", "btr", "btc")
BIT_CONDS = ("c", "b", "nc", "ae")

EXEC_KINDS = (
    "alu_chain",
    "shift_imm",
    "shift_cl",
    "shld_shrd",
    "bit_ops",
    "cmov_chain",
    "bsx_bswap",
    "mul_div",
    "movzx_sx",
    "sib_disp",
    "mem_op",
    "edx_eax_A",
    "x87_mem",
    "x87_t_constraint",
    "asm_goto_vla",
    "top_asm_label",
)


def _asm_join(dialect: str, lines: list[str]) -> str:
    head = [".att_syntax prefix"] if dialect == "att" else []
    return ASM_NL.join(head + lines)


def emit_exec_asm_func(rng: random.Random, idx: int, dialect: str,
                       top_asms: list[str]) -> tuple[str, str]:
    """Return (C source for one function, call expression in main)."""
    kind = rng.choice(EXEC_KINDS)

    if kind == "alu_chain":
        # Random chain of 2..4 interacting ALU instructions!
        n_ops = rng.randint(2, 4)
        insns: list[str] = ["movl %1, %0"] if dialect == "att" else ["mov %0, %1"]
        for _ in range(n_ops):
            op = rng.choice(ALU_OPS)
            if op in ("adc", "sbb"):
                insns.append(rng.choice(("stc", "clc")))
            use_imm = rng.random() < 0.35
            if use_imm:
                imm = rng.randrange(-128, 256)
                if dialect == "att":
                    insns.append(f"{op}l ${imm}, %0")
                else:
                    insns.append(f"{op} %0, {imm}")
            else:
                src_op = rng.choice(("%2", "%3"))
                if dialect == "att":
                    insns.append(f"{op}l {src_op}, %0")
                else:
                    insns.append(f"{op} %0, {src_op}")
        if rng.random() < 0.4:
            uop = rng.choice(("neg", "not", "inc", "dec"))
            insns.append(f"{uop}l %0" if dialect == "att" else f"{uop} %0")
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int a, int b, int c)\n{{\n    int r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "r"(a), "r"(b), "r"(c) : "cc");\n'
            f"    return r;\n}}\n"
        )
        return src, f"f{idx}({rng.randrange(-50000, 50000)}, {rng.randrange(-4096, 4096)}, {rng.randrange(-4096, 4096)})"

    if kind == "shift_imm":
        n_ops = rng.randint(1, 3)
        insns = ["movl %1, %0"] if dialect == "att" else ["mov %0, %1"]
        for _ in range(n_ops):
            op = rng.choice(SHIFT_OPS)
            imm = rng.randrange(0, 32)
            insns.append(f"{op}l ${imm}, %0" if dialect == "att" else f"{op} %0, {imm}")
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int a)\n{{\n    int r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "r"(a) : "cc");\n'
            f"    return r;\n}}\n"
        )
        return src, f"f{idx}((int)0x{rng.getrandbits(32):08X}u)"

    if kind == "shift_cl":
        op = rng.choice(SHIFT_OPS)
        cnt = rng.randrange(0, 32)
        if dialect == "att":
            insns = ["movl %1, %0", f"{op}l %%cl, %0"]
        else:
            insns = ["mov %0, %1", f"{op} %0, cl"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int a, int c)\n{{\n    int r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "r"(a), "c"(c) : "cc");\n'
            f"    return r;\n}}\n"
        )
        return src, f"f{idx}((int)0x{rng.getrandbits(32):08X}u, {cnt})"

    if kind == "shld_shrd":
        op = rng.choice(("shld", "shrd"))
        imm = rng.randrange(1, 31)
        if dialect == "att":
            insns = ["movl %1, %0", f"{op}l ${imm}, %2, %0"]
        else:
            insns = ["mov %0, %1", f"{op} %0, %2, {imm}"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int a, int b)\n{{\n    int r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "r"(a), "r"(b) : "cc");\n'
            f"    return r;\n}}\n"
        )
        return src, f"f{idx}((int)0x{rng.getrandbits(32):08X}u, (int)0x{rng.getrandbits(32):08X}u)"

    if kind == "bit_ops":
        bop = rng.choice(BIT_OPS)
        bit = rng.randrange(0, 32)
        cc = rng.choice(BIT_CONDS)
        if dialect == "att":
            insns = ["movl %2, %0", f"{bop}l ${bit}, %0", f"set{cc} %1"]
        else:
            insns = ["mov %0, %2", f"{bop} %0, {bit}", f"set{cc} %1"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(unsigned v)\n{{\n    unsigned r;\n    unsigned char c;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r), "=q"(c) : "r"(v) : "cc");\n'
            f"    return (int)(r ^ ((unsigned)c << 16));\n}}\n"
        )
        return src, f"f{idx}(0x{rng.getrandbits(32):08X}u)"

    if kind == "cmov_chain":
        cc1 = rng.choice(CONDS)
        cc2 = rng.choice(CONDS)
        if dialect == "att":
            insns = ["cmpl %2, %1", f"cmov{cc1}l %2, %0",
                     "cmpl %3, %0", f"cmov{cc2}l %3, %0"]
        else:
            insns = ["cmp %1, %2", f"cmov{cc1} %0, %2",
                     "cmp %0, %3", f"cmov{cc2} %0, %3"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int a, int b, int c)\n{{\n    int r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "0"(a), "r"(b), "r"(c) : "cc");\n'
            f"    return r;\n}}\n"
        )
        return src, f"f{idx}({rng.randrange(-2000, 2000)}, {rng.randrange(-2000, 2000)}, {rng.randrange(-2000, 2000)})"

    if kind == "bsx_bswap":
        op = rng.choice(("bsf", "bsr"))
        do_bswap = rng.random() < 0.6
        if dialect == "att":
            insns = [f"{op}l %1, %0"] + (["bswapl %0"] if do_bswap else [])
        else:
            insns = [f"{op} %0, %1"] + (["bswap %0"] if do_bswap else [])
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(unsigned v)\n{{\n    unsigned r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "r"(v | 1u) : "cc");\n'
            f"    return (int)r;\n}}\n"
        )
        return src, f"f{idx}(0x{rng.getrandbits(32):08X}u)"

    if kind == "mul_div":
        variant = rng.randrange(3)
        if variant == 0:
            # 3-operand imul
            imm = rng.randrange(-500, 500)
            if dialect == "att":
                insns = [f"imull ${imm}, %1, %0", "addl %2, %0"]
            else:
                insns = [f"imul %0, %1, {imm}", "add %0, %2"]
            body = _asm_join(dialect, insns)
            src = (
                f"static int f{idx}(int a, int b)\n{{\n    int r;\n"
                f'    __asm__ __volatile__("{body}"\n'
                f'                         : "=&r"(r) : "r"(a), "r"(b) : "cc");\n'
                f"    return r;\n}}\n"
            )
            return src, f"f{idx}({rng.randrange(-1000, 1000)}, {rng.randrange(-1000, 1000)})"
        if variant == 1:
            # unsigned div producing quotient + remainder via explicit eax/edx
            if dialect == "att":
                insns = ["xorl %%edx, %%edx", "divl %2"]
            else:
                insns = ["xor edx, edx", "div %2"]
            body = _asm_join(dialect, insns)
            src = (
                f"static int f{idx}(unsigned a, unsigned b)\n{{\n"
                f"    unsigned q, rem;\n"
                f'    __asm__ __volatile__("{body}"\n'
                f'                         : "=a"(q), "=d"(rem) : "r"(b), "0"(a) : "cc");\n'
                f"    return (int)(q ^ (rem * 17u));\n}}\n"
            )
            return src, f"f{idx}(0x{rng.getrandbits(24):06X}u, {rng.randrange(1, 500)}u)"
        # signed idiv with cdq
        if dialect == "att":
            insns = ["cltd", "idivl %2"]
        else:
            insns = ["cdq", "idiv %2"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int a, int b)\n{{\n"
            f"    int q, rem;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=a"(q), "=d"(rem) : "r"(b), "0"(a) : "cc");\n'
            f"    return q ^ (rem * 13);\n}}\n"
        )
        return src, f"f{idx}({rng.randrange(-50000, 50000)}, {rng.choice((-7, -3, 3, 7, 13, -19))})"

    if kind == "movzx_sx":
        op = rng.choice(("movzb", "movsb", "movzw", "movsw"))
        if dialect == "att":
            if op in ("movzb", "movsb"):
                insns = [f"{op}l (%1), %0"]
            else:
                insns = [f"{op}l (%1), %0"]
        else:
            if op == "movzb":
                insns = ["movzx %0, byte ptr [%1]"]
            elif op == "movsb":
                insns = ["movsx %0, byte ptr [%1]"]
            elif op == "movzw":
                insns = ["movzx %0, word ptr [%1]"]
            else:
                insns = ["movsx %0, word ptr [%1]"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(unsigned v)\n{{\n"
            f"    unsigned tmp = v; int r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "r"(&tmp) : "memory");\n'
            f"    return r;\n}}\n"
        )
        return src, f"f{idx}(0x{rng.getrandbits(32):08X}u)"

    if kind == "sib_disp":
        disp = rng.choice((-8, -4, 0, 4, 8, 12))
        if dialect == "att":
            insns = [f"movl {disp}(%1,%2,4), %0", f"leal 7(%0,%3,2), %0"]
        else:
            sign_d = f"+ {disp}" if disp >= 0 else f"- {-disp}"
            insns = [f"mov %0, [%1 + %2*4 {sign_d}]", "lea %0, [%0 + %3*2 + 7]"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(const int *p, int ix, int ex)\n{{\n    int r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=&r"(r) : "r"(p), "r"(ix), "r"(ex));\n'
            f"    return r;\n}}\n"
        )
        return src, f"__SIB__{idx}"

    if kind == "mem_op":
        # Direct "m" memory operand constraint with add/xor/xchg
        op = rng.choice(("add", "sub", "xor"))
        if dialect == "att":
            insns = [f"{op}l %1, %0"]
        else:
            insns = [f"{op} %0, %1"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int a, int b)\n{{\n"
            f"    int mem = a;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "+m"(mem) : "r"(b) : "cc");\n'
            f"    return mem;\n}}\n"
        )
        return src, f"f{idx}({rng.randrange(-10000, 10000)}, {rng.randrange(-10000, 10000)})"

    if kind == "edx_eax_A":
        # 64-bit "A" constraint (EDX:EAX) — tests both 64-bit and 32-bit inputs!
        use_32_in = rng.random() < 0.5
        if dialect == "att":
            insns = ["addl $5, %%eax", "adcl $1, %%edx"]
        else:
            insns = ["add eax, 5", "adc edx, 1"]
        body = _asm_join(dialect, insns)
        if use_32_in:
            src = (
                f"static int f{idx}(unsigned a)\n{{\n"
                f"    unsigned long long out;\n"
                f'    __asm__ __volatile__("{body}"\n'
                f'                         : "=A"(out) : "A"((unsigned long long)a) : "cc");\n'
                f"    return (int)(out ^ (out >> 32));\n}}\n"
            )
            return src, f"f{idx}(0x{rng.getrandbits(32):08X}u)"
        src = (
            f"static int f{idx}(unsigned long long a)\n{{\n"
            f"    unsigned long long out;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=A"(out) : "A"(a) : "cc");\n'
            f"    return (int)(out ^ (out >> 32));\n}}\n"
        )
        return src, f"f{idx}(0x{rng.getrandbits(64):016X}ULL)"

    if kind == "x87_mem":
        op = rng.choice(("fadd", "fsub", "fmul"))
        if dialect == "att":
            insns = ["flds (%0)", f"{op}s 4(%0)", "fabs", "fstps 8(%0)"]
        else:
            insns = ["fld dword ptr [%0]", f"{op} dword ptr [%0+4]",
                     "fabs", "fstp dword ptr [%0+8]"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(float a, float b)\n{{\n"
            f"    float v[4] = {{ a, b, 0.0f, 0.0f }};\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : : "r"(&v[0]) : "st", "memory");\n'
            f"    return (int)(v[2] * 16.0f);\n}}\n"
        )
        return src, f"f{idx}({rng.randrange(1, 64)}.5f, {rng.randrange(1, 32)}.25f)"

    if kind == "x87_t_constraint":
        # x87 "=t" / "0" constraint with an integer operand too (stresses ordering!)
        op = rng.choice(("fchs", "fabs"))
        body = _asm_join(dialect, [op])
        src = (
            f"static int f{idx}(double a, int k)\n{{\n"
            f"    double r;\n"
            f'    __asm__ __volatile__("{body}"\n'
            f'                         : "=t"(r) : "0"(a));\n'
            f"    return (int)(r * 4.0) + k;\n}}\n"
        )
        return src, f"f{idx}({rng.randrange(-64, 64)}.25, {rng.randrange(-100, 100)})"

    if kind == "asm_goto_vla":
        # asm goto jumping out of a VLA block (tests VLA stack unwind + asm goto!)
        if dialect == "att":
            insns = ["cmpl $0, %0", "jg %l[pos_lbl]"]
        else:
            insns = ["cmp %0, 0", "jg %l[pos_lbl]"]
        body = _asm_join(dialect, insns)
        src = (
            f"static int f{idx}(int x, int n)\n{{\n"
            f"    int acc = 10;\n"
            f"    {{\n"
            f"        int vla[n];\n"
            f"        vla[0] = x + 3;\n"
            f"        acc += vla[0];\n"
            f'        __asm__ __volatile__ goto("{body}"\n'
            f'                                  : : "r"(x) : "cc" : pos_lbl);\n'
            f"        acc += 100;\n"
            f"    }}\n"
            f"    return acc;\n"
            f"pos_lbl:\n"
            f"    return acc + 7;\n}}\n"
        )
        return src, f"f{idx}({rng.randrange(-20, 20)}, {rng.randrange(2, 8)})"

    # top_asm_label: top-level asm function with `.L*` local labels!
    fn = f"top_asm_fn_{idx}"
    lbl = f".Ltop_skip_{idx}"
    kval = rng.randrange(1, 50)
    if dialect == "att":
        ta = (
            f'__asm__(".text\\n\\t"\n'
            f'        ".globl {fn}\\n\\t"\n'
            f'        "{fn}:\\n\\t"\n'
            f'        "movl 4(%esp), %eax\\n\\t"\n'
            f'        "cmpl $0, %eax\\n\\t"\n'
            f'        "jge {lbl}\\n\\t"\n'
            f'        "negl %eax\\n\\t"\n'
            f'        "{lbl}:\\n\\t"\n'
            f'        "addl ${kval}, %eax\\n\\t"\n'
            f'        "ret\\n\\t");\n'
            f"extern int {fn}(int x);\n"
        )
    else:
        ta = (
            f'__asm__(".text\\n\\t"\n'
            f'        ".globl {fn}\\n\\t"\n'
            f'        "{fn}:\\n\\t"\n'
            f'        "mov eax, dword ptr [esp+4]\\n\\t"\n'
            f'        "cmp eax, 0\\n\\t"\n'
            f'        "jge {lbl}\\n\\t"\n'
            f'        "neg eax\\n\\t"\n'
            f'        "{lbl}:\\n\\t"\n'
            f'        "add eax, {kval}\\n\\t"\n'
            f'        "ret\\n\\t");\n'
            f"extern int {fn}(int x);\n"
        )
    top_asms.append(ta)
    return "", f"{fn}({rng.randrange(-500, 500)})"


def generate_exec_asm_program(rng: random.Random, dialect: str,
                              nfuncs: int = 5) -> str:
    parts = ["#include <stdio.h>\n\n"]
    top_asms: list[str] = []
    funcs: list[str] = []
    calls: list[str] = []
    for idx in range(nfuncs):
        src, call = emit_exec_asm_func(rng, idx, dialect, top_asms)
        if src:
            funcs.append(src)
        if call.startswith("__SIB__"):
            funcs.append(
                f"static int sib_case_{idx}(void)\n{{\n"
                f"    int arr[12];\n"
                f"    for (int i = 0; i < 12; i++) arr[i] = i * 5 + 3;\n"
                f"    return f{idx}(arr + 4, 2, 9);\n}}\n"
            )
            calls.append(f"sib_case_{idx}()")
        else:
            calls.append(call)
    parts.extend(top_asms)
    parts.append("\n")
    parts.extend(funcs)
    parts.append("\nint main(void)\n{\n")
    for idx, call in enumerate(calls):
        parts.append(f'    printf("{idx}: %d\\n", {call});\n')
    parts.append("    return 0;\n}\n")
    return "".join(parts)


# ---------------------------------------------------------------------------
# Engine 2: Non-Executable ISA Encoding Differential (Objdump Oracle)
# ---------------------------------------------------------------------------

# Pairs of (att_insn, intel_insn) that both MiniCC and Clang -m32 encode identically.
ENC_INSN_POOL: list[tuple[str, str]] = [
    # Far call / far jump (indirect & direct) - catches lcall vs ljmp opcode bugs!
    ("lcalll *(%eax)", "call fword ptr [eax]"),
    ("ljmpl *(%eax)", "jmp fword ptr [eax]"),
    ("lcalll *4(%ebx)", "call fword ptr [ebx+4]"),
    ("ljmpl *8(%ecx)", "jmp fword ptr [ecx+8]"),
    # Segment overrides on mov / movzx / movsx / alu / x87!
    ("movl %fs:0x10, %eax", "mov eax, dword ptr fs:[0x10]"),
    ("movl %gs:0x14, %edx", "mov edx, dword ptr gs:[0x14]"),
    ("movl %eax, %fs:0x20", "mov dword ptr fs:[0x20], eax"),
    ("movzbl %fs:(%ebx), %eax", "movzx eax, byte ptr fs:[ebx]"),
    ("movsbl %gs:4(%ecx), %edx", "movsx edx, byte ptr gs:[ecx+4]"),
    ("movzwl %es:8(%esi), %eax", "movzx eax, word ptr es:[esi+8]"),
    ("movswl %fs:12(%edi), %ecx", "movsx ecx, word ptr fs:[edi+12]"),
    ("addl %fs:4(%eax), %ecx", "add ecx, dword ptr fs:[eax+4]"),
    ("cmpl %gs:(%edx), %eax", "cmp eax, dword ptr gs:[edx]"),
    ("flds %fs:4(%eax)", "fld dword ptr fs:[eax+4]"),
    ("fstps %gs:8(%ebx)", "fstp dword ptr gs:[ebx+8]"),
    # System / privileged / atomic / string instructions
    ("cli", "cli"),
    ("sti", "sti"),
    ("cld", "cld"),
    ("std", "std"),
    ("hlt", "hlt"),
    ("nop", "nop"),
    ("cpuid", "cpuid"),
    ("rdtsc", "rdtsc"),
    ("inb %dx, %al", "in al, dx"),
    ("outb %al, %dx", "out dx, al"),
    ("inw %dx, %ax", "in ax, dx"),
    ("outw %ax, %dx", "out dx, ax"),
    ("inl %dx, %eax", "in eax, dx"),
    ("outl %eax, %dx", "out dx, eax"),
    ("inb $0x60, %al", "in al, 0x60"),
    ("outb %al, $0x20", "out 0x20, al"),
    ("lgdtl (%eax)", "lgdt [eax]"),
    ("lidtl (%edx)", "lidt [edx]"),
    ("movl %cr0, %eax", "mov eax, cr0"),
    ("movl %eax, %cr0", "mov cr0, eax"),
    ("movl %cr3, %ecx", "mov ecx, cr3"),
    ("movl %ecx, %cr3", "mov cr3, ecx"),
    ("movl %cr4, %edx", "mov edx, cr4"),
    ("movl %edx, %cr4", "mov cr4, edx"),
    ("invlpg (%eax)", "invlpg [eax]"),
    ("lock xaddl %eax, (%ecx)", "lock xadd dword ptr [ecx], eax"),
    ("lock cmpxchgl %edx, (%ecx)", "lock cmpxchg dword ptr [ecx], edx"),
    ("lock cmpxchg8b (%esi)", "lock cmpxchg8b qword ptr [esi]"),
    ("rep movsb", "rep movsb"),
    ("rep stosl", "rep stosd"),
    ("rep movsl", "rep movsd"),
    ("xchgl %eax, (%ebx)", "xchg dword ptr [ebx], eax"),
    ("bswapl %ecx", "bswap ecx"),
    ("bswapl %edx", "bswap edx"),
    ("shldl %cl, %edx, %eax", "shld eax, edx, cl"),
    ("shrdl %cl, %ebx, %ecx", "shrd ecx, ebx, cl"),
    ("fninit", "fninit"),
    ("fwait", "fwait"),
    ("fldcw (%eax)", "fldcw word ptr [eax]"),
    ("fnstcw (%eax)", "fnstcw word ptr [eax]"),
    ("fnstsw %ax", "fnstsw ax"),
    ("fsave (%ebx)", "fsave [ebx]"),
    ("frstor (%ebx)", "frstor [ebx]"),
    ("pause", "pause"),
]


def generate_encoding_asm_program(rng: random.Random, dialect: str,
                                  count: int = 12) -> str:
    """Emit a pure top-level asm function for objdump encoding differential."""
    chosen = [rng.choice(ENC_INSN_POOL) for _ in range(count)]
    lines = [".text", ".globl enc_probe", "enc_probe:"]
    if dialect == "intel":
        lines.insert(0, ".intel_syntax noprefix")
    for att_s, intel_s in chosen:
        lines.append(att_s if dialect == "att" else intel_s)
    lines.append("ret")
    if dialect == "intel":
        lines.append(".att_syntax prefix")
    body = "\\n\\t".join(lines)
    return f'__asm__("{body}\\n");\n'


_OBJDUMP_LINE_RE = re.compile(r"^\s*[0-9a-fA-F]+:\s+(?:[0-9a-fA-F]{2}\s+)+(.+)$")


def extract_objdump_mnemonics(dis_text: str, symbol: str = "enc_probe") -> list[str]:
    """Extract normalized Intel-syntax instruction list for `symbol`."""
    in_fn = False
    insns: list[str] = []
    for raw in dis_text.splitlines():
        if f"<{symbol}>:" in raw:
            in_fn = True
            continue
        if in_fn:
            if not raw.strip() or (raw and not raw[0].isspace() and "<" in raw):
                break
            m = _OBJDUMP_LINE_RE.match(raw)
            if m:
                txt = m.group(1).split("#", 1)[0].strip()
                # Normalize internal whitespace & strip redundant `PTR` casing diffs
                txt = re.sub(r"\s+", " ", txt)
                # Treat `rep movs ...` vs `rep movsb` consistently
                txt = txt.replace("DWORD PTR", "dword ptr").replace("WORD PTR", "word ptr")
                txt = txt.replace("BYTE PTR", "byte ptr").replace("QWORD PTR", "qword ptr")
                txt = txt.replace("FWORD PTR", "fword ptr")
                # Short moffset form (`mov eax, fs:0x10`) and ModRM form
                # (`mov eax, dword ptr fs:0x10`) are semantically identical;
                # normalize redundant `dword ptr ` on 32-bit register movs.
                txt = re.sub(r"\b(mov|add|sub|cmp|and|or|xor)\s+(e[a-z]{2}),\s*dword ptr\s+",
                             r"\1 \2,", txt)
                txt = re.sub(r"\b(mov|add|sub|cmp|and|or|xor)\s+dword ptr\s+([^,]+),\s*(e[a-z]{2})\b",
                             r"\1 \2,\3", txt)
                txt = txt.replace(", ", ",")
                insns.append(txt)
    return insns
