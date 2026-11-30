/* gameplaySP
 *
 * Copyright (C) 2006 Exophase <exophase@gmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/* RV32IM instruction encoders for the RISC-V dynarec (riscv_emit.h).
 * Only the base integer ISA and the M extension are used (no compressed
 * instructions, no Zba/Zbb: the ESP32-P4 has neither). Every encoder writes
 * one 32-bit instruction at translation_ptr and advances it. */

#ifndef RISCV_CODEGEN_H
#define RISCV_CODEGEN_H

typedef enum
{
  rv_zero =  0, rv_ra   =  1, rv_sp   =  2, rv_gp   =  3,
  rv_tp   =  4, rv_t0   =  5, rv_t1   =  6, rv_t2   =  7,
  rv_s0   =  8, rv_s1   =  9, rv_a0   = 10, rv_a1   = 11,
  rv_a2   = 12, rv_a3   = 13, rv_a4   = 14, rv_a5   = 15,
  rv_a6   = 16, rv_a7   = 17, rv_s2   = 18, rv_s3   = 19,
  rv_s4   = 20, rv_s5   = 21, rv_s6   = 22, rv_s7   = 23,
  rv_s8   = 24, rv_s9   = 25, rv_s10  = 26, rv_s11  = 27,
  rv_t3   = 28, rv_t4   = 29, rv_t5   = 30, rv_t6   = 31
} rv_reg_number;

#define rv_op_lui      0x37
#define rv_op_auipc    0x17
#define rv_op_jal      0x6F
#define rv_op_jalr     0x67
#define rv_op_branch   0x63
#define rv_op_load     0x03
#define rv_op_store    0x23
#define rv_op_imm      0x13
#define rv_op_reg      0x33
#define rv_op_miscmem  0x0F
#define rv_op_system   0x73

#define rv_write32(value)                                                     \
  do {                                                                        \
    *((u32 *)translation_ptr) = (u32)(value);                                 \
    translation_ptr += 4;                                                     \
  } while (0)                                                                 \

#define rv_encode_r(f7, rs2, rs1, f3, rd, op)                                 \
  ((((u32)(f7)) << 25) | (((u32)(rs2) & 31) << 20) |                          \
   (((u32)(rs1) & 31) << 15) | (((u32)(f3)) << 12) |                          \
   (((u32)(rd) & 31) << 7) | (op))                                            \

#define rv_encode_i(imm, rs1, f3, rd, op)                                     \
  ((((u32)(imm) & 0xFFF) << 20) | (((u32)(rs1) & 31) << 15) |                 \
   (((u32)(f3)) << 12) | (((u32)(rd) & 31) << 7) | (op))                      \

#define rv_encode_s(imm, rs2, rs1, f3, op)                                    \
  (((((u32)(imm) >> 5) & 0x7F) << 25) | (((u32)(rs2) & 31) << 20) |           \
   (((u32)(rs1) & 31) << 15) | (((u32)(f3)) << 12) |                          \
   (((u32)(imm) & 0x1F) << 7) | (op))                                         \

/* B-type: imm is the byte offset (even, -4096..4094) */
#define rv_encode_b(imm, rs2, rs1, f3)                                        \
  (((((u32)(imm) >> 12) & 1) << 31) | ((((u32)(imm) >> 5) & 0x3F) << 25) |    \
   (((u32)(rs2) & 31) << 20) | (((u32)(rs1) & 31) << 15) |                    \
   (((u32)(f3)) << 12) | ((((u32)(imm) >> 1) & 0xF) << 8) |                   \
   ((((u32)(imm) >> 11) & 1) << 7) | rv_op_branch)                            \

/* J-type: imm is the byte offset (even, -1 MB..1 MB) */
#define rv_encode_j(imm, rd)                                                  \
  (((((u32)(imm) >> 20) & 1) << 31) | ((((u32)(imm) >> 1) & 0x3FF) << 21) |   \
   ((((u32)(imm) >> 11) & 1) << 20) | ((((u32)(imm) >> 12) & 0xFF) << 12) |   \
   (((u32)(rd) & 31) << 7) | rv_op_jal)                                       \

#define rv_encode_u(imm20, rd, op)                                            \
  ((((u32)(imm20) & 0xFFFFF) << 12) | (((u32)(rd) & 31) << 7) | (op))         \

