/* tab5-emu: the SuperFX (GSU) run from decoded blocks (fxjit.c) */
#ifndef FXJIT_H
#define FXJIT_H

#include <stdbool.h>
#include <stdint.h>

/* what an (ALT bits << 8 | opcode) is, for the block decoder */
enum
{
   FXJ_NORMAL, /* one instruction, R15 + its length after it (unless it writes R15) */
   FXJ_TO,     /* prefixes (TO / FROM with B set: MOVE / MOVES, instructions) */
   FXJ_WITH,
   FXJ_FROM,
   FXJ_ALT1,
   FXJ_ALT2,
   FXJ_ALT3,
   FXJ_BRANCH, /* branches, jumps: what follows runs before the target (the pipe) */
   FXJ_JUMP,
   FXJ_STOP,
   FXJ_PLOT, /* GSU.pfPlot / pfRpix (they follow the screen mode) */
   FXJ_RPIX
};

/* what the native back end emits (fxjit_rv.h): the handler's family, or a
 * call to the handler */
enum
{
   FXN_CALL, FXN_NOP,
   FXN_ADD, FXN_ADDI, FXN_ADC, FXN_ADCI, FXN_SUB, FXN_SUBI, FXN_SBC, FXN_CMP,
   FXN_AND, FXN_ANDI, FXN_BIC, FXN_BICI, FXN_OR, FXN_ORI, FXN_XOR, FXN_XORI,
   FXN_MULT, FXN_MULTI, FXN_UMULT, FXN_UMULTI, FXN_FMULT, FXN_LMULT,
   FXN_INC, FXN_DEC, FXN_IBT, FXN_IWT, FXN_LM, FXN_SM, FXN_LMS, FXN_SMS,
   FXN_LDW, FXN_LDB, FXN_STW, FXN_STB, FXN_SBK, FXN_MOVE, FXN_MOVES, FXN_LINK,
   FXN_GETB, FXN_GETBH, FXN_GETBL, FXN_GETBS,
   FXN_LSR, FXN_ASR, FXN_ROL, FXN_ROR, FXN_DIV2, FXN_LOB, FXN_HIB, FXN_SWAP,
   FXN_SEX, FXN_NOT, FXN_MERGE,
   /* (control: branched natively with their delay slot, fxjit_rv.h) */
   FXN_BRA, FXN_BGE, FXN_BLT, FXN_BNE, FXN_BEQ, FXN_BPL, FXN_BMI, FXN_BCC, FXN_BCS,
   FXN_BVC, FXN_BVS, FXN_LOOP, FXN_JMP
};

typedef struct
{
   void (*fn)(void); /* the interpreter's handler (NULL: PLOT / RPIX) */
   uint8_t kind;     /* FXJ_* */
   uint8_t len;      /* bytes */
   uint8_t reg;      /* its register operand (0xff: none) */
   uint8_t op;       /* FXN_* */
   uint8_t arg;      /* the N of its _rN / _iN */
} FxJitOp;

extern const FxJitOp fx_jit_ops[1024]; /* (fxinst.c, fx_jit_ops.h) */

/* runs the GSU until it stops (fx_run without an instruction limit), from
 * decoded blocks where it can, the interpreter's handlers otherwise; false
 * (nothing run) without memory for its tables: fx_run's switch runs it */
bool fx_jit_run(void);
/* forget the decoded blocks (a ROM loaded) / give their memory back (the
 * game ends) */
void fx_jit_reset(void);
void fx_jit_free(void);
/* 0: the interpreter only (a test switch) */
extern int fx_jit_enabled;
/* blocks decoded, and compiled to RV32 code, since the game started */
extern uint32_t fx_jit_blocks, fx_jit_compiled;

/* the host's executable memory for the blocks' RV32 code (RISC-V builds):
 * NULL if there is none (the blocks run as a loop over the handlers then);
 * written code made executable (data cache written back, instruction caches
 * invalidated) */
#include <stddef.h>
void* snes_host_fx_code_alloc(size_t bytes);
void snes_host_fx_code_free(void* p);
void snes_host_fx_code_sync(void* p, size_t bytes);

#endif
