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

/* RV32IM dynarec backend, a port of mips/mips_emit.h.
 *
 * Like MIPS, RISC-V has no condition flags, so the ARM flags live in four
 * host registers as 0/1 values and every guest register has a host register
 * of its own. Differences from the MIPS backend:
 *  - no delay slots: what MIPS puts in a delay slot is emitted first;
 *  - 12-bit (sign-extended) immediates, so andi/ori/xori with MIPS's 16-bit
 *    zero-extended immediates fall back to a temporary more often;
 *  - conditional branches reach +-4 KB and jal +-1 MB: every patchable
 *    branch reserves two instructions (see rv_patch_*);
 *  - no movz/movn/ext/ins/rotr (the ESP32-P4 has no Zbb): short sequences;
 *  - memory accesses go through per-access-type dispatchers emitted by
 *    init_emitter() at the start of the ROM translation cache, which pick the
 *    region handler through a table (no call-site patching).
 *
 * Register map (gp and tp are never touched: the platform's C code and
 * interrupt handlers may rely on them):
 *   s0 reg base (&reg[0])  s1 cycles        s2 block PC
 *   s3..s6 N, Z, C, V      t0 temp           t1 "rv" (results, temp)
 *   a0..a2 arguments       ra link
 *   guest r0-r4: a3-a7   r5-r9: s7-s11   r10 t3  r11 t4  r12 t2
 *   r13 t5  r14 t6
 * s0-s11 survive C calls; the guest registers in a/t registers do not, so
 * every C call from generated code or a stub saves all 15 guest registers to
 * reg[] first (C may also change them: mode switches bank r8-r14).
 */

#ifndef RISCV_EMIT_H
#define RISCV_EMIT_H

#include "riscv/riscv_codegen.h"

/* Memory access types: each has a dispatcher emitted by init_emitter */
typedef enum {
  RV_LD_U8, RV_LD_S8, RV_LD_U16, RV_LD_S16, RV_LD_U32, RV_LD_A32,
  RV_ST_U8, RV_ST_U16, RV_ST_U32, RV_ST_A32, RV_MEMOP_COUNT
} rv_memop;

extern u32 rv_memop_entry[RV_MEMOP_COUNT];   /* dispatcher addresses */
extern u32 rv_memop_table[RV_MEMOP_COUNT][16]; /* region handlers */

#define execute_load_u8          rv_memop_entry[RV_LD_U8]
#define execute_load_s8          rv_memop_entry[RV_LD_S8]
#define execute_load_u16         rv_memop_entry[RV_LD_U16]
#define execute_load_s16         rv_memop_entry[RV_LD_S16]
#define execute_load_u32         rv_memop_entry[RV_LD_U32]
#define execute_aligned_load32   rv_memop_entry[RV_LD_A32]
#define execute_store_u8         rv_memop_entry[RV_ST_U8]
#define execute_store_u16        rv_memop_entry[RV_ST_U16]
#define execute_store_u32        rv_memop_entry[RV_ST_U32]
#define execute_aligned_store32  rv_memop_entry[RV_ST_A32]

/* riscv_stub.S. Jumped to, not called, unless noted */
void rv_update_gba(u32 pc);           /* called: returns unless PC changed */
void rv_indirect_branch_arm(u32 address);
void rv_indirect_branch_thumb(u32 address);
void rv_indirect_branch_dual(u32 address);
void execute_vram_arm(u32 address);
void execute_vram_thumb(u32 address);
void rv_cheat_hook(void);             /* called */
u32 execute_read_cpsr(void);          /* called, result in t1 */
u32 execute_read_spsr(void);          /* called, result in t1 */
void execute_swi(u32 pc);             /* called */
u32 execute_spsr_restore(u32 address);/* called, result in a0 */
void execute_store_cpsr(u32 new_cpsr, u32 store_mask); /* called + masks */
void execute_store_spsr(u32 new_spsr, u32 store_mask); /* called */
void rv_smc_write(void);              /* jumped to, a2 = PC */
void rv_write_io_epilogue(void);      /* jumped to, a0 = alerts */
u32 execute_arm_translate_internal(u32 cycles, void *regptr);

/* The VRAM interpreter bridge (see mips_emit.h) */
#define HAVE_VRAM_INTERPRETER
#define generate_vram_interpreter(type)                                       \
  generate_block_prologue();                                                  \
  generate_load_pc(reg_a0, pc);                                               \
  rv_emit_jump_abs((u32)execute_vram_##type)                                  \

#define reg_base    rv_s0
#define reg_cycles  rv_s1
#define reg_a0      rv_a0
#define reg_a1      rv_a1
#define reg_a2      rv_a2
#define reg_rv      rv_t1
#define reg_pc      rv_s2
#define reg_temp    rv_t0
#define reg_zero    rv_zero

#define reg_n_cache rv_s3
#define reg_z_cache rv_s4
#define reg_c_cache rv_s5
#define reg_v_cache rv_s6

#define reg_r0      rv_a3
#define reg_r1      rv_a4
#define reg_r2      rv_a5
#define reg_r3      rv_a6
#define reg_r4      rv_a7
#define reg_r5      rv_s7
#define reg_r6      rv_s8
#define reg_r7      rv_s9
#define reg_r8      rv_s10
#define reg_r9      rv_s11
#define reg_r10     rv_t3
#define reg_r11     rv_t4
#define reg_r12     rv_t2
#define reg_r13     rv_t5
#define reg_r14     rv_t6

/* Writing to r15 goes straight to a0, to be chained with other ops */
static const u8 arm_to_rv_reg[] =
{
  reg_r0, reg_r1, reg_r2, reg_r3, reg_r4, reg_r5, reg_r6, reg_r7,
  reg_r8, reg_r9, reg_r10, reg_r11, reg_r12, reg_r13, reg_r14,
  reg_a0, reg_a1, reg_a2
};

#define arm_reg_a0   15
#define arm_reg_a1   16
#define arm_reg_a2   17

/* Register save slots in reg[] (cpu.h) */
#define ReOff_RegPC    (REG_PC    * 4)
#define ReOff_CPSR     (REG_CPSR  * 4)
#define ReOff_SaveR1   (REG_SAVE  * 4)
#define ReOff_SaveR2   (REG_SAVE2 * 4)
#define ReOff_SaveR3   (REG_SAVE3 * 4)
#define ReOff_SaveR4   (REG_SAVE4 * 4)
#define ReOff_OamUpd   (OAM_UPDATED*4)

/* ---- immediates, calls and jumps ---- */

#define rv_hi20(v)  ((((u32)(v)) + 0x800) >> 12)
#define rv_lo12(v)  ((s32)((u32)(v) - (rv_hi20(v) << 12)))

#define generate_load_imm(ireg, imm)                                          \
{                                                                             \
  s32 _imm = (s32)(imm);                                                      \
  if (rv_fits_imm12(_imm)) {                                                  \
    rv_emit_addi(ireg, reg_zero, _imm);                                       \
  } else {                                                                    \
    rv_emit_lui(ireg, rv_hi20(_imm));                                         \
    if (rv_lo12(_imm))                                                        \
      rv_emit_addi(ireg, ireg, rv_lo12(_imm));                                \
  }                                                                           \
}                                                                             \

/* call (link in ra): jal when in range, else lui ra + jalr ra */
#define rv_emit_call_abs(addr)                                                \
{                                                                             \
  s32 _off = (s32)((u32)(addr) - (u32)translation_ptr);                       \
  if (rv_fits_jal(_off)) {                                                    \
    rv_emit_jal(rv_ra, _off);                                                 \
  } else {                                                                    \
    rv_emit_lui(rv_ra, rv_hi20(addr));                                        \
    rv_emit_jalr(rv_ra, rv_ra, rv_lo12(addr));                                \
  }                                                                           \
}                                                                             \

/* jump (no link): jal x0 when in range, else lui t0 + jalr x0 */
#define rv_emit_jump_abs(addr)                                                \
{                                                                             \
  s32 _off = (s32)((u32)(addr) - (u32)translation_ptr);                       \
  if (rv_fits_jal(_off)) {                                                    \
    rv_emit_jal(rv_zero, _off);                                               \
  } else {                                                                    \
    rv_emit_lui(reg_temp, rv_hi20(addr));                                     \
    rv_emit_jalr(rv_zero, reg_temp, rv_lo12(addr));                           \
  }                                                                           \
}                                                                             \

/* Patchable conditional branch: two slots, [branch f3 rs1 rs2, nop]. The
   patch either keeps one branch (in range) or turns it into an inverted
   branch over a jal. Only patched once. */
#define rv_emit_cond_filler(f3, rs1, rs2, writeback_location)                 \
  (writeback_location) = translation_ptr;                                     \
  rv_emit_branch(f3, rs1, rs2, 0);                                            \
  rv_emit_nop()                                                               \

static inline void rv_patch_cond(u8 *dest, u8 *target)
{
  u32 insn = *(u32 *)dest;
  u32 f3 = (insn >> 12) & 7, rs1 = (insn >> 15) & 31, rs2 = (insn >> 20) & 31;
  s32 off = (s32)(target - dest);
  if (rv_fits_branch(off)) {
    *(u32 *)dest = rv_encode_b(off, rs2, rs1, f3);
    *(u32 *)(dest + 4) = rv_encode_i(0, rv_zero, 0, rv_zero, rv_op_imm);
  } else {
    *(u32 *)dest = rv_encode_b(8, rs2, rs1, f3 ^ 1);
    *(u32 *)(dest + 4) = rv_encode_j(off - 4, rv_zero);
  }
}

/* Patchable jump: two slots, patched to jal (in range) or auipc + jalr */
#define rv_emit_jump_filler(writeback_location)                               \
  (writeback_location) = translation_ptr;                                     \
  rv_emit_ebreak();                                                           \
  rv_emit_ebreak()                                                            \

static inline void rv_patch_jump(u8 *dest, u8 *target)
{
  s32 off = (s32)(target - dest);
  if (rv_fits_jal(off)) {
    *(u32 *)dest = rv_encode_j(off, rv_zero);
  } else {
    *(u32 *)dest = rv_encode_u(rv_hi20(off), rv_t0, rv_op_auipc);
    *(u32 *)(dest + 4) = rv_encode_i(rv_lo12(off), rv_t0, 0, rv_zero, rv_op_jalr);
  }
}

/* Local forward branch, patched once the target is known (short range) */
#define rv_emit_fwd_branch(f3, rs1, rs2, writeback_location)                  \
  (writeback_location) = translation_ptr;                                     \
  rv_emit_branch(f3, rs1, rs2, 0)                                             \

static inline void rv_patch_fwd(u8 *dest, u8 *target)
{
  u32 insn = *(u32 *)dest;
  u32 f3 = (insn >> 12) & 7, rs1 = (insn >> 15) & 31, rs2 = (insn >> 20) & 31;
  *(u32 *)dest = rv_encode_b((s32)(target - dest), rs2, rs1, f3);
}

#define generate_load_reg(ireg, reg_index)                                    \
  rv_emit_mv(ireg, arm_to_rv_reg[reg_index])                                  \

#define generate_load_pc(ireg, new_pc)                                        \
{                                                                             \
  s32 pc_delta = (s32)((new_pc) - (stored_pc));                               \
  if (rv_fits_imm12(pc_delta)) {                                              \
    rv_emit_addi(ireg, reg_pc, pc_delta);                                     \
  } else {                                                                    \
    generate_load_imm(ireg, (new_pc));                                        \
  }                                                                           \
}                                                                             \

#define generate_store_reg(ireg, reg_index)                                   \
  rv_emit_mv(arm_to_rv_reg[reg_index], ireg)                                  \

/* dest = src OP imm, with addi/andi/ori/xori when the 32-bit immediate is a
   sign-extended 12-bit value */
#define generate_alu_imm(imm_type, reg_type, ireg_dest, ireg_src, imm)        \
{                                                                             \
  s32 _ai = (s32)(imm);                                                       \
  if (rv_fits_imm12(_ai)) {                                                   \
    rv_emit_##imm_type(ireg_dest, ireg_src, _ai);                             \
  } else {                                                                    \
    generate_load_imm(reg_temp, _ai);                                         \
    rv_emit_##reg_type(ireg_dest, ireg_src, reg_temp);                        \
  }                                                                           \
}                                                                             \

#define generate_alu_immu(imm_type, reg_type, ireg_dest, ireg_src, imm)       \
  generate_alu_imm(imm_type, reg_type, ireg_dest, ireg_src, imm)              \

#define generate_mov(ireg_dest, ireg_src)                                     \
  rv_emit_mv(ireg_dest, ireg_src)                                             \

#define generate_function_call(function_location)                             \
  rv_emit_call_abs((u32)(function_location))                                  \

/* (no delay slots: the instruction before is already in place) */
#define generate_function_call_swap_delay(function_location)                  \
  generate_function_call(function_location)                                   \

#define generate_raw_u32(value)                                               \
  rv_write32(value)                                                           \

#define generate_cycle_update()                                               \
  if(cycle_count != 0)                                                        \
  {                                                                           \
    generate_alu_imm(addi, sub, reg_cycles, reg_cycles, -(s32)cycle_count);   \
    cycle_count = 0;                                                          \
  }                                                                           \

/* (MIPS forces the update into a delay slot; nothing to force here) */
#define generate_cycle_update_force()                                         \
  generate_cycle_update()                                                     \

#define generate_branch_patch_conditional(dest, offset)                       \
  rv_patch_cond((u8 *)(dest), (u8 *)(offset))                                 \

#define generate_branch_patch_unconditional(dest, offset)                     \
  rv_patch_jump((u8 *)(dest), (u8 *)(offset))                                 \

/* A direct branch: if the cycles ran out, rv_update_gba (a0 = the target PC)
   processes events and returns unless the PC changed. */
#define generate_branch_no_cycle_update(writeback_location, new_pc)           \
  if(pc == idle_loop_target_pc)                                               \
  {                                                                           \
    generate_load_pc(reg_a0, new_pc);                                         \
    rv_emit_mv(reg_cycles, reg_zero);                                         \
    generate_function_call(rv_update_gba);                                    \
    rv_emit_jump_filler(writeback_location);                                  \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    u8 *_skip;                                                                \
    rv_emit_fwd_branch(rv_br_ge, reg_cycles, reg_zero, _skip);                \
    generate_load_pc(reg_a0, new_pc);                                         \
    generate_function_call(rv_update_gba);                                    \
    rv_patch_fwd(_skip, translation_ptr);                                     \
    rv_emit_jump_filler(writeback_location);                                  \
  }                                                                           \

#define generate_branch_cycle_update(writeback_location, new_pc)              \
  generate_cycle_update();                                                    \
  generate_branch_no_cycle_update(writeback_location, new_pc)                 \

/* a0 holds the destination */
#define generate_indirect_branch_cycle_update(type)                           \
  generate_cycle_update_force();                                              \
  rv_emit_jump_abs((u32)rv_indirect_branch_##type)                            \

#define generate_indirect_branch_no_cycle_update(type)                        \
  rv_emit_jump_abs((u32)rv_indirect_branch_##type)                            \

/* No trampolines: the entry point is the block start, which loads the
   block's PC. */
#define block_prologue_size   0

#define generate_block_prologue()                                             \
  generate_load_imm(reg_pc, stored_pc)                                        \

#define check_generate_n_flag (flag_status & 0x08)
#define check_generate_z_flag (flag_status & 0x04)
#define check_generate_c_flag (flag_status & 0x02)
#define check_generate_v_flag (flag_status & 0x01)

#define generate_load_reg_pc(ireg, reg_index, pc_offset)                      \
  if(reg_index == REG_PC)                                                     \
  {                                                                           \
    generate_load_pc(ireg, (pc + pc_offset));                                 \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_load_reg(ireg, reg_index);                                       \
  }                                                                           \

#define check_load_reg_pc(arm_reg, reg_index, pc_offset)                      \
  if(reg_index == REG_PC)                                                     \
  {                                                                           \
    reg_index = arm_reg;                                                      \
    generate_load_pc(arm_to_rv_reg[arm_reg], (pc + pc_offset));               \
  }                                                                           \

#define check_store_reg_pc_no_flags(reg_index)                                \
  if(reg_index == REG_PC)                                                     \
  {                                                                           \
    generate_indirect_branch_arm();                                           \
  }                                                                           \

#define check_store_reg_pc_flags(reg_index)                                   \
  if(reg_index == REG_PC)                                                     \
  {                                                                           \
    generate_function_call(execute_spsr_restore);                             \
    generate_indirect_branch_dual();                                          \
  }                                                                           \

/* ---- bit helpers (no Zbb) ---- */

/* Inserts the LSB bits of rsrc at pos; assumes the destination bits are
   clear */
#define insert_bits(rdest, rsrc, rtemp, pos, size)                            \
  rv_emit_slli(rtemp, rsrc, 32 - (size));                                     \
  rv_emit_srli(rtemp, rtemp, 32 - (size) - (pos));                            \
  rv_emit_or(rdest, rdest, rtemp)                                             \

/* Doubles a byte into a halfword */
#define double_byte(reg, rtmp)                                                \
  rv_emit_andi(reg, reg, 0xFF);                                               \
  rv_emit_slli(rtmp, reg, 8);                                                 \
  rv_emit_or(reg, reg, rtmp)                                                  \

/* Clears numbits at LSB position (to align an address) */
#define emit_align_reg(reg, numbits)                                          \
  rv_emit_andi(reg, reg, -(1 << (numbits)))                                   \

/* Extracts a bitfield (pos, size) */
#define extract_bits(rt, rs, pos, size)                                       \
  if ((pos) + (size) == 32) {                                                 \
    rv_emit_srli(rt, rs, (pos));                                              \
  } else if ((pos) == 0 && (size) <= 11) {                                    \
    rv_emit_andi(rt, rs, (1 << (size)) - 1);                                  \
  } else {                                                                    \
    rv_emit_slli(rt, rs, 32 - ((pos) + (size)));                              \
    rv_emit_srli(rt, rt, 32 - (size));                                        \
  }                                                                           \

#define extend_byte_signed(rd, rs)                                            \
  rv_emit_slli(rd, rs, 24);                                                   \
  rv_emit_srai(rd, rd, 24)                                                    \

/* Rotates right by a constant (uses rtemp; amount 1..31) */
#define rotate_right(rdest, rsrc, rtemp, amount)                              \
  rv_emit_slli(rtemp, rsrc, 32 - (amount));                                   \
  rv_emit_srli(rdest, rsrc, (amount));                                        \
  rv_emit_or(rdest, rdest, rtemp)                                             \

/* Rotates right by a register (low 5 bits; uses rtemp) */
#define rotate_right_var(rdest, rsrc, rtemp, ramount)                         \
  rv_emit_neg(rtemp, ramount);                                                \
  rv_emit_sll(rtemp, rsrc, rtemp);                                            \
  rv_emit_srl(rdest, rsrc, ramount);                                          \
  rv_emit_or(rdest, rdest, rtemp)                                             \

/* rd = (rcond == 0) ? rs : rd  (MIPS movz) */
#define rv_movz(rd, rs, rcond)                                                \
  rv_emit_bne(rcond, reg_zero, 8);                                            \
  rv_emit_mv(rd, rs)                                                          \

/* rd = (rcond != 0) ? rs : rd  (MIPS movn) */
#define rv_movn(rd, rs, rcond)                                                \
  rv_emit_beq(rcond, reg_zero, 8);                                            \
  rv_emit_mv(rd, rs)                                                          \

/* ---- shifts ---- */

#define generate_shift_imm_lsl_no_flags(arm_reg, _rm, _shift)                 \
  check_load_reg_pc(arm_reg, _rm, 8);                                         \
  if(_shift != 0)                                                             \
  {                                                                           \
    rv_emit_slli(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], _shift);         \
    _rm = arm_reg;                                                            \
  }                                                                           \

#define generate_shift_imm_lsr_no_flags(arm_reg, _rm, _shift)                 \
  if(_shift != 0)                                                             \
  {                                                                           \
    check_load_reg_pc(arm_reg, _rm, 8);                                       \
    rv_emit_srli(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], _shift);         \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    rv_emit_mv(arm_to_rv_reg[arm_reg], reg_zero);                             \
  }                                                                           \
  _rm = arm_reg                                                               \

#define generate_shift_imm_asr_no_flags(arm_reg, _rm, _shift)                 \
  check_load_reg_pc(arm_reg, _rm, 8);                                         \
  if(_shift != 0)                                                             \
  {                                                                           \
    rv_emit_srai(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], _shift);         \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    rv_emit_srai(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], 31);             \
  }                                                                           \
  _rm = arm_reg                                                               \

