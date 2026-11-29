# gameplaySP
#
# Copyright (C) 2006 Exophase <exophase@gmail.com>
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License as
# published by the Free Software Foundation; either version 2 of
# the License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, write to the Free Software
# Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

# RV32 runtime stubs for the RISC-V dynarec (a port of mips/mips_stub.S).
#
# Register layout (see riscv_emit.h):
#   s0  ARM machine state pointer (&reg[0])    s1  cycle counter
#   s2  block PC                               s3..s6  N, Z, C, V flags
#   guest r0-r4: a3-a7   r5-r9: s7-s11   r10 t3  r11 t4  r12 t2
#   r13 t5  r14 t6
#   t0 temp, t1 result/temp, a0..a2 arguments
# gp and tp are left alone. s0-s11 survive C calls; the guest registers in
# a/t registers do not, so they go to reg[] (and come back from it: C may
# change them) around every C call.

#include "../gpsp_config.h"

.equ REG_PC,              (15 * 4)
.equ REG_CPSR,            (16 * 4)
.equ CPU_MODE,            (17 * 4)
.equ CPU_HALT_STATE,      (18 * 4)
.equ REG_BUS_VALUE,       (19 * 4)
.equ REG_SAVE,            (26 * 4)
.equ REG_SAVE2,           (27 * 4)
.equ REG_SAVE3,           (28 * 4)

.equ CPU_ALERT_HALT,      (1 << 0)
.equ CPU_ALERT_SMC,       (1 << 1)
.equ CPU_ALERT_IRQ,       (1 << 2)

.equ SUPERVISOR_MODE,     0x13
# reg_mode[MODE_SUPERVISOR & 0xF][6] and spsr[MODE_SUPERVISOR & 0xF]
.equ SUPERVISOR_LR_OFF,   ((3 * 7 * 4) + (6 * 4))
.equ SUPERVISOR_SPSR_OFF, (3 * 4)

#define defsymbl(symbol) \
  .align 2;              \
  .type symbol, %function; \
  .global symbol;        \
symbol:

  .option norvc
  .text

# CPSR with the flags folded in, in t1 (also stored); clobbers t0
.macro collapse_flags
  lw t1, REG_CPSR(s0)
  andi t1, t1, 0xFF
  slli t0, s3, 31
  or t1, t1, t0
  slli t0, s4, 30
  or t1, t1, t0
  slli t0, s5, 29
  or t1, t1, t0
  slli t0, s6, 28
  or t1, t1, t0
  sw t1, REG_CPSR(s0)
.endm

# flags from the CPSR in t0 (t0 is kept)
.macro extract_flags_body
  srli s3, t0, 31
  srli s4, t0, 30
  andi s4, s4, 1
  srli s5, t0, 29
  andi s5, s5, 1
  srli s6, t0, 28
  andi s6, s6, 1
.endm

.macro extract_flags
  lw t0, REG_CPSR(s0)
  extract_flags_body
.endm

.macro save_registers
  sw a3,  (0 * 4)(s0)
  sw a4,  (1 * 4)(s0)
  sw a5,  (2 * 4)(s0)
  sw a6,  (3 * 4)(s0)
  sw a7,  (4 * 4)(s0)
  sw s7,  (5 * 4)(s0)
  sw s8,  (6 * 4)(s0)
  sw s9,  (7 * 4)(s0)
  sw s10, (8 * 4)(s0)
  sw s11, (9 * 4)(s0)
  sw t3,  (10 * 4)(s0)
  sw t4,  (11 * 4)(s0)
  sw t2,  (12 * 4)(s0)
  sw t5,  (13 * 4)(s0)
  sw t6,  (14 * 4)(s0)
.endm

.macro restore_registers
  lw a3,  (0 * 4)(s0)
  lw a4,  (1 * 4)(s0)
  lw a5,  (2 * 4)(s0)
  lw a6,  (3 * 4)(s0)
  lw a7,  (4 * 4)(s0)
  lw s7,  (5 * 4)(s0)
  lw s8,  (6 * 4)(s0)
  lw s9,  (7 * 4)(s0)
  lw s10, (8 * 4)(s0)
  lw s11, (9 * 4)(s0)
  lw t3,  (10 * 4)(s0)
  lw t4,  (11 * 4)(s0)
  lw t2,  (12 * 4)(s0)
  lw t5,  (13 * 4)(s0)
  lw t6,  (14 * 4)(s0)
.endm

# new cycle count from update_gba's result (a0)
.macro update_cycles
  li t0, 0x7FFF
  and s1, a0, t0
.endm


