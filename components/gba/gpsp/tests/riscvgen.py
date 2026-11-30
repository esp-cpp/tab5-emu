#!/usr/bin/env python3
"""riscvgen: checks every RV32IM encoder in riscv/riscv_codegen.h against the
GNU assembler, like upstream gpSP's tests/mipsgen.c and tests/arm64gen.c.

It writes each case twice, as assembly and as a call to the encoder, builds
the C side with the host compiler and runs it, assembles the other side, and
compares the two instruction streams.

usage: riscvgen.py [--keep DIR]
  CC            host C compiler (default: cc)
  RISCV_PREFIX  cross binutils prefix (default: riscv32-esp-elf-, which is on
                the PATH once ESP-IDF's export.sh has run)
"""
import argparse
import itertools
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
GPSP = os.path.dirname(HERE)

SAMPLE = [("a0", "a1", "a2"), ("t6", "s11", "ra"), ("s0", "t3", "a7"), ("zero", "t0", "t1"), ("s5", "s6", "t4")]


def cases():
    """(assembly, C) pairs, one instruction each."""
    out = []

    def add(asm, c):
        out.append((asm, c))

    for name in ["add", "sub", "sll", "slt", "sltu", "xor", "srl", "sra", "or", "and",
                 "mul", "mulh", "mulhsu", "mulhu", "div", "divu", "rem", "remu"]:
        for rd, a, b in SAMPLE:
            add(f"{name} {rd}, {a}, {b}", f"rv_emit_{name}(rv_{rd}, rv_{a}, rv_{b});")
    for name in ["addi", "slti", "sltiu", "xori", "ori", "andi"]:
        for (rd, a, _), imm in itertools.product(SAMPLE, [0, 1, -1, 2047, -2048, 0x555, -0x2AA]):
            add(f"{name} {rd}, {a}, {imm}", f"rv_emit_{name}(rv_{rd}, rv_{a}, {imm});")
    for name in ["slli", "srli", "srai"]:
        for (rd, a, _), sh in itertools.product(SAMPLE, [0, 1, 7, 16, 31]):
            add(f"{name} {rd}, {a}, {sh}", f"rv_emit_{name}(rv_{rd}, rv_{a}, {sh});")
    for name in ["lb", "lh", "lw", "lbu", "lhu"]:
        for (rd, base, _), off in itertools.product(SAMPLE, [0, 4, -4, 2047, -2048]):
            add(f"{name} {rd}, {off}({base})", f"rv_emit_{name}(rv_{rd}, rv_{base}, {off});")
    for name in ["sb", "sh", "sw"]:
        for (src, base, _), off in itertools.product(SAMPLE, [0, 4, -4, 2047, -2048, 0x7F0]):
            add(f"{name} {src}, {off}({base})", f"rv_emit_{name}(rv_{src}, rv_{base}, {off});")
    for rd in ["a0", "t6", "s1", "zero"]:
        for imm in [0, 1, 0xFFFFF, 0x80000, 0x12345]:
            add(f"lui {rd}, {imm}", f"rv_emit_lui(rv_{rd}, {imm});")
            add(f"auipc {rd}, {imm}", f"rv_emit_auipc(rv_{rd}, {imm});")
    # branches and jumps: the assembler wants a target, so '. + offset'
    for name in ["beq", "bne", "blt", "bge", "bltu", "bgeu"]:
        for (a, b), off in itertools.product([("a0", "a1"), ("t6", "zero"), ("s3", "s4")],
                                             [0, 8, -8, 4094, -4096, 2048, -2050, 0x7FE]):
            add(f"{name} {a}, {b}, . + {off}", f"rv_emit_{name}(rv_{a}, rv_{b}, {off});")
    for rd, off in itertools.product(["zero", "ra", "t0"],
                                     [0, 4, -4, 0xFFFFE, -0x100000, 0x800, -0x802, 0x12346]):
        add(f"jal {rd}, . + {off}", f"rv_emit_jal(rv_{rd}, {off});")
    for rd, rs, off in [("zero", "ra", 0), ("ra", "t0", -4), ("t1", "a0", 2047), ("zero", "t6", -2048)]:
        add(f"jalr {rd}, {off}({rs})", f"rv_emit_jalr(rv_{rd}, rv_{rs}, {off});")
    for asm, c in [("nop", "nop()"), ("mv a0, t6", "mv(rv_a0, rv_t6)"), ("not s3, s4", "not(rv_s3, rv_s4)"),
                   ("neg t0, a5", "neg(rv_t0, rv_a5)"), ("seqz a1, a2", "seqz(rv_a1, rv_a2)"),
                   ("snez a1, a2", "snez(rv_a1, rv_a2)"), ("ret", "ret()"), ("jr t1", "jr(rv_t1)"),
                   ("fence.i", "fence_i()"), ("ebreak", "ebreak()")]:
        add(asm, f"rv_emit_{c};")
    return out


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.exit(f"riscvgen: {' '.join(cmd)} failed:\n{r.stdout}{r.stderr}")
    return r


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", help="write the generated files here and keep them")
    a = ap.parse_args()
    cc = os.environ.get("CC", "cc")
    prefix = os.environ.get("RISCV_PREFIX", "riscv32-esp-elf-")
    for tool in [cc, prefix + "as", prefix + "objcopy"]:
        if not shutil.which(tool):
            sys.exit(f"riscvgen: {tool} not found (set CC / RISCV_PREFIX, or run ESP-IDF's export.sh)")

    work = a.keep or tempfile.mkdtemp(prefix="riscvgen.")
    os.makedirs(work, exist_ok=True)
    cs = cases()
    with open(os.path.join(work, "riscvgen.S"), "w") as f:
        f.write(".option norvc\n.option norelax\n.text\n")
        for asm, _ in cs:
            f.write(f"  {asm}\n")
    with open(os.path.join(work, "riscvgen.c"), "w") as f:
        f.write("#include <stdio.h>\n#include <stdint.h>\n")
        f.write("typedef uint32_t u32;\ntypedef int32_t s32;\ntypedef uint8_t u8;\n")
        f.write('#include "riscv/riscv_codegen.h"\n\n')
        f.write(f"static u32 buf[{len(cs)}];\n\nint main(void)\n{{\n  u8 *translation_ptr = (u8 *)buf;\n")
        for _, c in cs:
            f.write(f"  {c}\n")
        f.write("  fwrite(buf, 1, translation_ptr - (u8 *)buf, stdout);\n  return 0;\n}\n")

    exe = os.path.join(work, "riscvgen")
    run([cc, "-O1", "-Wall", "-I" + GPSP, "-o", exe, os.path.join(work, "riscvgen.c")])
    got = subprocess.run([exe], capture_output=True, check=True).stdout
    obj, ref = os.path.join(work, "riscvgen.o"), os.path.join(work, "riscvgen.bin")
    run([prefix + "as", "-march=rv32im_zifencei", "-mabi=ilp32", "-o", obj, os.path.join(work, "riscvgen.S")])
    run([prefix + "objcopy", "-O", "binary", "-j", ".text", obj, ref])
    want = open(ref, "rb").read()
    if not a.keep:
        shutil.rmtree(work)

    bad = 0
    for i, (asm, c) in enumerate(cs):
        w = struct.unpack_from("<I", want, 4 * i)[0] if 4 * i + 4 <= len(want) else None
        g = struct.unpack_from("<I", got, 4 * i)[0] if 4 * i + 4 <= len(got) else None
        if w != g:
            bad += 1
            if bad <= 20:
                print(f"MISMATCH {asm:32} as {w:#010x}  {c} {g:#010x}" if w is not None and g is not None
                      else f"MISMATCH {asm}: missing output")
    if bad or len(got) != len(want):
        sys.exit(f"riscvgen: {bad} of {len(cs)} encodings differ ({len(got)} vs {len(want)} bytes)")
    print(f"riscvgen: all {len(cs)} encodings match the assembler")


if __name__ == "__main__":
    main()