#define generate_shift_imm_ror_no_flags(arm_reg, _rm, _shift)                 \
  check_load_reg_pc(arm_reg, _rm, 8);                                         \
  if(_shift != 0)                                                             \
  {                                                                           \
    rotate_right(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm],                  \
                 reg_temp, _shift);                                           \
  }                                                                           \
  else                                                                        \
  { /* Special case: RRX (no carry update) */                                 \
    rv_emit_slli(reg_temp, reg_c_cache, 31);                                  \
    rv_emit_srli(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], 1);              \
    rv_emit_or(arm_to_rv_reg[arm_reg], arm_to_rv_reg[arm_reg], reg_temp);     \
  }                                                                           \
  _rm = arm_reg                                                               \

#define generate_shift_imm_lsl_flags(arm_reg, _rm, _shift)                    \
  check_load_reg_pc(arm_reg, _rm, 8);                                         \
  if(_shift != 0)                                                             \
  {                                                                           \
    extract_bits(reg_c_cache, arm_to_rv_reg[_rm], (32 - _shift), 1);          \
    rv_emit_slli(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], _shift);         \
    _rm = arm_reg;                                                            \
  }                                                                           \

#define generate_shift_imm_lsr_flags(arm_reg, _rm, _shift)                    \
  check_load_reg_pc(arm_reg, _rm, 8);                                         \
  if(_shift != 0)                                                             \
  {                                                                           \
    extract_bits(reg_c_cache, arm_to_rv_reg[_rm], (_shift - 1), 1);           \
    rv_emit_srli(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], _shift);         \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    rv_emit_srli(reg_c_cache, arm_to_rv_reg[_rm], 31);                        \
    rv_emit_mv(arm_to_rv_reg[arm_reg], reg_zero);                             \
  }                                                                           \
  _rm = arm_reg                                                               \

#define generate_shift_imm_asr_flags(arm_reg, _rm, _shift)                    \
  check_load_reg_pc(arm_reg, _rm, 8);                                         \
  if(_shift != 0)                                                             \
  {                                                                           \
    extract_bits(reg_c_cache, arm_to_rv_reg[_rm], (_shift - 1), 1);           \
    rv_emit_srai(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], _shift);         \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    rv_emit_srai(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], 31);             \
    rv_emit_andi(reg_c_cache, arm_to_rv_reg[arm_reg], 1);                     \
  }                                                                           \
  _rm = arm_reg                                                               \

#define generate_shift_imm_ror_flags(arm_reg, _rm, _shift)                    \
  check_load_reg_pc(arm_reg, _rm, 8);                                         \
  if(_shift != 0)                                                             \
  {                                                                           \
    extract_bits(reg_c_cache, arm_to_rv_reg[_rm], (_shift - 1), 1);           \
    rotate_right(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm],                  \
                 reg_temp, _shift);                                           \
  }                                                                           \
  else                                                                        \
  { /* Special case: RRX (carry update) */                                    \
    rv_emit_slli(reg_temp, reg_c_cache, 31);                                  \
    rv_emit_andi(reg_c_cache, arm_to_rv_reg[_rm], 1);                         \
    rv_emit_srli(arm_to_rv_reg[arm_reg], arm_to_rv_reg[_rm], 1);              \
    rv_emit_or(arm_to_rv_reg[arm_reg], arm_to_rv_reg[arm_reg], reg_temp);     \
  }                                                                           \
  _rm = arm_reg                                                               \

/* By register: a0 = rm shifted by rs (amounts of 32 and more as on MIPS) */
#define generate_shift_reg_lsl_no_flags(_rm, _rs)                             \
  rv_emit_sltiu(reg_temp, arm_to_rv_reg[_rs], 32);                            \
  rv_emit_sll(reg_a0, arm_to_rv_reg[_rm], arm_to_rv_reg[_rs]);                \
  rv_emit_neg(reg_temp, reg_temp);                                            \
  rv_emit_and(reg_a0, reg_a0, reg_temp)                                       \

#define generate_shift_reg_lsr_no_flags(_rm, _rs)                             \
  rv_emit_sltiu(reg_temp, arm_to_rv_reg[_rs], 32);                            \
  rv_emit_srl(reg_a0, arm_to_rv_reg[_rm], arm_to_rv_reg[_rs]);                \
  rv_emit_neg(reg_temp, reg_temp);                                            \
  rv_emit_and(reg_a0, reg_a0, reg_temp)                                       \

#define generate_shift_reg_asr_no_flags(_rm, _rs)                             \
  rv_emit_sltiu(reg_temp, arm_to_rv_reg[_rs], 32);                            \
  rv_emit_sra(reg_a0, arm_to_rv_reg[_rm], arm_to_rv_reg[_rs]);                \
  rv_emit_bne(reg_temp, reg_zero, 8);                                         \
  rv_emit_srai(reg_a0, reg_a0, 31)                                            \

#define generate_shift_reg_ror_no_flags(_rm, _rs)                             \
  rotate_right_var(reg_a0, arm_to_rv_reg[_rm],                                \
                   reg_temp, arm_to_rv_reg[_rs])                              \

#define generate_shift_reg_lsl_flags(_rm, _rs)                                \
{                                                                             \
  u32 shift_reg = _rs;                                                        \
  u8 *_skip;                                                                  \
  check_load_reg_pc(arm_reg_a1, shift_reg, 8);                                \
  generate_load_reg_pc(reg_a0, _rm, 12);                                      \
  /* Only load the result on zero, no shift */                                \
  rv_emit_fwd_branch(rv_br_eq, arm_to_rv_reg[shift_reg], reg_zero, _skip);    \
  rv_emit_addi(reg_temp, arm_to_rv_reg[shift_reg], -1);                       \
  rv_emit_sll(reg_a0, reg_a0, reg_temp);                                      \
  rv_emit_srli(reg_c_cache, reg_a0, 31);                                      \
  rv_emit_sltiu(reg_temp, arm_to_rv_reg[shift_reg], 33);                      \
  rv_emit_slli(reg_a0, reg_a0, 1);                                            \
  /* Result and flag to be zero if shift is 33+ */                            \
  rv_emit_neg(reg_temp, reg_temp);                                            \
  rv_emit_and(reg_c_cache, reg_c_cache, reg_temp);                            \
  rv_emit_and(reg_a0, reg_a0, reg_temp);                                      \
  rv_patch_fwd(_skip, translation_ptr);                                       \
}                                                                             \