/* Range checks */
#define rv_fits_imm12(v)    (((s32)(v) >= -2048) && ((s32)(v) <= 2047))
#define rv_fits_branch(off) (((s32)(off) >= -4096) && ((s32)(off) <= 4094))
#define rv_fits_jal(off)    (((s32)(off) >= -(1 << 20)) && ((s32)(off) < (1 << 20)))

/* Register-register */
#define rv_emit_add(rd, rs1, rs2)  rv_write32(rv_encode_r(0x00, rs2, rs1, 0, rd, rv_op_reg))
#define rv_emit_sub(rd, rs1, rs2)  rv_write32(rv_encode_r(0x20, rs2, rs1, 0, rd, rv_op_reg))
#define rv_emit_sll(rd, rs1, rs2)  rv_write32(rv_encode_r(0x00, rs2, rs1, 1, rd, rv_op_reg))
#define rv_emit_slt(rd, rs1, rs2)  rv_write32(rv_encode_r(0x00, rs2, rs1, 2, rd, rv_op_reg))
#define rv_emit_sltu(rd, rs1, rs2) rv_write32(rv_encode_r(0x00, rs2, rs1, 3, rd, rv_op_reg))
#define rv_emit_xor(rd, rs1, rs2)  rv_write32(rv_encode_r(0x00, rs2, rs1, 4, rd, rv_op_reg))
#define rv_emit_srl(rd, rs1, rs2)  rv_write32(rv_encode_r(0x00, rs2, rs1, 5, rd, rv_op_reg))
#define rv_emit_sra(rd, rs1, rs2)  rv_write32(rv_encode_r(0x20, rs2, rs1, 5, rd, rv_op_reg))
#define rv_emit_or(rd, rs1, rs2)   rv_write32(rv_encode_r(0x00, rs2, rs1, 6, rd, rv_op_reg))
#define rv_emit_and(rd, rs1, rs2)  rv_write32(rv_encode_r(0x00, rs2, rs1, 7, rd, rv_op_reg))
/* M extension */
#define rv_emit_mul(rd, rs1, rs2)    rv_write32(rv_encode_r(0x01, rs2, rs1, 0, rd, rv_op_reg))
#define rv_emit_mulh(rd, rs1, rs2)   rv_write32(rv_encode_r(0x01, rs2, rs1, 1, rd, rv_op_reg))
#define rv_emit_mulhsu(rd, rs1, rs2) rv_write32(rv_encode_r(0x01, rs2, rs1, 2, rd, rv_op_reg))
#define rv_emit_mulhu(rd, rs1, rs2)  rv_write32(rv_encode_r(0x01, rs2, rs1, 3, rd, rv_op_reg))
#define rv_emit_div(rd, rs1, rs2)    rv_write32(rv_encode_r(0x01, rs2, rs1, 4, rd, rv_op_reg))
#define rv_emit_divu(rd, rs1, rs2)   rv_write32(rv_encode_r(0x01, rs2, rs1, 5, rd, rv_op_reg))
#define rv_emit_rem(rd, rs1, rs2)    rv_write32(rv_encode_r(0x01, rs2, rs1, 6, rd, rv_op_reg))
#define rv_emit_remu(rd, rs1, rs2)   rv_write32(rv_encode_r(0x01, rs2, rs1, 7, rd, rv_op_reg))

/* Register-immediate (imm: signed 12 bits; shifts 0..31) */
#define rv_emit_addi(rd, rs1, imm)  rv_write32(rv_encode_i(imm, rs1, 0, rd, rv_op_imm))
#define rv_emit_slti(rd, rs1, imm)  rv_write32(rv_encode_i(imm, rs1, 2, rd, rv_op_imm))
#define rv_emit_sltiu(rd, rs1, imm) rv_write32(rv_encode_i(imm, rs1, 3, rd, rv_op_imm))
#define rv_emit_xori(rd, rs1, imm)  rv_write32(rv_encode_i(imm, rs1, 4, rd, rv_op_imm))
#define rv_emit_ori(rd, rs1, imm)   rv_write32(rv_encode_i(imm, rs1, 6, rd, rv_op_imm))
#define rv_emit_andi(rd, rs1, imm)  rv_write32(rv_encode_i(imm, rs1, 7, rd, rv_op_imm))
#define rv_emit_slli(rd, rs1, sh)   rv_write32(rv_encode_i(((sh) & 31), rs1, 1, rd, rv_op_imm))
#define rv_emit_srli(rd, rs1, sh)   rv_write32(rv_encode_i(((sh) & 31), rs1, 5, rd, rv_op_imm))
#define rv_emit_srai(rd, rs1, sh)   rv_write32(rv_encode_i((0x400 | ((sh) & 31)), rs1, 5, rd, rv_op_imm))