# Called when the cycle counter runs out (checked at every branch).
# a0: the next PC. Returns to the caller unless the PC changed (an IRQ).
defsymbl(rv_update_gba)
  sw a0, REG_PC(s0)
  sw ra, REG_SAVE2(s0)
  collapse_flags
  save_registers
  mv a0, s1                       # remaining cycles
  call update_gba
  bltz a0, return_to_main         # bit 31: a frame is complete
  update_cycles
  slli t0, a0, 1                  # bit 30: the PC changed
  bltz t0, lookup_pc
  lw ra, REG_SAVE2(s0)
  restore_registers
  ret


# Processes cheats whenever we hit the master PC
defsymbl(rv_cheat_hook)
  sw ra, REG_SAVE2(s0)
  save_registers
  call process_cheats
  lw ra, REG_SAVE2(s0)
  restore_registers
  ret


# Back to C (execute_arm_translate_internal's caller), a0 = update_gba's
# result. The guest registers are already in reg[].
return_to_main:
  lw ra,  (12 * 4)(sp)
  lw s0,  (0 * 4)(sp)
  lw s1,  (1 * 4)(sp)
  lw s2,  (2 * 4)(sp)
  lw s3,  (3 * 4)(sp)
  lw s4,  (4 * 4)(sp)
  lw s5,  (5 * 4)(sp)
  lw s6,  (6 * 4)(sp)
  lw s7,  (7 * 4)(sp)
  lw s8,  (8 * 4)(sp)
  lw s9,  (9 * 4)(sp)
  lw s10, (10 * 4)(sp)
  lw s11, (11 * 4)(sp)
  addi sp, sp, 64
  ret


# Indirect branches, a0: the GBA address to branch to
defsymbl(rv_indirect_branch_arm)
  save_registers
  call block_lookup_address_arm
  restore_registers
  jr a0

defsymbl(rv_indirect_branch_thumb)
  save_registers
  call block_lookup_address_thumb
  restore_registers
  jr a0

defsymbl(rv_indirect_branch_dual)
  save_registers
  call block_lookup_address_dual
  restore_registers
  jr a0


# Mutable VRAM code runs on the interpreter. a0: the exact guest PC.
defsymbl(execute_vram_arm)
  sw a0, REG_PC(s0)
  collapse_flags                  # CPSR in t1
  andi t1, t1, ~0x20              # ARM mode
  sw t1, REG_CPSR(s0)
  j execute_vram_common

defsymbl(execute_vram_thumb)
  sw a0, REG_PC(s0)
  collapse_flags
  ori t1, t1, 0x20                # Thumb mode
  sw t1, REG_CPSR(s0)

execute_vram_common:
  save_registers
  mv a0, s1
  call execute_arm_vram
  bltz a0, return_to_main
  update_cycles
  j lookup_pc


# I/O writes with side effects: a0 = the alerts, reg[REG_PC] = the PC to
# resume at. Does not return to the caller.
defsymbl(rv_write_io_epilogue)
  mv s2, a0                       # (s2, the block PC, is dead: we leave)
  collapse_flags

  andi t0, s2, CPU_ALERT_SMC
  beqz t0, 1f
  call flush_translation_cache_ram
1:
  andi t0, s2, CPU_ALERT_IRQ
  beqz t0, 2f
  call check_and_raise_interrupts
2:
  andi t0, s2, CPU_ALERT_HALT
  beqz t0, lookup_pc
  # falls through to cpu_sleep_loop: wait for the CPU to wake up

cpu_sleep_loop:
  mv a0, s1
  call update_gba
  bltz a0, return_to_main         # a frame is complete
  # no frame completed: the CPU is active again
  update_cycles

lookup_pc:
  extract_flags                   # t0 = CPSR
lookup_pc_noflags:
  andi t0, t0, 0x20
  lw a0, REG_PC(s0)
  beqz t0, 1f
  call block_lookup_address_thumb
  restore_registers
  jr a0
1:
  call block_lookup_address_arm
  restore_registers
  jr a0


# A store hit translated code. a2: the PC to resume at.
defsymbl(rv_smc_write)
  sw a2, REG_PC(s0)
  save_registers
  call flush_translation_cache_ram
  lw t0, REG_CPSR(s0)
  j lookup_pc_noflags


# The current CPSR, in t1
defsymbl(execute_read_cpsr)
  collapse_flags
  ret

# The current SPSR, in t1
defsymbl(execute_read_spsr)
  lw t0, CPU_MODE(s0)
  andi t0, t0, 0xF
  slli t0, t0, 2
  la t1, spsr
  add t1, t1, t0
  lw t1, 0(t1)
  ret


