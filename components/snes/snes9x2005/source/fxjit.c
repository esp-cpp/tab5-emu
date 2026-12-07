/* tab5-emu: the SuperFX (GSU) run from decoded blocks, compiled to RV32 code.
 *
 * The interpreter (fx_run) dispatches every instruction, the prefixes too
 * (TO / WITH / FROM / ALTn: a third of what Star Fox and Doom run), and
 * keeps the GSU's pipeline: the byte after the instruction is fetched into
 * PIPE before it runs. This decodes a block of instructions once -- from an
 * address in ROM and a prefix state, prefixes folded into the instructions
 * they prefix, up to the first that transfers control -- and runs it with
 * the state each instruction's handler would have had: R15 (its address +
 * 1), PIPE (the byte after it), the source / destination register and ALT1 /
 * ALT2 / B.
 *
 * On RISC-V (fxjit_rv.h) a block becomes a function: most instructions are
 * emitted as what their handlers do, the rest as calls to the handlers with
 * that state set; branches, LOOP, JMP and IWT R15 are emitted with their
 * delay slot (the byte after them, which runs before the target) and leave
 * for their target with the state the interpreter would have there. Exits
 * whose target is fixed are linked: the dispatcher, finding the block they
 * lead to, makes them jumps to its code. Elsewhere (and wherever a block
 * cannot be: code in the GSU's RAM, PIPE not the byte before R15) the
 * blocks run as a loop over the handlers, and what they leave out as
 * interpreter steps. The state is the interpreter's throughout, so the
 * result is too (checked frame by frame against the interpreter on the
 * SuperFX games, under QEMU for the RV32 code).
 *
 * Blocks are found by (program bank, address, prefix state) in a hash
 * table, chained; the pool they live in and their code are cleared when
 * either is full, and at a ROM's load (FxReset). ROM never changes while it
 * runs, so nothing else invalidates them. */
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "fxemu.h"
#include "fxinst.h"
#include "fxjit.h"

extern FxRegs_s GSU;

/* RV32: blocks become RV32 code (fxjit_rv.h: pointers are 32 bits) */
#if defined(__riscv) && __riscv_xlen == 32 && !defined(FXJ_NO_NATIVE)
#define FXJ_NATIVE 1
#endif

int fx_jit_enabled = 1;
uint32_t fx_jit_blocks, fx_jit_compiled;

#define FXJ_STATUS (FLG_ALT1 | FLG_ALT2 | FLG_B)
#define FXJ_MAX_INSNS 64

typedef struct
{
   void (*fn)(void); /* (NULL: PLOT / RPIX) */
   uint32_t r15;     /* R15 as the handler finds it: its address + 1 */
   uint16_t status;  /* ALT1 / ALT2 / B as the prefixes before it left them */
   uint8_t pipe;     /* PIPE as it finds it: the byte after it */
   uint8_t b2;       /* the byte after that (a 3-byte instruction's) */
   uint8_t s, d;     /* the source / destination register */
   uint8_t kind;     /* FXJ_* */
   uint8_t op, arg;  /* FXN_*, the N of its _rN / _iN (fxjit_rv.h) */
   uint8_t reg;      /* its register operand (0xff: none) */
} FxJitInsn;

enum
{
   FXJ_EXIT_NEXT, /* continues at `next` */
   FXJ_EXIT_JUMP, /* the last instruction transferred control: its delay slot */
   FXJ_EXIT_STOP
};

typedef struct FxJitBlock
{
   /* (native) the block as RV32 code (NULL: run_block's loop): returns the
    * exit it left by when that exit's target is fixed -- a stub the
    * dispatcher replaces with a jump to the target's code, `body` (after its
    * prologue) -- or NULL */
   uint32_t* (*code)(void);
   uint32_t* body;
   struct FxJitBlock* chain; /* the next block in its table slot */
   const uint8_t* bank;
   uint16_t addr, next;
   uint16_t state; /* the prefix state it starts in (state_of) */
   uint16_t n;
   uint8_t exit;
   /* (native builds) a branch, LOOP, JMP or IWT R15 last whose delay slot is
    * emitted with it (FXJ_DS_*): the delay slot is insn[n] (an instruction)
    * or a prefix; the state after it, `ds_state`; the branch's fixed target
    * and where it goes on if not taken (the delay slot's address + 1) */
   uint8_t ds;
   uint16_t ds_state;
   uint16_t target, fall;
   FxJitInsn insn[];
} FxJitBlock;