#define generate_shift_reg_lsr_flags(_rm, _rs)                                \
{                                                                             \
  u32 shift_reg = _rs;                                                        \
  u8 *_skip;                                                                  \
  check_load_reg_pc(arm_reg_a1, shift_reg, 8);                                \
  generate_load_reg_pc(reg_a0, _rm, 12);                                      \
  /* Only load the result on zero, no shift */                                \
  rv_emit_fwd_branch(rv_br_eq, arm_to_rv_reg[shift_reg], reg_zero, _skip);    \
  rv_emit_addi(reg_temp, arm_to_rv_reg[shift_reg], -1);                       \
  rv_emit_srl(reg_a0, reg_a0, reg_temp);                                      \
  rv_emit_andi(reg_c_cache, reg_a0, 1);                                       \
  rv_emit_sltiu(reg_temp, arm_to_rv_reg[shift_reg], 33);                      \
  rv_emit_srli(reg_a0, reg_a0, 1);                                            \
  /* Result and flag to be zero if shift is 33+ */                            \
  rv_emit_neg(reg_temp, reg_temp);                                            \
  rv_emit_and(reg_c_cache, reg_c_cache, reg_temp);                            \
  rv_emit_and(reg_a0, reg_a0, reg_temp);                                      \
  rv_patch_fwd(_skip, translation_ptr);                                       \
}                                                                             \

#define generate_shift_reg_asr_flags(_rm, _rs)                                \
{                                                                             \
  u8 *_skip;                                                                  \
  generate_load_reg_pc(reg_a1, _rs, 8);                                       \
  generate_load_reg_pc(reg_a0, _rm, 12);                                      \
  /* Only load the result on zero, no shift */                                \
  rv_emit_fwd_branch(rv_br_eq, reg_a1, reg_zero, _skip);                      \
  /* Cap shift at 32, since it's equivalent */                                \
  rv_emit_addi(reg_temp, reg_zero, 32);                                       \
  rv_emit_srli(reg_rv, reg_a1, 5);                                            \
  rv_movn(reg_a1, reg_temp, reg_rv);                                          \
  rv_emit_addi(reg_temp, reg_a1, -1);                                         \
  rv_emit_sra(reg_a0, reg_a0, reg_temp);                                      \
  rv_emit_andi(reg_c_cache, reg_a0, 1);                                       \
  rv_emit_srai(reg_a0, reg_a0, 1);                                            \
  rv_patch_fwd(_skip, translation_ptr);                                       \
}                                                                             \

#define generate_shift_reg_ror_flags(_rm, _rs)                                \
{                                                                             \
  u8 *_skip;                                                                  \
  rv_emit_fwd_branch(rv_br_eq, arm_to_rv_reg[_rs], reg_zero, _skip);          \
  rv_emit_addi(reg_temp, arm_to_rv_reg[_rs], -1);                             \
  rv_emit_srl(reg_temp, arm_to_rv_reg[_rm], reg_temp);                        \
  rv_emit_andi(reg_c_cache, reg_temp, 1);                                     \
  rv_patch_fwd(_skip, translation_ptr);                                       \
  rotate_right_var(reg_a0, arm_to_rv_reg[_rm],                                \
                   reg_temp, arm_to_rv_reg[_rs]);                             \
}                                                                             \

#define generate_shift_imm(arm_reg, name, flags_op)                           \
  u32 shift = (opcode >> 7) & 0x1F;                                           \
  generate_shift_imm_##name##_##flags_op(arm_reg, rm, shift)                  \

#define generate_shift_reg(arm_reg, name, flags_op)                           \
  u32 rs = ((opcode >> 8) & 0x0F);                                            \
  generate_shift_reg_##name##_##flags_op(rm, rs);                             \
  rm = arm_reg                                                                \

#define generate_load_rm_sh(rm, flags_op)                                     \
{                                                                             \
  switch((opcode >> 4) & 0x07)                                                \
  {                                                                           \
    case 0x0: { generate_shift_imm(arm_reg_a0, lsl, flags_op); break; }       \
    case 0x1: { generate_shift_reg(arm_reg_a0, lsl, flags_op); break; }       \
    case 0x2: { generate_shift_imm(arm_reg_a0, lsr, flags_op); break; }       \
    case 0x3: { generate_shift_reg(arm_reg_a0, lsr, flags_op); break; }       \
    case 0x4: { generate_shift_imm(arm_reg_a0, asr, flags_op); break; }       \
    case 0x5: { generate_shift_reg(arm_reg_a0, asr, flags_op); break; }       \
    case 0x6: { generate_shift_imm(arm_reg_a0, ror, flags_op); break; }       \
    case 0x7: { generate_shift_reg(arm_reg_a0, ror, flags_op); break; }       \
  }                                                                           \
}                                                                             \

#define generate_block_extra_vars()                                           \
  u32 stored_pc = pc;                                                         \

#define generate_block_extra_vars_arm()                                       \
  generate_block_extra_vars();                                                \

#define generate_block_extra_vars_thumb()                                     \
  generate_block_extra_vars()                                                 \

#define generate_load_offset_sh(rm)                                           \
{                                                                             \
  switch((opcode >> 5) & 0x03)                                                \
  {                                                                           \
    case 0x0: { generate_shift_imm(arm_reg_a1, lsl, no_flags); break; }       \
    case 0x1: { generate_shift_imm(arm_reg_a1, lsr, no_flags); break; }       \
    case 0x2: { generate_shift_imm(arm_reg_a1, asr, no_flags); break; }       \
    case 0x3: { generate_shift_imm(arm_reg_a1, ror, no_flags); break; }       \
  }                                                                           \
}                                                                             \

#define generate_indirect_branch_arm()                                        \
{                                                                             \
  if(condition == 0x0E)                                                       \
  {                                                                           \
    generate_indirect_branch_cycle_update(arm);                               \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_indirect_branch_no_cycle_update(arm);                            \
  }                                                                           \
}                                                                             \

#define generate_indirect_branch_dual()                                       \
{                                                                             \
  if(condition == 0x0E)                                                       \
  {                                                                           \
    generate_indirect_branch_cycle_update(dual);                              \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_indirect_branch_no_cycle_update(dual);                           \
  }                                                                           \
}                                                                             \

u32 execute_spsr_restore_body(u32 address)
{
  set_cpu_mode(cpu_modes[reg[REG_CPSR] & 0xF]);
  if((io_registers[REG_IE] & io_registers[REG_IF]) &&
   io_registers[REG_IME] && ((reg[REG_CPSR] & 0x80) == 0))
  {
    REG_MODE(MODE_IRQ)[6] = address + 4;
    REG_SPSR(MODE_IRQ) = reg[REG_CPSR];
    reg[REG_CPSR] = 0xD2;
    address = 0x00000018;
    set_cpu_mode(MODE_IRQ);
  }

  if(reg[REG_CPSR] & 0x20)
    address |= 0x01;

  return address;
}

/* These branch on the opposite condition on purpose: in ARM mode the branch
   skips the conditional instructions; in Thumb mode it skips the branch.
   The cycle update comes first (on MIPS it sits in the delay slot, so it
   runs either way). */

#define generate_condition_eq()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_eq, reg_z_cache, reg_zero, backpatch_address)     \

#define generate_condition_ne()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_ne, reg_z_cache, reg_zero, backpatch_address)     \

#define generate_condition_cs()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_eq, reg_c_cache, reg_zero, backpatch_address)     \

#define generate_condition_cc()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_ne, reg_c_cache, reg_zero, backpatch_address)     \

#define generate_condition_mi()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_eq, reg_n_cache, reg_zero, backpatch_address)     \

#define generate_condition_pl()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_ne, reg_n_cache, reg_zero, backpatch_address)     \

#define generate_condition_vs()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_eq, reg_v_cache, reg_zero, backpatch_address)     \

#define generate_condition_vc()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_ne, reg_v_cache, reg_zero, backpatch_address)     \

#define generate_condition_hi()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_xori(reg_temp, reg_c_cache, 1);                                     \
  rv_emit_or(reg_temp, reg_temp, reg_z_cache);                                \
  rv_emit_cond_filler(rv_br_ne, reg_temp, reg_zero, backpatch_address)        \

#define generate_condition_ls()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_xori(reg_temp, reg_c_cache, 1);                                     \
  rv_emit_or(reg_temp, reg_temp, reg_z_cache);                                \
  rv_emit_cond_filler(rv_br_eq, reg_temp, reg_zero, backpatch_address)        \

#define generate_condition_ge()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_ne, reg_n_cache, reg_v_cache, backpatch_address)  \

#define generate_condition_lt()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_cond_filler(rv_br_eq, reg_n_cache, reg_v_cache, backpatch_address)  \

#define generate_condition_gt()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_xor(reg_temp, reg_n_cache, reg_v_cache);                            \
  rv_emit_or(reg_temp, reg_temp, reg_z_cache);                                \
  rv_emit_cond_filler(rv_br_ne, reg_temp, reg_zero, backpatch_address)        \

#define generate_condition_le()                                               \
  generate_cycle_update_force();                                              \
  rv_emit_xor(reg_temp, reg_n_cache, reg_v_cache);                            \
  rv_emit_or(reg_temp, reg_temp, reg_z_cache);                                \
  rv_emit_cond_filler(rv_br_eq, reg_temp, reg_zero, backpatch_address)        \

#define generate_condition()                                                  \
  switch(condition)                                                           \
  {                                                                           \
    case 0x0: generate_condition_eq(); break;                                 \
    case 0x1: generate_condition_ne(); break;                                 \
    case 0x2: generate_condition_cs(); break;                                 \
    case 0x3: generate_condition_cc(); break;                                 \
    case 0x4: generate_condition_mi(); break;                                 \
    case 0x5: generate_condition_pl(); break;                                 \
    case 0x6: generate_condition_vs(); break;                                 \
    case 0x7: generate_condition_vc(); break;                                 \
    case 0x8: generate_condition_hi(); break;                                 \
    case 0x9: generate_condition_ls(); break;                                 \
    case 0xA: generate_condition_ge(); break;                                 \
    case 0xB: generate_condition_lt(); break;                                 \
    case 0xC: generate_condition_gt(); break;                                 \
    case 0xD: generate_condition_le(); break;                                 \
    default:                                                                  \
      break;                                                                  \
  }                                                                           \

#define generate_branch()                                                     \
{                                                                             \
  if(condition == 0x0E)                                                       \
  {                                                                           \
    generate_branch_cycle_update(                                             \
     block_exits[block_exit_position].branch_source,                          \
     block_exits[block_exit_position].branch_target);                         \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_branch_no_cycle_update(                                          \
     block_exits[block_exit_position].branch_source,                          \
     block_exits[block_exit_position].branch_target);                         \
  }                                                                           \
  block_exit_position++;                                                      \
}                                                                             \

/* ---- data processing ---- */

#define generate_op_and_reg(_rd, _rn, _rm)                                    \
  rv_emit_and(_rd, _rn, _rm)                                                  \

#define generate_op_orr_reg(_rd, _rn, _rm)                                    \
  rv_emit_or(_rd, _rn, _rm)                                                   \

#define generate_op_eor_reg(_rd, _rn, _rm)                                    \
  rv_emit_xor(_rd, _rn, _rm)                                                  \

#define generate_op_bic_reg(_rd, _rn, _rm)                                    \
  rv_emit_not(reg_temp, _rm);                                                 \
  rv_emit_and(_rd, _rn, reg_temp)                                             \

#define generate_op_sub_reg(_rd, _rn, _rm)                                    \
  rv_emit_sub(_rd, _rn, _rm)                                                  \

#define generate_op_rsb_reg(_rd, _rn, _rm)                                    \
  rv_emit_sub(_rd, _rm, _rn)                                                  \

#define generate_op_sbc_reg(_rd, _rn, _rm)                                    \
  rv_emit_xori(reg_temp, reg_c_cache, 1);                                     \
  rv_emit_sub(_rd, _rn, _rm);                                                 \
  rv_emit_sub(_rd, _rd, reg_temp)                                             \

#define generate_op_rsc_reg(_rd, _rn, _rm)                                    \
  rv_emit_add(reg_temp, _rm, reg_c_cache);                                    \
  rv_emit_addi(reg_temp, reg_temp, -1);                                       \
  rv_emit_sub(_rd, reg_temp, _rn)                                             \

#define generate_op_add_reg(_rd, _rn, _rm)                                    \
  rv_emit_add(_rd, _rn, _rm)                                                  \

#define generate_op_adc_reg(_rd, _rn, _rm)                                    \
  rv_emit_add(reg_temp, _rm, reg_c_cache);                                    \
  rv_emit_add(_rd, _rn, reg_temp)                                             \

#define generate_op_mov_reg(_rd, _rn, _rm)                                    \
  rv_emit_mv(_rd, _rm)                                                        \

#define generate_op_mvn_reg(_rd, _rn, _rm)                                    \
  rv_emit_not(_rd, _rm)                                                       \

#define generate_op_imm_wrapper(name, _rd, _rn)                               \
  if(imm != 0)                                                                \
  {                                                                           \
    generate_load_imm(reg_a0, imm);                                           \
    generate_op_##name##_reg(_rd, _rn, reg_a0);                               \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_op_##name##_reg(_rd, _rn, reg_zero);                             \
  }                                                                           \

#define generate_op_and_imm(_rd, _rn)                                         \
  generate_alu_immu(andi, and, _rd, _rn, imm)                                 \

#define generate_op_orr_imm(_rd, _rn)                                         \
  generate_alu_immu(ori, or, _rd, _rn, imm)                                   \

#define generate_op_eor_imm(_rd, _rn)                                         \
  generate_alu_immu(xori, xor, _rd, _rn, imm)                                 \

#define generate_op_bic_imm(_rd, _rn)                                         \
  generate_alu_immu(andi, and, _rd, _rn, (~imm))                              \

#define generate_op_sub_imm(_rd, _rn)                                         \
  generate_alu_imm(addi, add, _rd, _rn, (-(s32)imm))                          \