/* Loads and stores (offset: signed 12 bits) */
#define rv_emit_lb(rd, rs1, off)   rv_write32(rv_encode_i(off, rs1, 0, rd, rv_op_load))
#define rv_emit_lh(rd, rs1, off)   rv_write32(rv_encode_i(off, rs1, 1, rd, rv_op_load))
#define rv_emit_lw(rd, rs1, off)   rv_write32(rv_encode_i(off, rs1, 2, rd, rv_op_load))
#define rv_emit_lbu(rd, rs1, off)  rv_write32(rv_encode_i(off, rs1, 4, rd, rv_op_load))
#define rv_emit_lhu(rd, rs1, off)  rv_write32(rv_encode_i(off, rs1, 5, rd, rv_op_load))
#define rv_emit_sb(rs2, rs1, off)  rv_write32(rv_encode_s(off, rs2, rs1, 0, rv_op_store))
#define rv_emit_sh(rs2, rs1, off)  rv_write32(rv_encode_s(off, rs2, rs1, 1, rv_op_store))
#define rv_emit_sw(rs2, rs1, off)  rv_write32(rv_encode_s(off, rs2, rs1, 2, rv_op_store))

/* Upper immediates (imm20: the upper 20 bits) */
#define rv_emit_lui(rd, imm20)     rv_write32(rv_encode_u(imm20, rd, rv_op_lui))
#define rv_emit_auipc(rd, imm20)   rv_write32(rv_encode_u(imm20, rd, rv_op_auipc))

/* Control transfer (offsets in bytes, relative to the instruction) */
#define rv_emit_jal(rd, off)       rv_write32(rv_encode_j(off, rd))
#define rv_emit_jalr(rd, rs1, off) rv_write32(rv_encode_i(off, rs1, 0, rd, rv_op_jalr))
#define rv_emit_beq(rs1, rs2, off)  rv_write32(rv_encode_b(off, rs2, rs1, 0))
#define rv_emit_bne(rs1, rs2, off)  rv_write32(rv_encode_b(off, rs2, rs1, 1))
#define rv_emit_blt(rs1, rs2, off)  rv_write32(rv_encode_b(off, rs2, rs1, 4))
#define rv_emit_bge(rs1, rs2, off)  rv_write32(rv_encode_b(off, rs2, rs1, 5))
#define rv_emit_bltu(rs1, rs2, off) rv_write32(rv_encode_b(off, rs2, rs1, 6))
#define rv_emit_bgeu(rs1, rs2, off) rv_write32(rv_encode_b(off, rs2, rs1, 7))

/* Branch funct3 values (for patching / inverting) */
#define rv_br_eq   0
#define rv_br_ne   1
#define rv_br_lt   4
#define rv_br_ge   5
#define rv_br_ltu  6
#define rv_br_geu  7

#define rv_emit_branch(f3, rs1, rs2, off) rv_write32(rv_encode_b(off, rs2, rs1, f3))

/* Pseudo instructions */
#define rv_emit_nop()          rv_emit_addi(rv_zero, rv_zero, 0)
#define rv_emit_mv(rd, rs)     rv_emit_addi(rd, rs, 0)
#define rv_emit_not(rd, rs)    rv_emit_xori(rd, rs, -1)
#define rv_emit_neg(rd, rs)    rv_emit_sub(rd, rv_zero, rs)
#define rv_emit_seqz(rd, rs)   rv_emit_sltiu(rd, rs, 1)
#define rv_emit_snez(rd, rs)   rv_emit_sltu(rd, rv_zero, rs)
#define rv_emit_ret()          rv_emit_jalr(rv_zero, rv_ra, 0)
#define rv_emit_jr(rs)         rv_emit_jalr(rv_zero, rs, 0)
#define rv_emit_fence_i()      rv_write32(0x0000100F)
#define rv_emit_ebreak()       rv_write32(0x00100073)

#endif