enum
{
   FXJ_DS_NONE,
   FXJ_DS_INSN,
   FXJ_DS_PREFIX
};

/* the prefix state -- ALT1 / ALT2 / B and the source / destination
 * registers -- as a block's key */
static uint32_t state_of(uint32_t status, uint32_t s, uint32_t d)
{
   return ((status & FLG_ALT1) ? 1 : 0) | ((status & FLG_ALT2) ? 2 : 0) | ((status & FLG_B) ? 4 : 0) | s << 4 | d << 8;
}
static uint32_t state_status(uint32_t st)
{
   return ((st & 1) ? FLG_ALT1 : 0) | ((st & 2) ? FLG_ALT2 : 0) | ((st & 4) ? FLG_B : 0);
}

#ifndef FXJ_TABLE_BITS
#define FXJ_TABLE_BITS 13
#endif
#ifndef FXJ_POOL_BYTES
#define FXJ_POOL_BYTES (512 * 1024)
#endif
typedef struct
{
   FxJitBlock* block; /* the first of the slot's blocks (chained) */
} FxJitSlot;
/* one allocation: the table, then the blocks (taken at the first block,
 * given back at fx_jit_free) */
static FxJitSlot* table;
static uint8_t* pool;
static size_t pool_used;

static void code_reset(void);
static void code_free(void);

void fx_jit_reset(void)
{
   if (table)
      memset(table, 0, sizeof(FxJitSlot) << FXJ_TABLE_BITS);
   pool_used = 0;
   code_reset();
}

static bool alloc_failed; /* the tables could not be allocated (not tried
                           * again until fx_jit_free) */

void fx_jit_free(void)
{
   fx_jit_blocks = fx_jit_compiled = 0;
   free(table);
   table = NULL;
   alloc_failed = false;
   pool = NULL;
   pool_used = 0;
   code_free();
}

static bool jit_alloc(void)
{
   if (table)
      return true;
   if (alloc_failed)
      return false;
   table = (FxJitSlot*)calloc(1, (sizeof(FxJitSlot) << FXJ_TABLE_BITS) + FXJ_POOL_BYTES);
   if (!table)
   {
      alloc_failed = true;
      return false;
   }
   pool = (uint8_t*)(table + (1 << FXJ_TABLE_BITS));
   pool_used = 0;
   return true;
}

static void* pool_alloc(size_t bytes)
{
   bytes = (bytes + 7) & ~(size_t)7;
   if (pool_used + bytes > FXJ_POOL_BYTES)
      fx_jit_reset(); /* (every block goes; they are decoded again as they run) */
   void* p = pool + pool_used;
   pool_used += bytes;
   return p;
}

static uint32_t slot(const uint8_t* bank, uint32_t addr, uint32_t state)
{
   /* (banks are 64 KB apart: their pointers' bits 16 and up tell them apart) */
   const uint32_t key = (addr | state << 16) ^ ((uint32_t)(uintptr_t)bank >> 16) * 0x10001u;
   return (key * 2654435761u) >> (32 - FXJ_TABLE_BITS);
}

/* the handler for the byte in PIPE, as the interpreter's loop runs it */
static void step(void)
{
   const uint32_t op = (uint32_t)PIPE;
   const FxJitOp* o;
   FETCHPIPE;
   o = &fx_jit_ops[(GSU.vStatusReg & 0x300) | op];
   if (o->fn)
      o->fn();
   else if (o->kind == FXJ_PLOT)
      (*GSU.pfPlot)();
   else
      (*GSU.pfRpix)();
}

/* ---- native code (RV32): blocks compiled into a code buffer the host gives,
 * executable (snes_host_fx_code_*); without one, run_block's loop ---- */
#ifdef FXJ_NATIVE
#ifndef FXJ_CODE_BYTES
#define FXJ_CODE_BYTES (1024 * 1024)
#endif
#include "fxjit_rv.h"
static uint32_t* code_buf;
static size_t code_used; /* (words) */
static bool code_tried, code_full;
static uint32_t* link_from; /* the fixed-target exit the last block left by */