#define generate_op_rsb_imm(_rd, _rn)                                         \
  if(imm != 0)                                                                \
  {                                                                           \
    generate_load_imm(reg_temp, imm);                                         \
    rv_emit_sub(_rd, reg_temp, _rn);                                          \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    rv_emit_sub(_rd, reg_zero, _rn);                                          \
  }                                                                           \

#define generate_op_sbc_imm(_rd, _rn)                                         \
  generate_op_imm_wrapper(sbc, _rd, _rn)                                      \

#define generate_op_rsc_imm(_rd, _rn)                                         \
  generate_op_imm_wrapper(rsc, _rd, _rn)                                      \

#define generate_op_add_imm(_rd, _rn)                                         \
  generate_alu_imm(addi, add, _rd, _rn, imm)                                  \

#define generate_op_adc_imm(_rd, _rn)                                         \
  generate_op_imm_wrapper(adc, _rd, _rn)                                      \

#define generate_op_mov_imm(_rd, _rn)                                         \
  generate_load_imm(_rd, imm)                                                 \

#define generate_op_mvn_imm(_rd, _rn)                                         \
  generate_load_imm(_rd, (~imm))                                              \

#define generate_op_logic_flags(_rd)                                          \
  if(check_generate_n_flag)                                                   \
  {                                                                           \
    rv_emit_srli(reg_n_cache, _rd, 31);                                       \
  }                                                                           \
  if(check_generate_z_flag)                                                   \
  {                                                                           \
    rv_emit_seqz(reg_z_cache, _rd);                                           \
  }                                                                           \

#define generate_op_ands_reg(_rd, _rn, _rm)                                   \
  rv_emit_and(_rd, _rn, _rm);                                                 \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_orrs_reg(_rd, _rn, _rm)                                   \
  rv_emit_or(_rd, _rn, _rm);                                                  \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_eors_reg(_rd, _rn, _rm)                                   \
  rv_emit_xor(_rd, _rn, _rm);                                                 \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_bics_reg(_rd, _rn, _rm)                                   \
  rv_emit_not(reg_temp, _rm);                                                 \
  rv_emit_and(_rd, _rn, reg_temp);                                            \
  generate_op_logic_flags(_rd)                                                \

/* C = no borrow (rn >= rm), V = (rn < rm signed) ^ N */
#define generate_op_subs_reg(_rd, _rn, _rm)                                   \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    rv_emit_sltu(reg_c_cache, _rn, _rm);                                      \
    rv_emit_xori(reg_c_cache, reg_c_cache, 1);                                \
  }                                                                           \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    rv_emit_slt(reg_v_cache, _rn, _rm);                                       \
  }                                                                           \
  rv_emit_sub(_rd, _rn, _rm);                                                 \
  generate_op_logic_flags(_rd);                                               \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    if(!check_generate_n_flag)                                                \
    {                                                                         \
      rv_emit_srli(reg_n_cache, _rd, 31);                                     \
    }                                                                         \
    rv_emit_xor(reg_v_cache, reg_v_cache, reg_n_cache);                       \
  }                                                                           \

#define generate_op_rsbs_reg(_rd, _rn, _rm)                                   \
  generate_op_subs_reg(_rd, _rm, _rn)

#define generate_op_sbcs_reg(_rd, _rn, _rm)                                   \
  rv_emit_xori(reg_temp, reg_c_cache, 1);                                     \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    rv_emit_sltu(reg_c_cache, _rm, _rn);                                      \
    rv_emit_sltu(reg_rv, _rn, _rm);                                           \
    rv_emit_xori(reg_rv, reg_rv, 1);                                          \
    rv_movz(reg_c_cache, reg_rv, reg_temp);                                   \
  }                                                                           \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    rv_emit_xor(reg_v_cache, _rn, _rm);                                       \
    rv_emit_not(reg_rv, _rm);                                                 \
  }                                                                           \
  rv_emit_sub(_rd, _rn, _rm);                                                 \
  rv_emit_sub(_rd, _rd, reg_temp);                                            \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    rv_emit_xor(reg_rv, reg_rv, _rd);                                         \
    rv_emit_and(reg_v_cache, reg_v_cache, reg_rv);                            \
    rv_emit_srli(reg_v_cache, reg_v_cache, 31);                               \
  }                                                                           \
  generate_op_logic_flags(_rd);                                               \

#define generate_op_rscs_reg(_rd, _rn, _rm)                                   \
  generate_op_sbcs_reg(_rd, _rm, _rn)

#define generate_op_adds_reg(_rd, _rn, _rm)                                   \
  if(check_generate_c_flag | check_generate_v_flag)                           \
  {                                                                           \
    rv_emit_mv(reg_c_cache, _rn);                                             \
  }                                                                           \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    rv_emit_slt(reg_v_cache, _rm, reg_zero);                                  \
  }                                                                           \
  rv_emit_add(_rd, _rn, _rm);                                                 \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    rv_emit_slt(reg_a0, _rd, reg_c_cache);                                    \
    rv_emit_xor(reg_v_cache, reg_v_cache, reg_a0);                            \
  }                                                                           \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    rv_emit_sltu(reg_c_cache, _rd, reg_c_cache);                              \
  }                                                                           \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_adcs_reg(_rd, _rn, _rm)                                   \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    rv_emit_xor(reg_v_cache, _rn, _rm);                                       \
    rv_emit_not(reg_v_cache, reg_v_cache);                                    \
    rv_emit_mv(reg_rv, _rn);                                                  \
  }                                                                           \
  rv_emit_add(reg_a2, _rn, _rm);                                              \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    rv_emit_sltu(reg_temp, reg_a2, _rm);                                      \
  }                                                                           \
  rv_emit_add(_rd, reg_a2, reg_c_cache);                                      \
  if(check_generate_v_flag)                                                   \
  {                                                                           \
    rv_emit_xor(reg_rv, reg_rv, _rd);                                         \
    rv_emit_and(reg_v_cache, reg_rv, reg_v_cache);                            \
    rv_emit_srli(reg_v_cache, reg_v_cache, 31);                               \
  }                                                                           \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    rv_emit_sltu(reg_c_cache, _rd, reg_c_cache);                              \
    rv_emit_or(reg_c_cache, reg_temp, reg_c_cache);                           \
  }                                                                           \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_movs_reg(_rd, _rn, _rm)                                   \
  rv_emit_mv(_rd, _rm);                                                       \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_mvns_reg(_rd, _rn, _rm)                                   \
  rv_emit_not(_rd, _rm);                                                      \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_neg_reg(_rd, _rn, _rm)                                    \
  generate_op_subs_reg(_rd, reg_zero, _rm)                                    \

#define generate_op_muls_reg(_rd, _rn, _rm)                                   \
  rv_emit_mul(_rd, _rn, _rm);                                                 \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_cmp_reg(_rd, _rn, _rm)                                    \
  generate_op_subs_reg(reg_temp, _rn, _rm)                                    \

#define generate_op_cmn_reg(_rd, _rn, _rm)                                    \
  generate_op_adds_reg(reg_temp, _rn, _rm)                                    \

#define generate_op_tst_reg(_rd, _rn, _rm)                                    \
  generate_op_ands_reg(reg_temp, _rn, _rm)                                    \

#define generate_op_teq_reg(_rd, _rn, _rm)                                    \
  generate_op_eors_reg(reg_temp, _rn, _rm)                                    \

#define generate_op_ands_imm(_rd, _rn)                                        \
  generate_alu_immu(andi, and, _rd, _rn, imm);                                \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_orrs_imm(_rd, _rn)                                        \
  generate_alu_immu(ori, or, _rd, _rn, imm);                                  \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_eors_imm(_rd, _rn)                                        \
  generate_alu_immu(xori, xor, _rd, _rn, imm);                                \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_bics_imm(_rd, _rn)                                        \
  generate_alu_immu(andi, and, _rd, _rn, (~imm));                             \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_subs_imm(_rd, _rn)                                        \
  generate_op_imm_wrapper(subs, _rd, _rn)                                     \

#define generate_op_rsbs_imm(_rd, _rn)                                        \
  generate_op_imm_wrapper(rsbs, _rd, _rn)                                     \

#define generate_op_sbcs_imm(_rd, _rn)                                        \
  generate_op_imm_wrapper(sbcs, _rd, _rn)                                     \

#define generate_op_rscs_imm(_rd, _rn)                                        \
  generate_op_imm_wrapper(rscs, _rd, _rn)                                     \

#define generate_op_adds_imm(_rd, _rn)                                        \
  generate_op_imm_wrapper(adds, _rd, _rn)                                     \

#define generate_op_adcs_imm(_rd, _rn)                                        \
  generate_op_imm_wrapper(adcs, _rd, _rn)                                     \

#define generate_op_movs_imm(_rd, _rn)                                        \
  generate_load_imm(_rd, imm);                                                \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_mvns_imm(_rd, _rn)                                        \
  generate_load_imm(_rd, (~imm));                                             \
  generate_op_logic_flags(_rd)                                                \

#define generate_op_cmp_imm(_rd, _rn)                                         \
  generate_op_imm_wrapper(cmp, _rd, _rn)                                      \

#define generate_op_cmn_imm(_rd, _rn)                                         \
  generate_op_imm_wrapper(cmn, _rd, _rn)                                      \

#define generate_op_tst_imm(_rd, _rn)                                         \
  generate_op_ands_imm(reg_temp, _rn)                                         \

#define generate_op_teq_imm(_rd, _rn)                                         \
  generate_op_eors_imm(reg_temp, _rn)                                         \

#define arm_generate_op_load_yes()                                            \
  generate_load_reg_pc(reg_a1, rn, 8)                                         \

#define arm_generate_op_load_no()                                             \

#define arm_op_check_yes()                                                    \
  check_load_reg_pc(arm_reg_a1, rn, 8)                                        \

#define arm_op_check_no()                                                     \

#define arm_generate_op_reg_flags(name, load_op)                              \
  arm_decode_data_proc_reg(opcode);                                           \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    generate_load_rm_sh(rm, flags);                                           \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_load_rm_sh(rm, no_flags);                                        \
  }                                                                           \
                                                                              \
  arm_op_check_##load_op();                                                   \
  generate_op_##name##_reg(arm_to_rv_reg[rd], arm_to_rv_reg[rn],              \
   arm_to_rv_reg[rm])                                                         \

#define arm_generate_op_reg(name, load_op)                                    \
  arm_decode_data_proc_reg(opcode);                                           \
  generate_load_rm_sh(rm, no_flags);                                          \
  arm_op_check_##load_op();                                                   \
  generate_op_##name##_reg(arm_to_rv_reg[rd], arm_to_rv_reg[rn],              \
   arm_to_rv_reg[rm])                                                         \

#define arm_generate_op_imm(name, load_op)                                    \
  arm_decode_data_proc_imm(opcode);                                           \
  ror(imm, imm, imm_ror);                                                     \
  arm_op_check_##load_op();                                                   \
  generate_op_##name##_imm(arm_to_rv_reg[rd], arm_to_rv_reg[rn])              \

#define arm_generate_op_imm_flags(name, load_op)                              \
  arm_decode_data_proc_imm(opcode);                                           \
  ror(imm, imm, imm_ror);                                                     \
  if(check_generate_c_flag && (imm_ror != 0))                                 \
  {  /* Generate carry flag from integer rotation */                          \
     rv_emit_addi(reg_c_cache, reg_zero, ((imm) >> 31));                      \
  }                                                                           \
  arm_op_check_##load_op();                                                   \
  generate_op_##name##_imm(arm_to_rv_reg[rd], arm_to_rv_reg[rn])              \

#define arm_data_proc(name, type, flags_op)                                   \
{                                                                             \
  arm_generate_op_##type(name, yes);                                          \
  check_store_reg_pc_##flags_op(rd);                                          \
}                                                                             \

#define arm_data_proc_test(name, type)                                        \
{                                                                             \
  arm_generate_op_##type(name, yes);                                          \
}                                                                             \

#define arm_data_proc_unary(name, type, flags_op)                             \
{                                                                             \
  arm_generate_op_##type(name, no);                                           \
  check_store_reg_pc_##flags_op(rd);                                          \
}                                                                             \

/* ---- multiplies ---- */

#define arm_multiply_flags_yes(_rd)                                           \
  generate_op_logic_flags(_rd)                                                \

#define arm_multiply_flags_no(_rd)                                            \

#define arm_multiply_add_no()                                                 \
  rv_emit_mul(arm_to_rv_reg[rd], arm_to_rv_reg[rm], arm_to_rv_reg[rs])        \

#define arm_multiply_add_yes()                                                \
  rv_emit_mul(reg_temp, arm_to_rv_reg[rm], arm_to_rv_reg[rs]);                \
  rv_emit_add(arm_to_rv_reg[rd], reg_temp, arm_to_rv_reg[rn])                 \

#define arm_multiply(add_op, flags)                                           \
{                                                                             \
  arm_decode_multiply();                                                      \
  arm_multiply_add_##add_op();                                                \
  arm_multiply_flags_##flags(arm_to_rv_reg[rd]);                              \
}                                                                             \

#define arm_multiply_long_flags_yes(_rdlo, _rdhi)                             \
  rv_emit_or(reg_z_cache, _rdlo, _rdhi);                                      \
  rv_emit_seqz(reg_z_cache, reg_z_cache);                                     \
  rv_emit_srli(reg_n_cache, _rdhi, 31);                                       \

#define arm_multiply_long_flags_no(_rdlo, _rdhi)                              \