# Switch into SWI, a0: the next PC
defsymbl(execute_swi)
  sw ra, REG_SAVE3(s0)
  la t0, reg_mode
  sw a0, SUPERVISOR_LR_OFF(t0)    # the next PC in the supervisor's LR
  collapse_flags                  # CPSR in t1
  la t0, spsr
  sw t1, SUPERVISOR_SPSR_OFF(t0)  # into the supervisor's SPSR
  srli t1, t1, 6                  # clear the bottom 6 bits
  slli t1, t1, 6
  ori t1, t1, (0x13 | 0x80)       # supervisor mode, IRQs off
  sw t1, REG_CPSR(s0)
  save_registers
  li a0, SUPERVISOR_MODE
  call set_cpu_mode
  lw ra, REG_SAVE3(s0)
  restore_registers
  li t1, 0xe3a02004               # the open bus value after a SWI
  sw t1, REG_BUS_VALUE(s0)
  ret


# a0: the PC to restore to; returns the new one in a0
defsymbl(execute_spsr_restore)
  lw t0, CPU_MODE(s0)
  andi t0, t0, 0xF                # privilege bits off
  beqz t0, no_spsr_restore        # user / system: nothing to restore
  slli t0, t0, 2
  la t1, spsr
  add t1, t1, t0
  lw t0, 0(t1)                    # spsr[cpu_mode]
  sw t0, REG_CPSR(s0)             # cpsr = spsr[cpu_mode]
  extract_flags_body
  sw ra, REG_SAVE3(s0)
  save_registers
  call execute_spsr_restore_body
  restore_registers
  lw ra, REG_SAVE3(s0)
no_spsr_restore:
  ret


# a0: the new CPSR, a1: the current PC
# [ra]: the store mask (user), [ra + 4]: the store mask (privileged)
defsymbl(execute_store_cpsr)
  lw t0, CPU_MODE(s0)
  andi t0, t0, 0x10               # the privilege bit
  srli t0, t0, 2                  # 0 or 4
  add t0, t0, ra
  lw t0, 0(t0)                    # the mask
  addi ra, ra, 8                  # the real return address

  and t1, a0, t0                  # new & mask
  lw a2, REG_CPSR(s0)
  xori a0, t0, -1                 # ~mask
  and a2, a2, a0                  # cpsr & ~mask
  or t1, t1, a2                   # the new CPSR
  sw t1, REG_CPSR(s0)
  mv a2, t0
  mv t0, t1
  extract_flags_body

  andi a2, a2, 0xFF               # did we overwrite the mode?
  bnez a2, 1f
  ret

1:
  sw ra, REG_SAVE3(s0)
  save_registers
  mv a0, t1                       # the new CPSR (a1 is still the PC)
  call execute_store_cpsr_body
  bnez a0, 2f                     # an IRQ: a new PC
  restore_registers
  lw ra, REG_SAVE3(s0)
  ret

2:
  call block_lookup_address_arm   # a0: the GBA address
  restore_registers
  jr a0


# a0: the new SPSR, a1: the store mask
defsymbl(execute_store_spsr)
  lw t0, CPU_MODE(s0)
  andi t0, t0, 0xF
  slli t0, t0, 2
  la t1, spsr
  add t0, t0, t1
  lw t1, 0(t0)                    # spsr[cpu_mode]
  and a0, a0, a1                  # new & mask
  xori a1, a1, -1
  and t1, t1, a1                  # spsr & ~mask
  or a0, a0, t1
  sw a0, 0(t0)
  ret


# a0: the cycle count, a1: &reg[0]. Returns update_gba's result once a
# frame is complete.
defsymbl(execute_arm_translate_internal)
  addi sp, sp, -64
  sw s0,  (0 * 4)(sp)
  sw s1,  (1 * 4)(sp)
  sw s2,  (2 * 4)(sp)
  sw s3,  (3 * 4)(sp)
  sw s4,  (4 * 4)(sp)
  sw s5,  (5 * 4)(sp)
  sw s6,  (6 * 4)(sp)
  sw s7,  (7 * 4)(sp)
  sw s8,  (8 * 4)(sp)
  sw s9,  (9 * 4)(sp)
  sw s10, (10 * 4)(sp)
  sw s11, (11 * 4)(sp)
  sw ra,  (12 * 4)(sp)

  mv s0, a1
  mv s1, a0                       # the cycle counter

  extract_flags

  # the CPU might be halted: do not wake it up
  lw t0, CPU_HALT_STATE(s0)
  bnez t0, cpu_sleep_loop

  lw t0, REG_CPSR(s0)
  j lookup_pc_noflags

#if defined(__linux__) && defined(__ELF__)
  .section .note.GNU-stack,"",%progbits
#endif