static void native(FxJitBlock* b)
{
   if (!code_buf)
   {
      if (code_tried)
         return;
      code_tried = true;
      code_buf = (uint32_t*)snes_host_fx_code_alloc(FXJ_CODE_BYTES);
      if (!code_buf)
         return;
   }
   uint32_t* start = code_buf + code_used;
   uint32_t* end = code_buf + FXJ_CODE_BYTES / 4;
   if (!compile(b, start, end))
   {
      /* full: this one runs as calls; every block goes before the next is
       * decoded (fx_jit_run: not now, this one is in the pool) */
      code_full = true;
      return;
   }
   code_used = (size_t)(cp - code_buf);
   snes_host_fx_code_sync(start, (size_t)(cp - start) * 4);
   b->code = (uint32_t * (*)(void))(void*)start;
   b->body = body_start;
   fx_jit_compiled++;
}

/* the exit `from` (a stub the last block returned) jumps to `to`'s code from
 * now on: what the dispatcher found there is what it will find every time
 * (the target is fixed, blocks live until a reset, and a block leaves the
 * state a block's start needs: R15 / PIPE are written only at the end of a
 * chain, where they are read) */
static void link_exit(uint32_t* from, const FxJitBlock* to)
{
   const int32_t off = (int32_t)((uint8_t*)to->body - (uint8_t*)from);
   if (off < -(1 << 20) || off >= (1 << 20))
      return;
   *from = rv_jal(X0, off);
   snes_host_fx_code_sync(from, 4);
}
#endif

static void code_reset(void)
{
#ifdef FXJ_NATIVE
   code_used = 0;
   code_full = false;
   link_from = NULL;
#endif
}

static void code_free(void)
{
#ifdef FXJ_NATIVE
   if (code_buf)
      snes_host_fx_code_free(code_buf);
   code_buf = NULL;
   code_used = 0;
   code_tried = false;
#endif
}

#ifdef FXJ_NATIVE
/* the delay slot at a, run in the prefix state (status, s, d) the control
 * transfer left: an instruction of one byte that touches neither R15 nor
 * control (insn[n]; it runs with R15 / PIPE the target's, which the native
 * code sets for the handlers that read them), or a prefix (the state it
 * leaves); FXJ_DS_NONE: anything else (the C delay_slot runs it) */
static uint8_t decode_ds(const uint8_t* bank, uint32_t a, uint32_t status, uint32_t s, uint32_t d, FxJitInsn* r,
                         uint16_t* ds_state)
{
   const FxJitOp* o = &fx_jit_ops[(status & 0x300) | bank[a]];
   switch (o->kind)
   {
   case FXJ_TO:
      if (!(status & FLG_B))
      {
         *ds_state = (uint16_t)state_of(status, s, o->reg);
         return FXJ_DS_PREFIX;
      }
      break;
   case FXJ_FROM:
      if (!(status & FLG_B))
      {
         *ds_state = (uint16_t)state_of(status, o->reg, d);
         return FXJ_DS_PREFIX;
      }
      break;
   case FXJ_WITH:
      *ds_state = (uint16_t)state_of(status | FLG_B, o->reg, o->reg);
      return FXJ_DS_PREFIX;
   case FXJ_ALT1:
      *ds_state = (uint16_t)state_of((status | FLG_ALT1) & ~FLG_B, s, d);
      return FXJ_DS_PREFIX;
   case FXJ_ALT2:
      *ds_state = (uint16_t)state_of((status | FLG_ALT2) & ~FLG_B, s, d);
      return FXJ_DS_PREFIX;
   case FXJ_ALT3:
      *ds_state = (uint16_t)state_of((status | FLG_ALT1 | FLG_ALT2) & ~FLG_B, s, d);
      return FXJ_DS_PREFIX;
   case FXJ_NORMAL:
   case FXJ_PLOT:
   case FXJ_RPIX:
      break;
   default:
      return FXJ_DS_NONE;
   }
   if (o->len != 1 || o->reg == 15 || s == 15 || d == 15)
      return FXJ_DS_NONE;
   r->fn = o->fn;
   r->r15 = a + 1; /* (the target's, as it runs: set where it is emitted) */
   r->status = (uint16_t)status;
   r->pipe = bank[a + 1];
   r->b2 = bank[a + 2];
   r->s = (uint8_t)s;
   r->d = (uint8_t)d;
   r->kind = o->kind;
   r->op = o->op;
   r->arg = o->arg;
   r->reg = o->reg;
   *ds_state = 0; /* (CLRFLAGS) */
   return FXJ_DS_INSN;
}
#endif