/* The 64-bit product in t0 (lo) and t1 (hi) */
#define generate_multiply_s64()                                               \
  rv_emit_mul(reg_temp, arm_to_rv_reg[rm], arm_to_rv_reg[rs]);                \
  rv_emit_mulh(reg_rv, arm_to_rv_reg[rm], arm_to_rv_reg[rs])                  \

#define generate_multiply_u64()                                               \
  rv_emit_mul(reg_temp, arm_to_rv_reg[rm], arm_to_rv_reg[rs]);                \
  rv_emit_mulhu(reg_rv, arm_to_rv_reg[rm], arm_to_rv_reg[rs])                 \

#define generate_multiply_s64_add() generate_multiply_s64()
#define generate_multiply_u64_add() generate_multiply_u64()

#define arm_multiply_long_add_yes(name)                                       \
  generate_multiply_##name();                                                 \
  rv_emit_add(reg_temp, reg_temp, arm_to_rv_reg[rdlo]);                       \
  rv_emit_sltu(reg_a0, reg_temp, arm_to_rv_reg[rdlo]);                        \
  rv_emit_add(reg_rv, reg_rv, arm_to_rv_reg[rdhi]);                           \
  rv_emit_add(reg_rv, reg_rv, reg_a0)                                         \

#define arm_multiply_long_add_no(name)                                        \
  generate_multiply_##name()                                                  \

#define arm_multiply_long(name, add_op, flags)                                \
{                                                                             \
  arm_decode_multiply_long();                                                 \
  arm_multiply_long_add_##add_op(name);                                       \
  rv_emit_mv(arm_to_rv_reg[rdlo], reg_temp);                                  \
  rv_emit_mv(arm_to_rv_reg[rdhi], reg_rv);                                    \
  arm_multiply_long_flags_##flags(arm_to_rv_reg[rdlo],                        \
   arm_to_rv_reg[rdhi]);                                                      \
}                                                                             \

/* ---- PSR transfers ---- */

#define arm_psr_read(op_type, psr_reg)                                        \
  generate_function_call(execute_read_##psr_reg);                             \
  generate_store_reg(reg_rv, rd)                                              \

u32 execute_store_cpsr_body(u32 _cpsr, u32 address)
{
  set_cpu_mode(cpu_modes[_cpsr & 0xF]);
  if((io_registers[REG_IE] & io_registers[REG_IF]) &&
   io_registers[REG_IME] && ((_cpsr & 0x80) == 0))
  {
    REG_MODE(MODE_IRQ)[6] = address + 4;
    REG_SPSR(MODE_IRQ) = _cpsr;
    reg[REG_CPSR] = 0xD2;
    set_cpu_mode(MODE_IRQ);
    return 0x00000018;
  }

  return 0;
}

#define arm_psr_load_new_reg()                                                \
  generate_load_reg(reg_a0, rm)                                               \

#define arm_psr_load_new_imm()                                                \
  generate_load_imm(reg_a0, imm)                                              \

#define arm_psr_store_spsr()                                                  \
  generate_load_imm(reg_a1, spsr_masks[psr_pfield]);                          \
  generate_function_call(execute_store_spsr)                                  \

/* The two store masks follow the call: the stub returns past them */
#define arm_psr_store_cpsr()                                                  \
  generate_load_pc(reg_a1, (pc));                                             \
  generate_function_call(execute_store_cpsr);                                 \
  generate_raw_u32(cpsr_masks[psr_pfield][0]);                                \
  generate_raw_u32(cpsr_masks[psr_pfield][1]);                                \

#define arm_psr_store(op_type, psr_reg)                                       \
  arm_psr_load_new_##op_type();                                               \
  arm_psr_store_##psr_reg();                                                  \

#define arm_psr(op_type, transfer_type, psr_reg)                              \
{                                                                             \
  arm_decode_psr_##op_type(opcode);                                           \
  arm_psr_##transfer_type(op_type, psr_reg);                                  \
}                                                                             \

/* ---- loads and stores ---- */

#define thumb_load_pc_pool_const(rd, value)                                   \
  generate_load_imm(arm_to_rv_reg[rd], (value));                              \

/* Loads: a0 = address, a1 = PC; result in t1 */
#define arm_access_memory_load(mem_type)                                      \
  cycle_count += 2;                                                           \
  generate_load_pc(reg_a1, (pc));                                             \
  generate_function_call(execute_load_##mem_type);                            \
  generate_store_reg(reg_rv, rd);                                             \
  check_store_reg_pc_no_flags(rd)                                             \

/* Stores: a0 = address, a1 = value, a2 = the next PC */
#define arm_access_memory_store(mem_type)                                     \
  cycle_count++;                                                              \
  generate_load_pc(reg_a2, (pc + 4));                                         \
  generate_load_reg_pc(reg_a1, rd, 12);                                       \
  generate_function_call(execute_store_##mem_type)                            \

#define arm_access_memory_reg_pre_up()                                        \
  rv_emit_add(reg_a0, arm_to_rv_reg[rn], arm_to_rv_reg[rm])                   \

#define arm_access_memory_reg_pre_down()                                      \
  rv_emit_sub(reg_a0, arm_to_rv_reg[rn], arm_to_rv_reg[rm])                   \

#define arm_access_memory_reg_pre(adjust_dir)                                 \
  check_load_reg_pc(arm_reg_a0, rn, 8);                                       \
  arm_access_memory_reg_pre_##adjust_dir()                                    \

#define arm_access_memory_reg_pre_wb(adjust_dir)                              \
  arm_access_memory_reg_pre(adjust_dir);                                      \
  generate_store_reg(reg_a0, rn)                                              \

#define arm_access_memory_reg_post_up()                                       \
  rv_emit_add(arm_to_rv_reg[rn], arm_to_rv_reg[rn], arm_to_rv_reg[rm])        \

#define arm_access_memory_reg_post_down()                                     \
  rv_emit_sub(arm_to_rv_reg[rn], arm_to_rv_reg[rn], arm_to_rv_reg[rm])        \

#define arm_access_memory_reg_post(adjust_dir)                                \
  generate_load_reg(reg_a0, rn);                                              \
  arm_access_memory_reg_post_##adjust_dir()                                   \

#define arm_access_memory_imm_pre_up()                                        \
  generate_alu_imm(addi, add, reg_a0, arm_to_rv_reg[rn], offset)              \

#define arm_access_memory_imm_pre_down()                                      \
  generate_alu_imm(addi, add, reg_a0, arm_to_rv_reg[rn], -(s32)offset)        \

#define arm_access_memory_imm_pre(adjust_dir)                                 \
  check_load_reg_pc(arm_reg_a0, rn, 8);                                       \
  arm_access_memory_imm_pre_##adjust_dir()                                    \

#define arm_access_memory_imm_pre_wb(adjust_dir)                              \
  arm_access_memory_imm_pre(adjust_dir);                                      \
  generate_store_reg(reg_a0, rn)                                              \

#define arm_access_memory_imm_post_up()                                       \
  generate_alu_imm(addi, add, arm_to_rv_reg[rn], arm_to_rv_reg[rn], offset)   \

#define arm_access_memory_imm_post_down()                                     \
  generate_alu_imm(addi, add, arm_to_rv_reg[rn], arm_to_rv_reg[rn],           \
                   -(s32)offset)                                              \

#define arm_access_memory_imm_post(adjust_dir)                                \
  generate_load_reg(reg_a0, rn);                                              \
  arm_access_memory_imm_post_##adjust_dir()                                   \

#define arm_data_trans_reg(adjust_op, adjust_dir)                             \
  arm_decode_data_trans_reg();                                                \
  generate_load_offset_sh(rm);                                                \
  arm_access_memory_reg_##adjust_op(adjust_dir)                               \

#define arm_data_trans_imm(adjust_op, adjust_dir)                             \
  arm_decode_data_trans_imm();                                                \
  arm_access_memory_imm_##adjust_op(adjust_dir)                               \

#define arm_data_trans_half_reg(adjust_op, adjust_dir)                        \
  arm_decode_half_trans_r();                                                  \
  arm_access_memory_reg_##adjust_op(adjust_dir)                               \

#define arm_data_trans_half_imm(adjust_op, adjust_dir)                        \
  arm_decode_half_trans_of();                                                 \
  arm_access_memory_imm_##adjust_op(adjust_dir)                               \

#define arm_access_memory(access_type, direction, adjust_op, mem_type,        \
 offset_type)                                                                 \
{                                                                             \
  arm_data_trans_##offset_type(adjust_op, direction);                         \
  arm_access_memory_##access_type(mem_type);                                  \
}                                                                             \

#define word_bit_count(word)                                                  \
  (bit_count[word >> 8] + bit_count[word & 0xFF])                             \

/* Block transfers: a2 holds the base address across the handler calls (the
   aligned handlers preserve it) */
#define arm_block_memory_load()                                               \
  generate_function_call(execute_aligned_load32);                             \
  generate_store_reg(reg_rv, i)                                               \

#define arm_block_memory_store()                                              \
  generate_load_reg_pc(reg_a1, i, 8);                                         \
  generate_function_call(execute_aligned_store32)                             \

#define arm_block_memory_final_load(writeback_type)                           \
  arm_block_memory_load()                                                     \

#define arm_block_memory_final_store(writeback_type)                          \
  generate_load_pc(reg_a2, (pc + 4));                                         \
  generate_load_reg(reg_a1, i);                                               \
  arm_block_memory_writeback_post_store(writeback_type);                      \
  generate_function_call(execute_store_u32);                                  \

#define arm_block_memory_adjust_pc_store()                                    \

#define arm_block_memory_adjust_pc_load()                                     \
  if(reg_list & 0x8000)                                                       \
  {                                                                           \
    generate_mov(reg_a0, reg_rv);                                             \
    generate_indirect_branch_arm();                                           \
  }                                                                           \

#define arm_block_memory_sp_load()                                            \
  rv_emit_lw(arm_to_rv_reg[i], reg_a1, offset);                               \

#define arm_block_memory_sp_store()                                           \
{                                                                             \
  u32 store_reg = i;                                                          \
  check_load_reg_pc(arm_reg_a0, store_reg, 8);                                \
  rv_emit_sw(arm_to_rv_reg[store_reg], reg_a1, offset);                       \
}                                                                             \

#define arm_block_memory_sp_adjust_pc_store()                                 \

#define arm_block_memory_sp_adjust_pc_load()                                  \
  if(reg_list & 0x8000)                                                       \
  {                                                                           \
    generate_indirect_branch_arm();                                           \
  }                                                                           \

#define arm_block_memory_offset_down_a()                                      \
  generate_alu_imm(addi, add, reg_a2, base_reg,                               \
                   (-((word_bit_count(reg_list) * 4) - 4)))                   \

#define arm_block_memory_offset_down_b()                                      \
  generate_alu_imm(addi, add, reg_a2, base_reg,                               \
                   (word_bit_count(reg_list) * -4))                           \

#define arm_block_memory_offset_no()                                          \
  rv_emit_mv(reg_a2, base_reg)                                                \

#define arm_block_memory_offset_up()                                          \
  rv_emit_addi(reg_a2, base_reg, 4)                                           \

#define arm_block_memory_writeback_down()                                     \
  generate_alu_imm(addi, add, base_reg, base_reg,                             \
                   (-(word_bit_count(reg_list) * 4)))                         \

#define arm_block_memory_writeback_up()                                       \
  generate_alu_imm(addi, add, base_reg, base_reg,                             \
                   (word_bit_count(reg_list) * 4))                            \

#define arm_block_memory_writeback_no()

/* Only emit writeback if the register is not in the list */

#define arm_block_memory_writeback_post_load(writeback_type)
#define arm_block_memory_writeback_pre_load(writeback_type)                   \
  if(!((reg_list >> rn) & 0x01))                                              \
  {                                                                           \
    arm_block_memory_writeback_##writeback_type();                            \
  }                                                                           \

#define arm_block_memory_writeback_pre_store(writeback_type)
#define arm_block_memory_writeback_post_store(writeback_type)                 \
  arm_block_memory_writeback_##writeback_type()                               \

/* SP-based transfers assume IWRAM (by far the most common case) and take the
   generic path otherwise: a1 = the IWRAM data address, offsets from it. */
#define rv_emit_sp_iwram_check(skip_location)                                 \
  rv_emit_srli(reg_temp, reg_a2, 24);                                         \
  rv_emit_addi(reg_temp, reg_temp, -3);                                       \
  rv_emit_fwd_branch(rv_br_ne, reg_temp, reg_zero, skip_location);            \
  rv_emit_slli(reg_a1, reg_a2, 17);                                           \
  rv_emit_srli(reg_a1, reg_a1, 17);                                           \
  rv_emit_andi(reg_a1, reg_a1, -4);                                           \
  generate_load_imm(reg_temp, (u32)(iwram + 0x8000));                         \
  rv_emit_add(reg_a1, reg_a1, reg_temp)                                       \

#define arm_block_memory(access_type, offset_type, writeback_type, s_bit)     \
{                                                                             \
  arm_decode_block_trans();                                                   \
  u32 i;                                                                      \
  u32 offset = 0;                                                             \
  u32 base_reg = arm_to_rv_reg[rn];                                           \
  u8 *_generic, *_done = NULL;                                                \
  (void)_done;                                                                \
                                                                              \
  arm_block_memory_offset_##offset_type();                                    \
  arm_block_memory_writeback_pre_##access_type(writeback_type);               \
                                                                              \
  if(rn == REG_SP)                                                            \
  {                                                                           \
    rv_emit_sp_iwram_check(_generic);                                         \
    for(i = 0; i < 16; i++)                                                   \
    {                                                                         \
      if((reg_list >> i) & 0x01)                                              \
      {                                                                       \
        arm_block_memory_sp_##access_type();                                  \
        offset += 4;                                                          \
      }                                                                       \
    }                                                                         \
    arm_block_memory_writeback_post_##access_type(writeback_type);            \
    arm_block_memory_sp_adjust_pc_##access_type();                            \
    if (!(reg_list & 0x8000) || access_type##_is_store) {                     \
      _done = translation_ptr;                                                \
      rv_emit_jal(rv_zero, 0);                                                \
    }                                                                         \
    rv_patch_fwd(_generic, translation_ptr);                                  \
    offset = 0;                                                               \
  }                                                                           \
                                                                              \
  emit_align_reg(reg_a2, 2);                                                  \
  for(i = 0; i < 16; i++)                                                     \
  {                                                                           \
    if((reg_list >> i) & 0x01)                                                \
    {                                                                         \
      cycle_count++;                                                          \
      generate_alu_imm(addi, add, reg_a0, reg_a2, offset);                    \
      if(reg_list & ~((2 << i) - 1))                                          \
      {                                                                       \
        arm_block_memory_##access_type();                                     \
        offset += 4;                                                          \
      }                                                                       \
      else                                                                    \
      {                                                                       \
        arm_block_memory_final_##access_type(writeback_type);                 \
        break;                                                                \
      }                                                                       \
    }                                                                         \
  }                                                                           \
                                                                              \
  arm_block_memory_adjust_pc_##access_type();                                 \
  if (_done)                                                                  \
    *(u32 *)_done = rv_encode_j((s32)(translation_ptr - _done), rv_zero);     \
}                                                                             \

#define load_is_store  0
#define store_is_store 1

/* ARM: rn *must* be different from rm and rd. rm *can* be the same as rd. */
#define arm_swap(type)                                                        \
{                                                                             \
  arm_decode_swap();                                                          \
  cycle_count += 3;                                                           \
  generate_load_reg(reg_a0, rn);                                              \
  generate_load_pc(reg_a1, (pc));                                             \
  generate_function_call(execute_load_##type);                                \
  generate_load_reg(reg_a0, rn);                                              \
  generate_load_reg(reg_a1, rm);                                              \
  rv_emit_mv(arm_to_rv_reg[rd], reg_rv);                                      \
  generate_load_pc(reg_a2, (pc + 4));                                         \
  generate_function_call(execute_store_##type);                               \
}                                                                             \

/* ---- Thumb ---- */

#define thumb_generate_op_load_yes(_rs)                                       \
  generate_load_reg(reg_a1, _rs)                                              \

#define thumb_generate_op_load_no(_rs)                                        \

#define thumb_generate_op_reg(name, _rd, _rs, _rn)                            \
  generate_op_##name##_reg(arm_to_rv_reg[_rd],                                \
   arm_to_rv_reg[_rs], arm_to_rv_reg[_rn])                                    \

#define thumb_generate_op_imm(name, _rd, _rs, _rn)                            \
  generate_op_##name##_imm(arm_to_rv_reg[_rd], arm_to_rv_reg[_rs])            \

/* Types: add_sub, add_sub_imm, alu_op, imm. Affects N/Z/C/V flags */

#define thumb_data_proc(type, name, rn_type, _rd, _rs, _rn)                   \
{                                                                             \
  thumb_decode_##type();                                                      \
  thumb_generate_op_##rn_type(name, _rd, _rs, _rn);                           \
}                                                                             \

#define thumb_data_proc_test(type, name, rn_type, _rs, _rn)                   \
{                                                                             \
  thumb_decode_##type();                                                      \
  thumb_generate_op_##rn_type(name, 0, _rs, _rn);                             \
}                                                                             \

#define thumb_data_proc_unary(type, name, rn_type, _rd, _rn)                  \
{                                                                             \
  thumb_decode_##type();                                                      \
  thumb_generate_op_##rn_type(name, _rd, 0, _rn);                             \
}                                                                             \

#define check_store_reg_pc_thumb(_rd)                                         \
  if(_rd == REG_PC)                                                           \
  {                                                                           \
    generate_indirect_branch_cycle_update(thumb);                             \
  }                                                                           \

#define thumb_data_proc_hi(name)                                              \
{                                                                             \
  thumb_decode_hireg_op();                                                    \
  u32 dest_rd = rd;                                                           \
  check_load_reg_pc(arm_reg_a0, rs, 4);                                       \
  check_load_reg_pc(arm_reg_a1, rd, 4);                                       \
  generate_op_##name##_reg(arm_to_rv_reg[dest_rd], arm_to_rv_reg[rd],         \
   arm_to_rv_reg[rs]);                                                        \
  check_store_reg_pc_thumb(dest_rd);                                          \
}                                                                             \

#define thumb_data_proc_test_hi(name)                                         \
{                                                                             \
  thumb_decode_hireg_op();                                                    \
  check_load_reg_pc(arm_reg_a0, rs, 4);                                       \
  check_load_reg_pc(arm_reg_a1, rd, 4);                                       \
  generate_op_##name##_reg(reg_temp, arm_to_rv_reg[rd],                       \
   arm_to_rv_reg[rs]);                                                        \
}                                                                             \

#define thumb_data_proc_mov_hi()                                              \
{                                                                             \
  thumb_decode_hireg_op();                                                    \
  check_load_reg_pc(arm_reg_a0, rs, 4);                                       \
  rv_emit_mv(arm_to_rv_reg[rd], arm_to_rv_reg[rs]);                           \
  check_store_reg_pc_thumb(rd);                                               \
}                                                                             \

#define thumb_load_pc(_rd)                                                    \
{                                                                             \
  thumb_decode_imm();                                                         \
  generate_load_pc(arm_to_rv_reg[_rd], (((pc & ~2) + 4) + (imm * 4)));        \
}                                                                             \

#define thumb_load_sp(_rd)                                                    \
{                                                                             \
  thumb_decode_imm();                                                         \
  rv_emit_addi(arm_to_rv_reg[_rd], reg_r13, (imm * 4));                       \
}                                                                             \

#define thumb_adjust_sp_up()                                                  \
  rv_emit_addi(reg_r13, reg_r13, (imm * 4));                                  \

#define thumb_adjust_sp_down()                                                \
  rv_emit_addi(reg_r13, reg_r13, -(imm * 4));                                 \

#define thumb_adjust_sp(direction)                                            \
{                                                                             \
  thumb_decode_add_sp();                                                      \
  thumb_adjust_sp_##direction();                                              \
}                                                                             \

/* Decode types: shift, alu_op. Operation types: lsl, lsr, asr, ror.
   Affects N/Z/C flags */

#define thumb_generate_shift_imm(name)                                        \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    generate_shift_imm_##name##_flags(rd, rs, imm);                           \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_shift_imm_##name##_no_flags(rd, rs, imm);                        \
  }                                                                           \
  if(rs != rd)                                                                \
  {                                                                           \
    rv_emit_mv(arm_to_rv_reg[rd], arm_to_rv_reg[rs]);                         \
  }                                                                           \

#define thumb_generate_shift_reg(name)                                        \
{                                                                             \
  u32 original_rd = rd;                                                       \
  if(check_generate_c_flag)                                                   \
  {                                                                           \
    generate_shift_reg_##name##_flags(rd, rs);                                \
  }                                                                           \
  else                                                                        \
  {                                                                           \
    generate_shift_reg_##name##_no_flags(rd, rs);                             \
  }                                                                           \
  rv_emit_mv(arm_to_rv_reg[original_rd], reg_a0);                             \
}                                                                             \

#define thumb_shift(decode_type, op_type, value_type)                         \
{                                                                             \
  thumb_decode_##decode_type();                                               \
  thumb_generate_shift_##value_type(op_type);                                 \
  generate_op_logic_flags(arm_to_rv_reg[rd]);                                 \
}                                                                             \

/* Operation types: imm, mem_reg, mem_imm */

#define thumb_access_memory_load(mem_type, reg_rd)                            \
  cycle_count += 2;                                                           \
  generate_load_pc(reg_a1, (pc));                                             \
  generate_function_call(execute_load_##mem_type);                            \
  generate_store_reg(reg_rv, reg_rd)                                          \

#define thumb_access_memory_store(mem_type, reg_rd)                           \
  cycle_count++;                                                              \
  generate_load_pc(reg_a2, (pc + 2));                                         \
  generate_load_reg(reg_a1, reg_rd);                                          \
  generate_function_call(execute_store_##mem_type)                            \

#define thumb_access_memory_generate_address_pc_relative(offset, reg_rb,      \
 reg_ro)                                                                      \
  generate_load_pc(reg_a0, (offset))                                          \

#define thumb_access_memory_generate_address_reg_imm(offset, reg_rb, reg_ro)  \
  rv_emit_addi(reg_a0, arm_to_rv_reg[reg_rb], (offset))                       \

#define thumb_access_memory_generate_address_reg_imm_sp(offset, reg_rb, reg_ro) \
  rv_emit_addi(reg_a0, arm_to_rv_reg[reg_rb], (offset * 4))                   \

#define thumb_access_memory_generate_address_reg_reg(offset, reg_rb, reg_ro)  \
  rv_emit_add(reg_a0, arm_to_rv_reg[reg_rb], arm_to_rv_reg[reg_ro])           \

#define thumb_access_memory(access_type, op_type, reg_rd, reg_rb, reg_ro,     \
 address_type, offset, mem_type)                                              \
{                                                                             \
  thumb_decode_##op_type();                                                   \
  thumb_access_memory_generate_address_##address_type(offset, reg_rb,         \
   reg_ro);                                                                   \
  thumb_access_memory_##access_type(mem_type, reg_rd);                        \
}                                                                             \

#define thumb_block_address_preadjust_no(base_reg)                            \
  rv_emit_mv(reg_a2, arm_to_rv_reg[base_reg])                                 \

#define thumb_block_address_preadjust_down(base_reg)                          \
  rv_emit_addi(reg_a2, arm_to_rv_reg[base_reg], -(bit_count[reg_list] * 4));  \
  rv_emit_mv(arm_to_rv_reg[base_reg], reg_a2)                                 \

#define thumb_block_address_preadjust_push_lr(base_reg)                       \
  rv_emit_addi(reg_a2, arm_to_rv_reg[base_reg],                               \
   -((bit_count[reg_list] + 1) * 4));                                         \
  rv_emit_mv(arm_to_rv_reg[base_reg], reg_a2)                                 \

#define thumb_block_address_postadjust_no(base_reg)                           \

#define thumb_block_address_postadjust_up(base_reg)                           \
  rv_emit_addi(arm_to_rv_reg[base_reg], reg_a2, (bit_count[reg_list] * 4))    \

#define thumb_block_address_postadjust_pop_pc(base_reg)                       \
  rv_emit_addi(arm_to_rv_reg[base_reg], reg_a2,                               \
   ((bit_count[reg_list] * 4) + 4))                                           \

#define thumb_block_address_postadjust_push_lr(base_reg)                      \

#define thumb_block_memory_load()                                             \
  generate_function_call(execute_aligned_load32);                             \
  generate_store_reg(reg_rv, i)                                               \

#define thumb_block_memory_store()                                            \
  generate_load_reg(reg_a1, i);                                               \
  generate_function_call(execute_aligned_store32)                             \

#define thumb_block_memory_final_load()                                       \
  thumb_block_memory_load()                                                   \

#define thumb_block_memory_final_store()                                      \
  generate_load_pc(reg_a2, (pc + 2));                                         \
  generate_load_reg(reg_a1, i);                                               \
  generate_function_call(execute_store_u32)                                   \

#define thumb_block_memory_final_no(access_type)                              \
  thumb_block_memory_final_##access_type()                                    \

#define thumb_block_memory_final_up(access_type)                              \
  thumb_block_memory_final_##access_type()                                    \

#define thumb_block_memory_final_down(access_type)                            \
  thumb_block_memory_final_##access_type()                                    \

#define thumb_block_memory_final_push_lr(access_type)                         \
  thumb_block_memory_##access_type()                                          \

#define thumb_block_memory_final_pop_pc(access_type)                          \
  thumb_block_memory_##access_type()                                          \

#define thumb_block_memory_extra_no()                                         \

#define thumb_block_memory_extra_up()                                         \

#define thumb_block_memory_extra_down()                                       \

#define thumb_block_memory_extra_push_lr()                                    \
  rv_emit_addi(reg_a0, reg_a2, (bit_count[reg_list] * 4));                    \
  generate_load_reg(reg_a1, REG_LR);                                          \
  generate_function_call(execute_aligned_store32)                             \

#define thumb_block_memory_extra_pop_pc()                                     \
  rv_emit_addi(reg_a0, reg_a2, (bit_count[reg_list] * 4));                    \
  generate_function_call(execute_aligned_load32);                             \
  generate_mov(reg_a0, reg_rv);                                               \
  generate_indirect_branch_cycle_update(thumb)                                \

#define thumb_block_memory_sp_load()                                          \
  rv_emit_lw(arm_to_rv_reg[i], reg_a1, offset)                                \

#define thumb_block_memory_sp_store()                                         \
  rv_emit_sw(arm_to_rv_reg[i], reg_a1, offset)                                \

#define thumb_block_memory_sp_extra_no()                                      \

#define thumb_block_memory_sp_extra_up()                                      \

#define thumb_block_memory_sp_extra_down()                                    \

#define thumb_block_memory_sp_extra_pop_pc()                                  \
  rv_emit_lw(reg_a0, reg_a1, offset);                                         \
  generate_indirect_branch_cycle_update(thumb)                                \

#define thumb_block_memory_sp_extra_push_lr()                                 \
  rv_emit_sw(reg_r14, reg_a1, offset)                                         \