/* decodes the instructions from addr in the prefix state `state`; NULL if
 * there are none to decode (prefixes up to the end of the bank) */
static FxJitBlock* decode(const uint8_t* bank, uint32_t addr, uint32_t state)
{
   FxJitInsn insn[FXJ_MAX_INSNS + 1];
   uint32_t a = addr, after = addr; /* (after: the end of the last instruction) */
   uint32_t status = state_status(state), s = (state >> 4) & 15, d = (state >> 8) & 15, n = 0;
   uint8_t exit = FXJ_EXIT_NEXT;
   uint8_t ds = FXJ_DS_NONE;
   uint16_t ds_state = 0;
   uint32_t target = 0, fall = 0;
   while (n < FXJ_MAX_INSNS)
   {
      /* (all its bytes and the one after it in the bank, which the
       * interpreter would fetch as R15 reaches it) */
      if (a + 3 > 0xffff)
         break;
      const FxJitOp* o = &fx_jit_ops[(status & 0x300) | bank[a]];
      switch (o->kind)
      {
      case FXJ_TO:
         if (!(status & FLG_B))
         {
            d = o->reg;
            a++;
            continue;
         }
         break; /* (MOVE) */
      case FXJ_FROM:
         if (!(status & FLG_B))
         {
            s = o->reg;
            a++;
            continue;
         }
         break; /* (MOVES) */
      case FXJ_WITH:
         status |= FLG_B;
         s = d = o->reg;
         a++;
         continue;
      case FXJ_ALT1:
         status = (status | FLG_ALT1) & ~FLG_B;
         a++;
         continue;
      case FXJ_ALT2:
         status = (status | FLG_ALT2) & ~FLG_B;
         a++;
         continue;
      case FXJ_ALT3:
         status = (status | FLG_ALT1 | FLG_ALT2) & ~FLG_B;
         a++;
         continue;
      default:
         break;
      }
      FxJitInsn* r = &insn[n++];
      r->fn = o->fn;
      r->r15 = a + 1;
      r->status = (uint16_t)status;
      r->pipe = bank[a + 1];
      r->b2 = bank[a + 2];
      r->s = (uint8_t)s;
      r->d = (uint8_t)d;
      r->kind = o->kind;
      r->op = o->op;
      r->arg = o->arg;
      r->reg = o->reg;
      a += o->len;
      after = a;
      if (o->kind == FXJ_STOP)
      {
         exit = FXJ_EXIT_STOP;
         break;
      }
      /* control transfers, and anything that may write R15 (whose next
       * instruction is then the pipe's) */
      if (o->kind == FXJ_BRANCH || o->kind == FXJ_JUMP || s == 15 || d == 15 || o->reg == 15)
      {
         exit = FXJ_EXIT_JUMP;
#ifdef FXJ_NATIVE
         /* the ones the native back end emits with their delay slot (the
          * byte at a): branches (which keep the prefix state; their target
          * fixed), LOOP and JMP (which clear it; theirs in R13 / the
          * register) and IWT R15 (fixed) */
         const bool br = o->op >= FXN_BRA && o->op <= FXN_BVS;
         const bool iwt15 = o->op == FXN_IWT && o->reg == 15;
         if ((br || iwt15 || o->op == FXN_LOOP || o->op == FXN_JMP) && s != 15 && d != 15 && a + 3 <= 0xffff)
         {
            const uint32_t t = br ? (r->r15 + 1) + (uint32_t)(int32_t)(int8_t)r->pipe
                                  : iwt15 ? (uint32_t)r->pipe | (uint32_t)r->b2 << 8 : 0;
            if (t <= 0xfffc)
            {
               ds = br ? decode_ds(bank, a, status, s, d, &insn[n], &ds_state) : decode_ds(bank, a, 0, 0, 0, &insn[n], &ds_state);
               target = t;
               fall = a + 1;
            }
         }
#endif
         break;
      }
      status = 0; /* (CLRFLAGS) */
      s = d = 0;
   }
   if (!n)
      return NULL;
   const uint32_t ninsn = n + (ds == FXJ_DS_INSN);
   FxJitBlock* b = (FxJitBlock*)pool_alloc(sizeof(FxJitBlock) + ninsn * sizeof(FxJitInsn));
   b->bank = bank;
   b->addr = (uint16_t)addr;
   b->next = (uint16_t)after; /* (a cut block: the prefixes after its last instruction are decoded again there) */
   b->state = (uint16_t)state;
   b->n = (uint16_t)n;
   b->exit = exit;
   b->ds = ds;
   b->ds_state = ds_state;
   b->target = (uint16_t)target;
   b->fall = (uint16_t)fall;
   memcpy(b->insn, insn, ninsn * sizeof(FxJitInsn));
   b->code = NULL;
   b->body = NULL;
   fx_jit_blocks++;
#ifdef FXJ_NATIVE
   native(b);
#endif
   return b;
}