#define pop_pc_ends_block 1
#define thumb_block_sp_ends_pop_pc   1
#define thumb_block_sp_ends_no       0
#define thumb_block_sp_ends_up       0
#define thumb_block_sp_ends_down     0
#define thumb_block_sp_ends_push_lr  0

#define thumb_block_memory(access_type, pre_op, post_op, base_reg)            \
{                                                                             \
  thumb_decode_rlist();                                                       \
  u32 i;                                                                      \
  u32 offset = 0;                                                             \
  u8 *_generic, *_done = NULL;                                                \
  (void)_done;                                                                \
                                                                              \
  thumb_block_address_preadjust_##pre_op(base_reg);                           \
  thumb_block_address_postadjust_##post_op(base_reg);                         \
                                                                              \
  if(base_reg == REG_SP)                                                      \
  {                                                                           \
    rv_emit_sp_iwram_check(_generic);                                         \
    for(i = 0; i < 8; i++)                                                    \
    {                                                                         \
      if((reg_list >> i) & 0x01)                                              \
      {                                                                       \
        thumb_block_memory_sp_##access_type();                                \
        offset += 4;                                                          \
      }                                                                       \
    }                                                                         \
                                                                              \
    thumb_block_memory_sp_extra_##post_op();                                  \
    if (!thumb_block_sp_ends_##post_op) {                                     \
      _done = translation_ptr;                                                \
      rv_emit_jal(rv_zero, 0);                                                \
    }                                                                         \
    rv_patch_fwd(_generic, translation_ptr);                                  \
    offset = 0;                                                               \
  }                                                                           \
                                                                              \
  emit_align_reg(reg_a2, 2);                                                  \
  for(i = 0; i < 8; i++)                                                      \
  {                                                                           \
    if((reg_list >> i) & 0x01)                                                \
    {                                                                         \
      cycle_count++;                                                          \
      rv_emit_addi(reg_a0, reg_a2, offset);                                   \
      if(reg_list & ~((2 << i) - 1))                                          \
      {                                                                       \
        thumb_block_memory_##access_type();                                   \
        offset += 4;                                                          \
      }                                                                       \
      else                                                                    \
      {                                                                       \
        thumb_block_memory_final_##post_op(access_type);                      \
        break;                                                                \
      }                                                                       \
    }                                                                         \
  }                                                                           \
                                                                              \
  thumb_block_memory_extra_##post_op();                                       \
  if (_done)                                                                  \
    *(u32 *)_done = rv_encode_j((s32)(translation_ptr - _done), rv_zero);     \
}

#define thumb_conditional_branch(condition)                                   \
{                                                                             \
  generate_condition_##condition();                                           \
  generate_branch_no_cycle_update(                                            \
   block_exits[block_exit_position].branch_source,                            \
   block_exits[block_exit_position].branch_target);                           \
  generate_branch_patch_conditional(backpatch_address, translation_ptr);      \
  block_exit_position++;                                                      \
}                                                                             \

#define arm_conditional_block_header()                                        \
  generate_condition();                                                       \

#define arm_b()                                                               \
  generate_branch()                                                           \

#define arm_bl()                                                              \
  generate_load_pc(reg_r14, (pc + 4));                                        \
  generate_branch()                                                           \

#define arm_bx()                                                              \
  arm_decode_branchx(opcode);                                                 \
  generate_load_reg_pc(reg_a0, rn, 8);                                        \
  generate_indirect_branch_dual()                                             \

#define arm_swi()                                                             \
  generate_load_pc(reg_a0, (pc + 4));                                         \
  generate_function_call(execute_swi);                                        \
  generate_branch()                                                           \

#define thumb_b()                                                             \
  generate_branch_cycle_update(                                               \
   block_exits[block_exit_position].branch_source,                            \
   block_exits[block_exit_position].branch_target);                           \
  block_exit_position++                                                       \

#define thumb_bl()                                                            \
  generate_load_pc(reg_r14, ((pc + 2) | 0x01));                               \
  generate_branch_cycle_update(                                               \
   block_exits[block_exit_position].branch_source,                            \
   block_exits[block_exit_position].branch_target);                           \
  block_exit_position++                                                       \

#define thumb_blh()                                                           \
{                                                                             \
  thumb_decode_branch();                                                      \
  generate_alu_imm(addi, add, reg_a0, reg_r14, (offset * 2));                 \
  generate_load_pc(reg_r14, ((pc + 2) | 0x01));                               \
  generate_indirect_branch_cycle_update(thumb);                               \
}                                                                             \

#define thumb_bx()                                                            \
{                                                                             \
  thumb_decode_hireg_op();                                                    \
  generate_load_reg_pc(reg_a0, rs, 4);                                        \
  generate_indirect_branch_cycle_update(dual);                                \
}                                                                             \

#define thumb_process_cheats()                                                \
  generate_function_call(rv_cheat_hook);

#define arm_process_cheats()                                                  \
  generate_function_call(rv_cheat_hook);

#define emit_trace_thumb_instruction(pc)
#define emit_trace_arm_instruction(pc)

#define thumb_swi()                                                           \
  generate_load_pc(reg_a0, (pc + 2));                                         \
  generate_function_call(execute_swi);                                        \
  generate_branch_cycle_update(                                               \
   block_exits[block_exit_position].branch_source,                            \
   block_exits[block_exit_position].branch_target);                           \
  block_exit_position++                                                       \

/* BIOS Div / DivArm: r0 = quotient, r1 = remainder, r3 = |quotient| */
#define arm_hle_div(cpu_mode)                                                 \
  rv_emit_div(reg_temp, reg_r0, reg_r1);                                      \
  rv_emit_rem(reg_r1, reg_r0, reg_r1);                                        \
  rv_emit_mv(reg_r0, reg_temp);                                               \
  rv_emit_srai(reg_a0, reg_r0, 31);                                           \
  rv_emit_xor(reg_r3, reg_r0, reg_a0);                                        \
  rv_emit_sub(reg_r3, reg_r3, reg_a0);                                        \

#define arm_hle_div_arm(cpu_mode)                                             \
  rv_emit_div(reg_temp, reg_r1, reg_r0);                                      \
  rv_emit_rem(reg_r1, reg_r1, reg_r0);                                        \
  rv_emit_mv(reg_r0, reg_temp);                                               \
  rv_emit_srai(reg_a0, reg_r0, 31);                                           \
  rv_emit_xor(reg_r3, reg_r0, reg_a0);                                        \
  rv_emit_sub(reg_r3, reg_r3, reg_a0);                                        \

#define generate_translation_gate(type)                                       \
  generate_load_pc(reg_a0, pc);                                               \
  generate_indirect_branch_no_cycle_update(type)                              \

#define generate_update_pc_reg()                                              \
  generate_load_pc(reg_a0, pc);                                               \
  rv_emit_sw(reg_a0, reg_base, ReOff_RegPC)                                   \

/* ---- memory handlers (emitted by init_emitter) ----
 *
 * The same regions, fast paths and quirks as upstream's arm64 stubs (the
 * reference the backend is tested against): loads read the hot I/O
 * registers (0x000-0x00F, 0x100-0x3FF) and every plain memory directly and
 * send the rest (unaligned, BIOS from outside the BIOS, I/O 0x010-0x0FF and
 * 0x400+, EEPROM, backup, open bus) to the C readers; stores convert palette
 * writes on the fly, double bytes written to VRAM / OAM, check EWRAM / IWRAM
 * for translated code, and send I/O to the C writers (side effects through
 * the I/O epilogue). Block transfers use the "aligned" handlers: no SMC
 * check, I/O alerts ignored.
 *
 * In: a0 = address, a1 = PC (loads) or the value (stores), a2 = PC
 * (stores). Out: t1 = loaded value. Clobber t0, t1, a0, a1, ra (the C
 * paths); a2 and every guest register survive.
 */

u32 rv_memop_entry[RV_MEMOP_COUNT];
u32 rv_memop_table[RV_MEMOP_COUNT][16];

/* Saves all 15 guest registers to reg[] */
#define emit_save_regs()                                                      \
{                                                                             \
  int _i;                                                                     \
  for (_i = 0; _i < 15; _i++)                                                 \
    rv_emit_sw(arm_to_rv_reg[_i], reg_base, 4 * _i);                          \
}

/* Restores them */
#define emit_restore_regs()                                                   \
{                                                                             \
  int _i;                                                                     \
  for (_i = 0; _i < 15; _i++)                                                 \
    rv_emit_lw(arm_to_rv_reg[_i], reg_base, 4 * _i);                          \
}

/* Calls a C function from a handler: guest registers saved, a2 and ra kept
   in reg[] save slots, the guest registers reloaded afterwards (the result,
   a0, is left in a0). */
#define emit_c_call(fnptr)                                                    \
  rv_emit_sw(rv_ra, reg_base, ReOff_SaveR1);                                  \
  rv_emit_sw(reg_a2, reg_base, ReOff_SaveR2);                                 \
  emit_save_regs();                                                           \
  rv_emit_call_abs((u32)(fnptr));                                             \
  rv_emit_lw(rv_ra, reg_base, ReOff_SaveR1);                                  \
  rv_emit_lw(reg_a2, reg_base, ReOff_SaveR2);                                 \
  emit_restore_regs()                                                         \

static const u32 rv_c_loads[6] = {
  (u32)&read_memory8, (u32)&read_memory8s, (u32)&read_memory16,
  (u32)&read_memory16s, (u32)&read_memory32, (u32)&read_memory32 };

static const u32 rv_c_stores[4] = {
  (u32)&write_memory8, (u32)&write_memory16,
  (u32)&write_memory32, (u32)&write_memory32 };

cpu_alert_type write_io_register8 (u32 address, u32 value);
cpu_alert_type write_io_register16(u32 address, u32 value);
cpu_alert_type write_io_register32(u32 address, u32 value);

static const u32 rv_io_stores[4] = {
  (u32)&write_io_register8, (u32)&write_io_register16,
  (u32)&write_io_register32, (u32)&write_io_register32 };

/* t1 = load(op) from t0 */
#define rv_emit_load_t0(op)                                                   \
  switch (op) {                                                               \
    case RV_LD_U8:  rv_emit_lbu(reg_rv, reg_temp, 0); break;                  \
    case RV_LD_S8:  rv_emit_lb(reg_rv, reg_temp, 0); break;                   \
    case RV_LD_U16: rv_emit_lhu(reg_rv, reg_temp, 0); break;                  \
    case RV_LD_S16: rv_emit_lh(reg_rv, reg_temp, 0); break;                   \
    default:        rv_emit_lw(reg_rv, reg_temp, 0); break;                   \
  }                                                                           \

/* t0 = a0 & ((1 << bits) - 1) */
#define rv_emit_low_bits(rd, rs, bits)                                        \
  rv_emit_slli(rd, rs, 32 - (bits));                                          \
  rv_emit_srli(rd, rd, 32 - (bits))                                           \

/* t0 += base (a constant address) */
#define rv_emit_add_base(base)                                                \
  generate_load_imm(reg_rv, (u32)(base));                                     \
  rv_emit_add(reg_temp, reg_temp, reg_rv)                                     \

/* The slow C reader. a1 holds the PC for the open bus / BIOS checks, except
   for aligned loads (block transfers), which leave reg[REG_PC] alone. */
static u32 rv_emit_ld_slow(u8 **tr_ptr, unsigned op)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  if (op != RV_LD_A32)
    rv_emit_sw(reg_a1, reg_base, ReOff_RegPC);
  emit_c_call(rv_c_loads[op]);
  rv_emit_mv(reg_rv, rv_a0);
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* A direct load from base + (address & mask) */
static u32 rv_emit_ld_direct(u8 **tr_ptr, unsigned op, u32 base, unsigned bits)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  rv_emit_low_bits(reg_temp, reg_a0, bits);
  rv_emit_add_base(base);
  rv_emit_load_t0(op);
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* BIOS: only readable while running in it (a1 = PC), except aligned loads;
   read through memory_map_read[0], masked to 32 KB like upstream */
static u32 rv_emit_ld_bios(u8 **tr_ptr, unsigned op, u32 slow)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  if (op != RV_LD_A32) {
    u8 *ok;
    rv_emit_srli(reg_temp, reg_a1, 24);
    rv_emit_fwd_branch(rv_br_eq, reg_temp, reg_zero, ok);
    rv_emit_jump_abs(slow);
    rv_patch_fwd(ok, translation_ptr);
  }
  generate_load_imm(reg_rv, (u32)&memory_map_read[0]);
  rv_emit_lw(reg_rv, reg_rv, 0);
  rv_emit_low_bits(reg_temp, reg_a0, 15);
  rv_emit_add(reg_temp, reg_temp, reg_rv);
  rv_emit_load_t0(op);
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* I/O: 0x000-0x00F and 0x100-0x3FF directly, the rest of the 16 MB region
   through the slow reader */
static u32 rv_emit_ld_io(u8 **tr_ptr, unsigned op, u32 slow)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  u8 *direct1, *slow1, *direct2;
  rv_emit_low_bits(reg_temp, reg_a0, 24);
  rv_emit_sltiu(reg_rv, reg_temp, 0x10);
  rv_emit_fwd_branch(rv_br_ne, reg_rv, reg_zero, direct1);
  rv_emit_sltiu(reg_rv, reg_temp, 0x100);
  rv_emit_fwd_branch(rv_br_ne, reg_rv, reg_zero, slow1);
  rv_emit_sltiu(reg_rv, reg_temp, 0x400);
  rv_emit_fwd_branch(rv_br_ne, reg_rv, reg_zero, direct2);
  rv_patch_fwd(slow1, translation_ptr);
  rv_emit_jump_abs(slow);
  rv_patch_fwd(direct1, translation_ptr);
  rv_patch_fwd(direct2, translation_ptr);
  rv_emit_andi(reg_temp, reg_a0, 0x3FF);
  rv_emit_add_base(io_registers);
  rv_emit_load_t0(op);
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* VRAM and ROM: through memory_map_read's 32 KB pages (an unmapped ROM page
   goes to the slow reader, which pages it in) */
static u32 rv_emit_ld_rdmap(u8 **tr_ptr, unsigned op, u32 slow)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  u32 map = (u32)&memory_map_read[0];
  u8 *ok;
  rv_emit_srli(reg_temp, reg_a0, 15);
  rv_emit_slli(reg_temp, reg_temp, 2);
  rv_emit_lui(reg_rv, rv_hi20(map));
  rv_emit_add(reg_temp, reg_temp, reg_rv);
  rv_emit_lw(reg_rv, reg_temp, rv_lo12(map));
  rv_emit_fwd_branch(rv_br_ne, reg_rv, reg_zero, ok);
  rv_emit_jump_abs(slow);
  rv_patch_fwd(ok, translation_ptr);
  rv_emit_low_bits(reg_temp, reg_a0, 15);
  rv_emit_add(reg_temp, reg_temp, reg_rv);
  rv_emit_load_t0(op);
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* Dispatcher: the slow path for an address of 0x10000000 or above (and, for
   non-aligned loads, a misaligned one), else the region's handler */
static void rv_emit_dispatcher(u8 **tr_ptr, unsigned op, u32 slow, u32 mask)
{
  u8 *translation_ptr = *tr_ptr;
  u32 table = (u32)&rv_memop_table[op][0];
  u8 *ok;
  rv_memop_entry[op] = (u32)translation_ptr;
  rv_emit_srli(reg_temp, reg_a0, 28);
  if (mask) {
    rv_emit_andi(reg_rv, reg_a0, mask);
    rv_emit_or(reg_temp, reg_temp, reg_rv);
  }
  rv_emit_fwd_branch(rv_br_eq, reg_temp, reg_zero, ok);
  rv_emit_jump_abs(slow);
  rv_patch_fwd(ok, translation_ptr);
  rv_emit_srli(reg_temp, reg_a0, 24);
  rv_emit_slli(reg_temp, reg_temp, 2);
  rv_emit_lui(reg_rv, rv_hi20(table));
  rv_emit_add(reg_temp, reg_temp, reg_rv);
  rv_emit_lw(reg_temp, reg_temp, rv_lo12(table));
  rv_emit_jr(reg_temp);
  *tr_ptr = translation_ptr;
}

/* Stores (op RV_ST_*): the size index 0 (8), 1 (16), 2 (32), 3 (aligned 32) */
#define rv_st_size(op) ((op) - RV_ST_U8)

#define rv_emit_store_t0(size)                                                \
  switch (size) {                                                             \
    case 0:  rv_emit_sb(reg_a1, reg_temp, 0); break;                          \
    case 1:  rv_emit_sh(reg_a1, reg_temp, 0); break;                          \
    default: rv_emit_sw(reg_a1, reg_temp, 0); break;                          \
  }                                                                           \

/* The C writer (gamepak RTC, EEPROM, backup, 0x10000000+): no side effects
   to process, as upstream */
static u32 rv_emit_st_ext(u8 **tr_ptr, unsigned op)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  unsigned size = rv_st_size(op);
  if (op != RV_ST_A32)
    rv_emit_sw(reg_a2, reg_base, ReOff_RegPC);
  if (size == 0) {
    rv_emit_andi(reg_a1, reg_a1, 0xFF);
  } else if (size == 1) {
    rv_emit_low_bits(reg_a1, reg_a1, 16);
    emit_align_reg(reg_a0, 1);
  } else {
    emit_align_reg(reg_a0, 2);
  }
  emit_c_call(rv_c_stores[size]);
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

static u32 rv_emit_st_ignore(u8 **tr_ptr)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* EWRAM / IWRAM: store, then a tagged (translated) halfword sends us to the
   SMC flush; block transfers skip the check */
static u32 rv_emit_st_ram(u8 **tr_ptr, unsigned op, unsigned region)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  unsigned size = rv_st_size(op);
  unsigned realsize = size > 2 ? 2 : size;
  u32 data = (region == 2) ? (u32)ewram : (u32)iwram + 0x8000;
  u32 tags = (region == 2) ? (u32)ewram + 0x40000 : (u32)iwram;
  rv_emit_low_bits(reg_temp, reg_a0, (region == 2) ? 18 : 15);
  if (op != RV_ST_A32 && realsize)
    emit_align_reg(reg_temp, realsize);
  rv_emit_mv(reg_a0, reg_temp);
  rv_emit_add_base(data);
  rv_emit_store_t0(realsize);
  if (op != RV_ST_A32) {
    u8 *ok;
    rv_emit_mv(reg_temp, reg_a0);
    rv_emit_add_base(tags);
    if (realsize == 2)      rv_emit_lw(reg_rv, reg_temp, 0);
    else if (realsize == 1) rv_emit_lhu(reg_rv, reg_temp, 0);
    else                    rv_emit_lbu(reg_rv, reg_temp, 0);
    rv_emit_fwd_branch(rv_br_eq, reg_rv, reg_zero, ok);
    rv_emit_jump_abs((u32)rv_smc_write);
    rv_patch_fwd(ok, translation_ptr);
  }
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* I/O: the C register writers; side effects leave through the epilogue with
   reg[REG_PC] = a2 (block transfers ignore them, as upstream) */
static u32 rv_emit_st_io(u8 **tr_ptr, unsigned op)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  unsigned size = rv_st_size(op);
  if (op != RV_ST_A32)
    rv_emit_sw(reg_a2, reg_base, ReOff_RegPC);
  emit_c_call(rv_io_stores[size]);
  if (op != RV_ST_A32) {
    u8 *ok;
    rv_emit_fwd_branch(rv_br_eq, rv_a0, reg_zero, ok);
    rv_emit_jump_abs((u32)rv_write_io_epilogue);
    rv_patch_fwd(ok, translation_ptr);
  }
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* t1 = the RGB565 conversion of the BGR555 halfword(s) in a1; uses t0 */
#define rv_emit_palette_convert16()                                           \
  rv_emit_srli(reg_rv, reg_a1, 10);                                           \
  rv_emit_andi(reg_rv, reg_rv, 0x1F);       /* blue */                        \
  rv_emit_andi(reg_temp, reg_a1, 0x1F);                                       \
  rv_emit_slli(reg_temp, reg_temp, 11);     /* red */                         \
  rv_emit_or(reg_rv, reg_rv, reg_temp);                                       \
  rv_emit_andi(reg_temp, reg_a1, 0x3E0);                                      \
  rv_emit_slli(reg_temp, reg_temp, 1);      /* green */                       \
  rv_emit_or(reg_rv, reg_rv, reg_temp)                                        \

/* Palette: stored as is and converted (both halves for a word) */
static u32 rv_emit_st_palette(u8 **tr_ptr, unsigned op)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  unsigned size = rv_st_size(op);
  if (size == 0) {
    double_byte(reg_a1, reg_temp);
  }
  if (size < 2) {
    rv_emit_andi(reg_a0, reg_a0, 0x3FE);
    rv_emit_mv(reg_temp, reg_a0);
    rv_emit_add_base(palette_ram);
    rv_emit_sh(reg_a1, reg_temp, 0);
    rv_emit_palette_convert16();
    rv_emit_mv(reg_temp, reg_a0);
    generate_load_imm(reg_a0, (u32)palette_ram_converted);
    rv_emit_add(reg_temp, reg_temp, reg_a0);
    rv_emit_sh(reg_rv, reg_temp, 0);
  } else {
    rv_emit_andi(reg_a0, reg_a0, 0x3FC);
    rv_emit_mv(reg_temp, reg_a0);
    rv_emit_add_base(palette_ram);
    rv_emit_sw(reg_a1, reg_temp, 0);
    /* (v & 0x7C007C00) >> 10 | (v & 0x001F001F) << 11 | (v & 0x03E003E0) << 1 */
    generate_load_imm(reg_temp, 0x7C007C00);
    rv_emit_and(reg_rv, reg_a1, reg_temp);
    rv_emit_srli(reg_rv, reg_rv, 10);
    generate_load_imm(reg_temp, 0x001F001F);
    rv_emit_and(reg_temp, reg_a1, reg_temp);
    rv_emit_slli(reg_temp, reg_temp, 11);
    rv_emit_or(reg_rv, reg_rv, reg_temp);
    generate_load_imm(reg_temp, 0x03E003E0);
    rv_emit_and(reg_temp, reg_a1, reg_temp);
    rv_emit_slli(reg_temp, reg_temp, 1);
    rv_emit_or(reg_rv, reg_rv, reg_temp);
    rv_emit_mv(reg_temp, reg_a0);
    generate_load_imm(reg_a0, (u32)palette_ram_converted);
    rv_emit_add(reg_temp, reg_temp, reg_a0);
    rv_emit_sw(reg_rv, reg_temp, 0);
  }
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

/* VRAM (mirrored: the last 32 KB of each 128 KB map to the previous bank)
   and OAM: 16-bit buses, a byte is written doubled */
static u32 rv_emit_st_vram_oam(u8 **tr_ptr, unsigned op, unsigned region)
{
  u8 *translation_ptr = *tr_ptr;
  u32 entry = (u32)translation_ptr;
  unsigned size = rv_st_size(op);
  unsigned realsize = size == 0 ? 1 : (size > 2 ? 2 : size);
  if (size == 0) {
    double_byte(reg_a1, reg_temp);
  }
  if (region == 6) {
    u8 *low;
    rv_emit_low_bits(reg_temp, reg_a0, 17);
    emit_align_reg(reg_temp, realsize);
    generate_load_imm(reg_rv, 0x18000);
    rv_emit_fwd_branch(rv_br_ltu, reg_temp, reg_rv, low);
    generate_alu_imm(addi, add, reg_temp, reg_temp, -0x8000);
    rv_patch_fwd(low, translation_ptr);
    rv_emit_add_base(vram);
  } else {
    rv_emit_andi(reg_temp, reg_a0, 0x3FF);
    emit_align_reg(reg_temp, realsize);
    rv_emit_add_base(oam_ram);
  }
  rv_emit_store_t0(realsize);
  if (region == 7) {
    rv_emit_addi(reg_rv, reg_zero, 1);
    rv_emit_sw(reg_rv, reg_base, ReOff_OamUpd);
  }
  rv_emit_ret();
  *tr_ptr = translation_ptr;
  return entry;
}

void init_emitter(bool must_swap)
{
  static const u32 ldmask[6] = { 0, 0, 1, 1, 3, 0 };
  unsigned op, region;
  (void)must_swap;
  rom_cache_watermark = INITIAL_ROM_WATERMARK;
  u8 *translation_ptr = (u8 *)&rom_translation_cache[rom_cache_watermark];

  for (op = RV_LD_U8; op <= RV_LD_A32; op++) {
    u32 slow = rv_emit_ld_slow(&translation_ptr, op);
    for (region = 0; region < 16; region++)
      rv_memop_table[op][region] = slow;
    rv_memop_table[op][0] = rv_emit_ld_bios(&translation_ptr, op, slow);
    rv_memop_table[op][2] = rv_emit_ld_direct(&translation_ptr, op, (u32)ewram, 18);
    rv_memop_table[op][3] = rv_emit_ld_direct(&translation_ptr, op, (u32)iwram + 0x8000, 15);
    /* (block transfers fall back to the u32 slow reader, as upstream: an
       aligned load keeps its imprecise PC) */
    rv_memop_table[op][4] = rv_emit_ld_io(&translation_ptr, op, slow);
    rv_memop_table[op][5] = rv_emit_ld_direct(&translation_ptr, op, (u32)palette_ram, 10);
    rv_memop_table[op][7] = rv_emit_ld_direct(&translation_ptr, op, (u32)oam_ram, 10);
    {
      u32 rdmap = rv_emit_ld_rdmap(&translation_ptr, op, slow);
      rv_memop_table[op][6] = rdmap;
      for (region = 8; region <= 12; region++)
        rv_memop_table[op][region] = rdmap;
    }
    rv_emit_dispatcher(&translation_ptr, op, slow, ldmask[op]);
  }

  for (op = RV_ST_U8; op <= RV_ST_A32; op++) {
    u32 ext = rv_emit_st_ext(&translation_ptr, op);
    u32 ignore = rv_emit_st_ignore(&translation_ptr);
    for (region = 0; region < 16; region++)
      rv_memop_table[op][region] = ext;
    rv_memop_table[op][0] = ignore;
    rv_memop_table[op][1] = ignore;
    rv_memop_table[op][15] = ignore;
    rv_memop_table[op][2] = rv_emit_st_ram(&translation_ptr, op, 2);
    rv_memop_table[op][3] = rv_emit_st_ram(&translation_ptr, op, 3);
    rv_memop_table[op][4] = rv_emit_st_io(&translation_ptr, op);
    rv_memop_table[op][5] = rv_emit_st_palette(&translation_ptr, op);
    rv_memop_table[op][6] = rv_emit_st_vram_oam(&translation_ptr, op, 6);
    rv_memop_table[op][7] = rv_emit_st_vram_oam(&translation_ptr, op, 7);
    rv_emit_dispatcher(&translation_ptr, op, ext, 0);
  }

  /* Ensure ROM flushes do not wipe this area */
  rom_cache_watermark = (u32)(translation_ptr - rom_translation_cache);
  rom_cache_watermark = (rom_cache_watermark + 15) & ~15;

  init_bios_hooks();
}

u32 execute_arm_translate(u32 cycles) {
  return execute_arm_translate_internal(cycles, &reg[0]);
}

#endif