/* runs b; returns the exit stub it left by (native, fixed target) or NULL */
static uint32_t* run_block(const FxJitBlock* b)
{
#ifdef FXJ_NATIVE
   if (b->code)
      return b->code();
#endif
   const FxJitInsn* r = b->insn;
   const FxJitInsn* end = r + b->n;
   for (; r < end; r++)
   {
      R15 = r->r15;
      PIPE = r->pipe;
      GSU.pvSreg = &GSU.avReg[r->s];
      GSU.pvDreg = &GSU.avReg[r->d];
      GSU.vStatusReg = (GSU.vStatusReg & ~FXJ_STATUS) | r->status;
      if (r->fn)
         r->fn();
      else if (r->kind == FXJ_PLOT)
         (*GSU.pfPlot)();
      else
         (*GSU.pfRpix)();
   }
   switch (b->exit)
   {
   case FXJ_EXIT_NEXT:
      /* as after any instruction: R15 one past the next, which is in PIPE */
      R15 = (uint32_t)b->next + 1;
      PIPE = b->bank[b->next];
      break;
   case FXJ_EXIT_JUMP:
      if (TF(G))
         step();
      break;
   default:
      break;
   }
   return NULL;
}

bool fx_jit_run(void)
{
   if (!jit_alloc())
      return false; /* (fx_run's switch runs it) */
#ifdef FXJ_NATIVE
   link_from = NULL; /* (R15 is the SNES's now) */
#endif
   while (TF(G))
   {
      const uint32_t r15 = R15;
      const uint8_t* bank = GSU.pvPrgBank;
      /* a block's start: the interpreter's state before an instruction at
       * R15 - 1 in ROM (in any prefix state) */
      const uint32_t sr = (uint32_t)(GSU.pvSreg - GSU.avReg), dr = (uint32_t)(GSU.pvDreg - GSU.avReg);
      if (r15 - 1 < 0xfffd && sr < 16 && dr < 16 && PIPE == bank[r15 - 1] &&
          !(bank >= GSU.pvRam && bank < GSU.pvRam + GSU.nRamBanks * 65536))
      {
         const uint32_t state = state_of(GSU.vStatusReg, sr, dr);
         const uint32_t i = slot(bank, r15 - 1, state);
         FxJitBlock* b = table[i].block;
         while (b && (b->bank != bank || b->addr != r15 - 1 || b->state != state))
            b = b->chain;
         if (!b)
         {
#ifdef FXJ_NATIVE
            if (code_full)
               fx_jit_reset(); /* (the slot is empty then too) */
#endif
            b = decode(bank, r15 - 1, state);
            if (b)
            {
               /* (decoding can have emptied the table: the slot read again) */
               b->chain = table[i].block;
               table[i].block = b;
            }
         }
         if (b)
         {
#ifdef FXJ_NATIVE
            if (link_from && b->code)
               link_exit(link_from, b);
            link_from = run_block(b);
#else
            run_block(b);
#endif
            continue;
         }
      }
#ifdef FXJ_NATIVE
      link_from = NULL;
#endif
      step();
   }
   return true;
}
