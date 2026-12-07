/* tab5-emu: the SuperFX blocks (fxjit.c) as RV32 code.
 *
 * A block becomes a C-callable function (s0 = &GSU; the GSU's registers
 * and flags stay in GSU, which is in internal RAM). Each instruction the
 * decoder found is either emitted as what its handler does -- the same C
 * expression, the same fields written, R14's ROM buffer reloaded where the
 * handler does -- or, for the rest (and anything that reads or writes R15),
 * as a call to the handler with the state it expects, as fxjit.c's C
 * executor does. Emitted instructions leave R15, PIPE and the prefix state
 * alone: nothing they do reads them, a call sets them before the handler
 * runs (its CLRFLAGS puts the prefix state back), and the block's exit sets
 * them as the interpreter would have them.
 *
 * A branch, LOOP, JMP or IWT R15 at a block's end is emitted with its delay
 * slot on each path (the slot runs with R15 / PIPE the target's, as in the
 * interpreter; a prefix there is the state the target starts in). An exit
 * to a fixed target returns its own address (auipc a0, 0), which fxjit.c's
 * link_exit() replaces with a jump to the target block's code, past its
 * prologue; other exits return 0. Included by fxjit.c (RISC-V builds). */

/* ---- the encoder (RV32IM) ---- */
enum { X0 = 0, RA = 1, SP = 2, T0 = 5, T1 = 6, T2 = 7, S0 = 8, A0 = 10, A1 = 11, A2 = 12, A3 = 13, T3 = 28, T4 = 29, T5 = 30, T6 = 31 };

static uint32_t* cp; /* where the next instruction goes */

#define RV_R(f7, rs2, rs1, f3, rd, op) \
   ((uint32_t)(f7) << 25 | (uint32_t)(rs2) << 20 | (uint32_t)(rs1) << 15 | (uint32_t)(f3) << 12 | (uint32_t)(rd) << 7 | (op))
#define RV_I(imm, rs1, f3, rd, op) \
   (((uint32_t)(imm) & 0xfff) << 20 | (uint32_t)(rs1) << 15 | (uint32_t)(f3) << 12 | (uint32_t)(rd) << 7 | (op))
#define RV_S(imm, rs2, rs1, f3) \
   ((((uint32_t)(imm) >> 5) & 0x7f) << 25 | (uint32_t)(rs2) << 20 | (uint32_t)(rs1) << 15 | (uint32_t)(f3) << 12 | \
    ((uint32_t)(imm) & 0x1f) << 7 | 0x23)

static void emit(uint32_t i) { *cp++ = i; }
static void add(int rd, int a, int b) { emit(RV_R(0, b, a, 0, rd, 0x33)); }
static void sub(int rd, int a, int b) { emit(RV_R(0x20, b, a, 0, rd, 0x33)); }
static void slt(int rd, int a, int b) { emit(RV_R(0, b, a, 2, rd, 0x33)); }
static void sltu(int rd, int a, int b) { emit(RV_R(0, b, a, 3, rd, 0x33)); }
static void xor_(int rd, int a, int b) { emit(RV_R(0, b, a, 4, rd, 0x33)); }
static void or_(int rd, int a, int b) { emit(RV_R(0, b, a, 6, rd, 0x33)); }
static void and_(int rd, int a, int b) { emit(RV_R(0, b, a, 7, rd, 0x33)); }
static void mul(int rd, int a, int b) { emit(RV_R(1, b, a, 0, rd, 0x33)); }
static void addi(int rd, int a, int32_t imm) { emit(RV_I(imm, a, 0, rd, 0x13)); }
static void sltiu(int rd, int a, int32_t imm) { emit(RV_I(imm, a, 3, rd, 0x13)); }
static void xori(int rd, int a, int32_t imm) { emit(RV_I(imm, a, 4, rd, 0x13)); }
static void ori(int rd, int a, int32_t imm) { emit(RV_I(imm, a, 6, rd, 0x13)); }
static void andi(int rd, int a, int32_t imm) { emit(RV_I(imm, a, 7, rd, 0x13)); }
static void slli(int rd, int a, int sh) { emit(RV_I(sh & 31, a, 1, rd, 0x13)); }
static void srli(int rd, int a, int sh) { emit(RV_I(sh & 31, a, 5, rd, 0x13)); }
static void srai(int rd, int a, int sh) { emit(RV_I(0x400 | (sh & 31), a, 5, rd, 0x13)); }
static void lw(int rd, int base, int32_t off) { emit(RV_I(off, base, 2, rd, 0x03)); }
static void lbu(int rd, int base, int32_t off) { emit(RV_I(off, base, 4, rd, 0x03)); }
static void sw(int rs, int base, int32_t off) { emit(RV_S(off, rs, base, 2)); }
static void sb(int rs, int base, int32_t off) { emit(RV_S(off, rs, base, 0)); }
static void lui(int rd, uint32_t imm20) { emit((imm20 & 0xfffff) << 12 | (uint32_t)rd << 7 | 0x37); }
static void auipc(int rd, uint32_t imm20) { emit((imm20 & 0xfffff) << 12 | (uint32_t)rd << 7 | 0x17); }
static uint32_t rv_jal(int rd, int32_t off)
{
   const uint32_t o = (uint32_t)off;
   return ((o >> 20) & 1) << 31 | ((o >> 1) & 0x3ff) << 21 | ((o >> 11) & 1) << 20 | ((o >> 12) & 0xff) << 12 |
          (uint32_t)rd << 7 | 0x6f;
}
static uint32_t rv_b(int f3, int a, int b, int32_t off)
{
   const uint32_t o = (uint32_t)off;
   return ((o >> 12) & 1) << 31 | ((o >> 5) & 0x3f) << 25 | (uint32_t)b << 20 | (uint32_t)a << 15 | (uint32_t)f3 << 12 |
          ((o >> 1) & 0xf) << 8 | ((o >> 11) & 1) << 7 | 0x63;
}
/* a forward branch (beq f3 0 / bne 1) on a vs b, its target patched later */
static uint32_t* fwd_branch(int f3, int a, int b)
{
   uint32_t* at = cp;
   emit(rv_b(f3, a, b, 0));
   return at;
}
static void patch_here(uint32_t* at) /* (B-type, ±4 KB) */
{
   const uint32_t i = *at;
   *at = rv_b((i >> 12) & 7, (i >> 15) & 31, (i >> 20) & 31, (int32_t)((uint8_t*)cp - (uint8_t*)at));
}
static void jump_to(const uint32_t* to) { emit(rv_jal(X0, (int32_t)((const uint8_t*)to - (const uint8_t*)cp))); }
static void jalr(int rd, int base, int32_t off) { emit(RV_I(off, base, 0, rd, 0x67)); }
static void li(int rd, uint32_t v)
{
   const int32_t s = (int32_t)v;
   if (s >= -2048 && s < 2048)
   {
      addi(rd, X0, s);
      return;
   }
   const uint32_t hi = (v + 0x800) >> 12;
   const int32_t lo = (int32_t)(v - (hi << 12));
   lui(rd, hi);
   if (lo)
      addi(rd, rd, lo);
}
static void call(const void* fn)
{
   const uint32_t a = (uint32_t)(uintptr_t)fn;
   const uint32_t hi = (a + 0x800) >> 12;
   lui(RA, hi);
   jalr(RA, RA, (int32_t)(a - (hi << 12)));
}
static void zext16(int rd, int rs) { slli(rd, rs, 16); srli(rd, rd, 16); }
static void sext16(int rd, int rs) { slli(rd, rs, 16); srai(rd, rd, 16); }
static void sext8(int rd, int rs) { slli(rd, rs, 24); srai(rd, rd, 24); }

/* ---- GSU's fields ---- */
#define F(field) ((int32_t)offsetof(FxRegs_s, field))
#define FREG(i) (F(avReg) + 4 * (i))
static void ldr(int rd, int i) { lw(rd, S0, FREG(i)); }
static void str(int rs, int i) { sw(rs, S0, FREG(i)); }
static void set_sz(int rs) { sw(rs, S0, F(vSign)); sw(rs, S0, F(vZero)); }
/* READR14: GSU.vRomBuffer = ROM(R14) */
static void readr14(void)
{
   ldr(T5, 14);
   zext16(T5, T5);
   lw(T6, S0, F(pvRomBank));
   add(T6, T6, T5);
   lbu(T6, T6, 0);
   sb(T6, S0, F(vRomBuffer));
}
/* DREG = rs (TESTR14 included) */
static void dreg(int rs, int d)
{
   str(rs, d);
   if (d == 14)
      readr14();
}
/* rd = address of RAM(addr in ra): pvRamBank + USEX16(ra) (T6 scratch) */
static void ram_at(int rd, int ra)
{
   zext16(T6, ra);
   lw(rd, S0, F(pvRamBank));
   add(rd, rd, T6);
}

/* ---- one instruction ---- */
static void emit_call_state(const FxJitInsn* r);
static void emit_insn(const FxJitInsn* r);
static void emit_call(const FxJitInsn* r)
{
   li(T0, r->r15);
   str(T0, 15);
   li(T0, r->pipe);
   sb(T0, S0, F(vPipe));
   emit_call_state(r);
}
/* the call, R15 and PIPE already set */
static void emit_call_state(const FxJitInsn* r)
{
   /* (between instructions the prefix state is the default: set only what
    * differs, the handler's CLRFLAGS puts it back) */
   if (r->s)
   {
      addi(T0, S0, FREG(r->s));
      sw(T0, S0, F(pvSreg));
   }
   if (r->d)
   {
      addi(T0, S0, FREG(r->d));
      sw(T0, S0, F(pvDreg));
   }
   if (r->status)
   {
      lw(T0, S0, F(vStatusReg));
      li(T1, r->status);
      or_(T0, T0, T1);
      sw(T0, S0, F(vStatusReg));
   }
   if (r->fn)
      call((const void*)r->fn);
   else
   {
      lw(T0, S0, r->kind == FXJ_PLOT ? F(pfPlot) : F(pfRpix));
      jalr(RA, T0, 0);
   }
}

/* the sum / difference flags of FX_ADD..FX_CMP: s in T2, a = SREG in T0, b
 * (the other operand) in T1 */
static void add_flags(void)
{
   srli(T3, T2, 16); /* vCarry = s >= 0x10000 (0 <= s < 0x20000) */
   sw(T3, S0, F(vCarry));
   xor_(T3, T0, T1); /* vOverflow = ~(a ^ b) & (b ^ s) & 0x8000 */
   xori(T3, T3, -1);
   xor_(T4, T1, T2);
   and_(T3, T3, T4);
   lui(T4, 8);
   and_(T3, T3, T4);
   sw(T3, S0, F(vOverflow));
   set_sz(T2);
}
static void sub_flags(void)
{
   slt(T3, T2, X0); /* vCarry = s >= 0 */
   xori(T3, T3, 1);
   sw(T3, S0, F(vCarry));
   xor_(T3, T0, T1); /* vOverflow = (a ^ b) & (a ^ s) & 0x8000 */
   xor_(T4, T0, T2);
   and_(T3, T3, T4);
   lui(T4, 8);
   and_(T3, T3, T4);
   sw(T3, S0, F(vOverflow));
   set_sz(T2);
}

/* emits r natively; false: it is to be called */
static bool emit_native(const FxJitInsn* r)
{
   const int s = r->s, d = r->d, n = r->arg;
   /* (R15 read or written: the handler, whose R15 is set exactly) */
   if (s == 15 || d == 15 || r->reg == 15)
      return false;
   switch (r->op)
   {
   case FXN_NOP:
      return true;
   case FXN_INC:
   case FXN_DEC:
      ldr(T0, n);
      addi(T0, T0, r->op == FXN_INC ? 1 : -1);
      str(T0, n);
      set_sz(T0);
      if (n == 14)
         readr14();
      return true;
   case FXN_IBT:
      li(T0, (uint32_t)(int32_t)(int8_t)r->pipe);
      str(T0, n);
      if (n == 14)
         readr14();
      return true;
   case FXN_IWT:
      li(T0, (uint32_t)r->pipe | (uint32_t)r->b2 << 8);
      str(T0, n);
      if (n == 14)
         readr14();
      return true;
   case FXN_LMS: /* vLastRamAdr = PIPE << 1; R[n] = RAM(a) | RAM(a + 1) << 8 */
   case FXN_LM:  /* vLastRamAdr = PIPE | PIPE2 << 8; R[n] = RAM(a) | RAM(a ^ 1) << 8 */
   {
      const uint32_t a = r->op == FXN_LMS ? (uint32_t)r->pipe << 1 : (uint32_t)r->pipe | (uint32_t)r->b2 << 8;
      const uint32_t a2 = r->op == FXN_LMS ? a + 1 : a ^ 1;
      li(T0, a);
      sw(T0, S0, F(vLastRamAdr));
      lw(T1, S0, F(pvRamBank));
      li(T2, a & 0xffff);
      add(T2, T1, T2);
      lbu(T2, T2, 0);
      li(T3, a2 & 0xffff);
      add(T3, T1, T3);
      lbu(T3, T3, 0);
      slli(T3, T3, 8);
      or_(T2, T2, T3);
      str(T2, n);
      if (n == 14)
         readr14();
      return true;
   }
   case FXN_SMS:
   case FXN_SM:
   {
      const uint32_t a = r->op == FXN_SMS ? (uint32_t)r->pipe << 1 : (uint32_t)r->pipe | (uint32_t)r->b2 << 8;
      const uint32_t a2 = r->op == FXN_SMS ? a + 1 : a ^ 1;
      ldr(T0, n);
      li(T1, a);
      sw(T1, S0, F(vLastRamAdr));
      lw(T1, S0, F(pvRamBank));
      li(T2, a & 0xffff);
      add(T2, T1, T2);
      sb(T0, T2, 0);
      srli(T0, T0, 8);
      li(T2, a2 & 0xffff);
      add(T2, T1, T2);
      sb(T0, T2, 0);
      return true;
   }
   case FXN_LDW:
   case FXN_LDB:
      ldr(T0, n);
      sw(T0, S0, F(vLastRamAdr));
      ram_at(T1, T0);
      lbu(T2, T1, 0);
      if (r->op == FXN_LDW)
      {
         xori(T0, T0, 1);
         ram_at(T1, T0);
         lbu(T1, T1, 0);
         slli(T1, T1, 8);
         or_(T2, T2, T1);
      }
      dreg(T2, d);
      return true;
   case FXN_STW:
   case FXN_STB:
      ldr(T0, n);
      sw(T0, S0, F(vLastRamAdr));
      ldr(T2, s);
      ram_at(T1, T0);
      sb(T2, T1, 0);
      if (r->op == FXN_STW)
      {
         xori(T0, T0, 1);
         ram_at(T1, T0);
         srli(T2, T2, 8);
         sb(T2, T1, 0);
      }
      return true;
   case FXN_SBK: /* RAM(vLastRamAdr) = SREG; RAM(vLastRamAdr ^ 1) = SREG >> 8 */
      lw(T0, S0, F(vLastRamAdr));
      ldr(T2, s);
      ram_at(T1, T0);
      sb(T2, T1, 0);
      xori(T0, T0, 1);
      ram_at(T1, T0);
      srli(T2, T2, 8);
      sb(T2, T1, 0);
      return true;
   case FXN_MOVE: /* (TO with B) R[n] = SREG */
      ldr(T0, s);
      str(T0, n);
      if (n == 14)
         readr14();
      return true;
   case FXN_MOVES: /* (FROM with B) DREG = R[n]; vOverflow = (v & 0x80) << 16 */
      ldr(T0, n);
      andi(T1, T0, 0x80);
      slli(T1, T1, 16);
      sw(T1, S0, F(vOverflow));
      set_sz(T0);
      dreg(T0, d);
      return true;
   case FXN_LINK: /* R11 = R15 + n (R15: its address + 1) */
      li(T0, r->r15 + (uint32_t)n);
      str(T0, 11);
      return true;
   case FXN_ADD:
   case FXN_ADC:
   case FXN_ADDI:
   case FXN_ADCI:
   case FXN_SUB:
   case FXN_SBC:
   case FXN_SUBI:
   case FXN_CMP:
   {
      const bool imm = r->op == FXN_ADDI || r->op == FXN_ADCI || r->op == FXN_SUBI;
      const bool subtract = r->op == FXN_SUB || r->op == FXN_SBC || r->op == FXN_SUBI || r->op == FXN_CMP;
      ldr(T0, s);
      if (imm)
         li(T1, (uint32_t)n);
      else
         ldr(T1, n);
      zext16(T2, T0);
      zext16(T3, T1);
      if (subtract)
         sub(T2, T2, T3);
      else
         add(T2, T2, T3);
      if (r->op == FXN_ADC || r->op == FXN_ADCI) /* + vCarry (0 / 1) */
      {
         lw(T3, S0, F(vCarry));
         add(T2, T2, T3);
      }
      if (r->op == FXN_SBC) /* - (vCarry ^ 1) */
      {
         lw(T3, S0, F(vCarry));
         xori(T3, T3, 1);
         sub(T2, T2, T3);
      }
      if (subtract)
         sub_flags();
      else
         add_flags();
      if (r->op != FXN_CMP)
         dreg(T2, d);
      return true;
   }
   case FXN_AND:
   case FXN_ANDI:
   case FXN_BIC:
   case FXN_BICI:
   case FXN_OR:
   case FXN_ORI:
   case FXN_XOR:
   case FXN_XORI:
      ldr(T0, s);
      if (r->op == FXN_ANDI || r->op == FXN_BICI || r->op == FXN_ORI || r->op == FXN_XORI)
         li(T1, (uint32_t)n);
      else
         ldr(T1, n);
      switch (r->op)
      {
      case FXN_AND:
      case FXN_ANDI:
         and_(T2, T0, T1);
         break;
      case FXN_BIC:
      case FXN_BICI:
         xori(T1, T1, -1);
         and_(T2, T0, T1);
         break;
      case FXN_OR:
      case FXN_ORI:
         or_(T2, T0, T1);
         break;
      default:
         xor_(T2, T0, T1);
         break;
      }
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_MULT:  /* SEX8(SREG) * SEX8(R[n]) */
   case FXN_MULTI: /* SEX8(SREG) * n */
   case FXN_UMULT: /* USEX8(SREG) * USEX8(R[n]) */
   case FXN_UMULTI:
      ldr(T0, s);
      if (r->op == FXN_MULT || r->op == FXN_MULTI)
         sext8(T0, T0);
      else
         andi(T0, T0, 0xff);
      if (r->op == FXN_MULTI || r->op == FXN_UMULTI)
         li(T1, (uint32_t)n);
      else
      {
         ldr(T1, n);
         if (r->op == FXN_MULT)
            sext8(T1, T1);
         else
            andi(T1, T1, 0xff);
      }
      mul(T2, T0, T1);
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_FMULT: /* c = SEX16(SREG) * SEX16(R6); v = c >> 16; vCarry = (c >> 15) & 1 */
   case FXN_LMULT: /* the same, R4 = c; vCarry from R4 */
      ldr(T0, s);
      sext16(T0, T0);
      ldr(T1, 6);
      sext16(T1, T1);
      mul(T3, T0, T1);
      if (r->op == FXN_LMULT)
         str(T3, 4);
      srli(T2, T3, 16);
      dreg(T2, d);
      set_sz(T2);
      if (r->op == FXN_LMULT && d == 4)
         ldr(T3, 4); /* (vCarry from R4 as it is now) */
      srli(T3, T3, 15);
      andi(T3, T3, 1);
      sw(T3, S0, F(vCarry));
      return true;
   case FXN_GETB:  /* DREG = vRomBuffer */
   case FXN_GETBH: /* USEX8(SREG) | vRomBuffer << 8 */
   case FXN_GETBL: /* (SREG & 0xff00) | vRomBuffer */
   case FXN_GETBS: /* SEX8(vRomBuffer) */
      lbu(T1, S0, F(vRomBuffer));
      if (r->op == FXN_GETBH)
      {
         ldr(T0, s);
         andi(T0, T0, 0xff);
         slli(T1, T1, 8);
         or_(T1, T0, T1);
      }
      else if (r->op == FXN_GETBL)
      {
         ldr(T0, s);
         lui(T2, 0x10);  /* 0x10000 - 0x100 = 0xff00 */
         addi(T2, T2, -0x100);
         and_(T0, T0, T2);
         or_(T1, T0, T1);
      }
      else if (r->op == FXN_GETBS)
         sext8(T1, T1);
      dreg(T1, d);
      return true;
   case FXN_LSR: /* vCarry = SREG & 1; v = USEX16(SREG) >> 1 */
   case FXN_ASR: /* vCarry = SREG & 1; v = SEX16(SREG) >> 1 */
      ldr(T0, s);
      andi(T1, T0, 1);
      sw(T1, S0, F(vCarry));
      if (r->op == FXN_LSR)
      {
         zext16(T2, T0);
         srli(T2, T2, 1);
      }
      else
      {
         sext16(T2, T0);
         srai(T2, T2, 1);
      }
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_ROL: /* v = USEX16((SREG << 1) + vCarry); vCarry = (SREG >> 15) & 1 */
      ldr(T0, s);
      lw(T1, S0, F(vCarry));
      slli(T2, T0, 1);
      add(T2, T2, T1);
      zext16(T2, T2);
      srli(T1, T0, 15);
      andi(T1, T1, 1);
      sw(T1, S0, F(vCarry));
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_ROR: /* v = (USEX16(SREG) >> 1) | (vCarry << 15); vCarry = SREG & 1 */
      ldr(T0, s);
      lw(T1, S0, F(vCarry));
      zext16(T2, T0);
      srli(T2, T2, 1);
      slli(T1, T1, 15);
      or_(T2, T2, T1);
      andi(T1, T0, 1);
      sw(T1, S0, F(vCarry));
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_DIV2: /* s = SEX16(SREG); vCarry = s & 1; v = s == -1 ? 0 : s >> 1 */
      ldr(T0, s);
      sext16(T0, T0);
      andi(T1, T0, 1);
      sw(T1, S0, F(vCarry));
      srai(T2, T0, 1);
      addi(T1, T0, 1); /* T1 = (s != -1): s + 1 != 0 */
      sltu(T1, X0, T1);
      sub(T1, X0, T1); /* -> all ones / 0 */
      and_(T2, T2, T1);
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_LOB: /* v = USEX8(SREG); vSign = vZero = v << 8 */
   case FXN_HIB: /* v = USEX8(SREG >> 8) */
      ldr(T0, s);
      if (r->op == FXN_HIB)
         srli(T0, T0, 8);
      andi(T2, T0, 0xff);
      dreg(T2, d);
      slli(T1, T2, 8);
      set_sz(T1);
      return true;
   case FXN_SWAP: /* v = (u8)SREG << 8 | (u8)(SREG >> 8) */
      ldr(T0, s);
      andi(T1, T0, 0xff);
      slli(T1, T1, 8);
      srli(T2, T0, 8);
      andi(T2, T2, 0xff);
      or_(T2, T2, T1);
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_SEX: /* v = SEX8(SREG) */
      ldr(T0, s);
      sext8(T2, T0);
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_NOT:
      ldr(T0, s);
      xori(T2, T0, -1);
      dreg(T2, d);
      set_sz(T2);
      return true;
   case FXN_MERGE: /* v = (R7 & 0xff00) | ((R8 & 0xff00) >> 8); flags from v */
      ldr(T0, 7);
      ldr(T1, 8);
      lui(T3, 0x10);
      addi(T3, T3, -0x100); /* 0xff00 */
      and_(T0, T0, T3);
      and_(T1, T1, T3);
      srli(T1, T1, 8);
      or_(T2, T0, T1);
      dreg(T2, d);
      /* vOverflow = (v & 0xc0c0) << 16 */
      li(T3, 0xc0c0);
      and_(T3, T2, T3);
      slli(T3, T3, 16);
      sw(T3, S0, F(vOverflow));
      /* vZero = !(v & 0xf0f0) */
      li(T3, 0xf0f0);
      and_(T3, T2, T3);
      sltiu(T3, T3, 1);
      sw(T3, S0, F(vZero));
      /* vSign = (v | (v << 8)) & 0x8000 */
      slli(T3, T2, 8);
      or_(T3, T3, T2);
      lui(T4, 8);
      and_(T3, T3, T4);
      sw(T3, S0, F(vSign));
      /* vCarry = (v & 0xe0e0) != 0 */
      li(T3, 0xe0e0);
      and_(T3, T2, T3);
      sltu(T3, X0, T3);
      sw(T3, S0, F(vCarry));
      return true;
   default:
      return false;
   }
}

/* jumped to when the last instruction transferred control: its delay slot
 * (the byte in PIPE), as the interpreter runs it */
static void delay_slot(void)
{
   if (TF(G))
      step();
}

static uint32_t* body_start; /* (the block compile() made: after its prologue) */

static void epilogue(void) /* (returns a0) */
{
   lw(RA, SP, 12);
   lw(S0, SP, 8);
   addi(SP, SP, 16);
   jalr(X0, RA, 0);
}

/* the prefix state st into GSU (from the default) */
static void set_state(uint32_t st)
{
   if (!st)
      return;
   if (st & 7)
   {
      lw(T0, S0, F(vStatusReg));
      li(T1, state_status(st));
      or_(T0, T0, T1);
      sw(T0, S0, F(vStatusReg));
   }
   if ((st >> 4) & 15)
   {
      addi(T0, S0, FREG((st >> 4) & 15));
      sw(T0, S0, F(pvSreg));
   }
   if ((st >> 8) & 15)
   {
      addi(T0, S0, FREG((st >> 8) & 15));
      sw(T0, S0, F(pvDreg));
   }
}

/* leaves for t (fixed) in the prefix state st: R15 / PIPE as before the
 * instruction at t, and the stub's address returned (auipc a0, 0: link()
 * makes it a jump to the block at t) */
static void exit_to(const FxJitBlock* b, uint32_t t, uint32_t st)
{
   auipc(A0, 0);
   li(T0, t + 1);
   str(T0, 15);
   li(T0, b->bank[t]);
   sb(T0, S0, F(vPipe));
   set_state(st);
   epilogue();
}

/* T1 = the target in 0(sp); R15 = it, PIPE = the byte there (+ add to R15) */
static void set_pc_dynamic(const FxJitBlock* b, int add_)
{
   lw(T1, SP, 0);
   addi(T0, T1, add_);
   str(T0, 15);
   zext16(T1, T1);
   li(T2, (uint32_t)(uintptr_t)b->bank);
   add(T2, T2, T1);
   lbu(T2, T2, 0);
   sb(T2, S0, F(vPipe));
}

/* leaves for the target in 0(sp), in the prefix state st (to the dispatcher) */
static void exit_dynamic(const FxJitBlock* b, uint32_t st)
{
   set_pc_dynamic(b, 1);
   set_state(st);
   li(A0, 0);
   epilogue();
}

/* the delay slot on a path whose target is t (fixed): it runs with R15 = t
 * and PIPE the byte there, as the interpreter's has it */
static void emit_ds_static(const FxJitBlock* b, uint32_t t)
{
   if (b->ds != FXJ_DS_INSN)
      return;
   FxJitInsn r = b->insn[b->n];
   r.r15 = t;
   r.pipe = b->bank[t];
   r.b2 = b->bank[t + 1];
   emit_insn(&r);
}

/* ... whose target is in 0(sp) */
static void emit_ds_dynamic(const FxJitBlock* b)
{
   if (b->ds != FXJ_DS_INSN)
      return;
   const FxJitInsn* r = &b->insn[b->n];
   if (r->op == FXN_LINK) /* R11 = R15 + n */
   {
      lw(T1, SP, 0);
      addi(T0, T1, r->arg);
      str(T0, 11);
      return;
   }
   if (emit_native(r))
      return;
   set_pc_dynamic(b, 0);
   emit_call_state(r);
}

/* T0 = the branch's condition (non-zero: taken), and the branch instruction
 * (beq / bne) that skips to the not-taken path */
static uint32_t* branch_cond(int op)
{
   switch (op)
   {
   case FXN_BNE:
   case FXN_BEQ: /* Z: USEX16(vZero) == 0 */
      lw(T0, S0, F(vZero));
      slli(T0, T0, 16);
      return fwd_branch(op == FXN_BNE ? 0 : 1, T0, X0);
   case FXN_BPL:
   case FXN_BMI: /* S: vSign & 0x8000 */
      lw(T0, S0, F(vSign));
      lui(T1, 8);
      and_(T0, T0, T1);
      return fwd_branch(op == FXN_BMI ? 0 : 1, T0, X0);
   case FXN_BCC:
   case FXN_BCS: /* CY: vCarry & 1 */
      lw(T0, S0, F(vCarry));
      andi(T0, T0, 1);
      return fwd_branch(op == FXN_BCS ? 0 : 1, T0, X0);
   case FXN_BVC:
   case FXN_BVS: /* OV: vOverflow >= 0x8000 || < -0x8000: (vOverflow + 0x8000) >> 16 */
      lw(T0, S0, F(vOverflow));
      lui(T1, 8);
      add(T0, T0, T1);
      srli(T0, T0, 16);
      return fwd_branch(op == FXN_BVS ? 0 : 1, T0, X0);
   default: /* BLT / BGE: S != OV */
      lw(T0, S0, F(vSign));
      srli(T0, T0, 15);
      andi(T0, T0, 1);
      lw(T1, S0, F(vOverflow));
      lui(T2, 8);
      add(T1, T1, T2);
      srli(T1, T1, 16);
      sltu(T1, X0, T1);
      xor_(T0, T0, T1);
      return fwd_branch(op == FXN_BLT ? 0 : 1, T0, X0);
   }
}

static void emit_insn(const FxJitInsn* r)
{
   if (!emit_native(r))
      emit_call(r);
}

/* compiles b into the code buffer; NULL if it is full */
static void* compile(const FxJitBlock* b, uint32_t* buf, uint32_t* buf_end)
{
   /* (a generous bound: ~40 instructions for the largest) */
   if (buf + 96 + 48 * ((size_t)b->n + 2) > buf_end)
      return NULL;
   cp = buf;
   addi(SP, SP, -16);
   sw(RA, SP, 12);
   sw(S0, SP, 8);
   li(S0, (uint32_t)(uintptr_t)&GSU);
   if (b->state)
   {
      /* entered from the dispatcher in a prefix state: GSU's is the
       * default from here (the instructions have theirs; jumps from blocks
       * come in after this, the state still the default) */
      lw(T0, S0, F(vStatusReg));
      li(T1, ~(uint32_t)FXJ_STATUS);
      and_(T0, T0, T1);
      sw(T0, S0, F(vStatusReg));
      addi(T0, S0, FREG(0));
      sw(T0, S0, F(pvSreg));
      sw(T0, S0, F(pvDreg));
   }
   body_start = cp;
   const FxJitInsn* last = &b->insn[b->n - 1];
   const bool ctrl = b->ds != FXJ_DS_NONE;
   const uint32_t n = b->n - (ctrl ? 1 : 0); /* (a control transfer with its delay slot: below) */
   for (uint32_t i = 0; i < n; i++)
      emit_insn(&b->insn[i]);
   if (ctrl)
   {
      if (last->op == FXN_LOOP || last->op == FXN_JMP)
      {
         uint32_t* nt = NULL;
         if (last->op == FXN_LOOP)
         {
            /* R12--; vSign = vZero = R12; taken (to R13) if USEX16(R12) */
            ldr(T0, 12);
            addi(T0, T0, -1);
            str(T0, 12);
            set_sz(T0);
            ldr(T1, 13);
            sw(T1, SP, 0); /* (the target: R13 before the delay slot) */
            slli(T0, T0, 16);
            nt = fwd_branch(0, T0, X0);
         }
         else
         {
            ldr(T1, last->arg); /* R15 = the register */
            sw(T1, SP, 0);
         }
         emit_ds_dynamic(b);
         if (last->op == FXN_LOOP && b->ds_state == b->state)
         {
            /* to this block again: straight back */
            lw(T1, SP, 0);
            li(T2, b->addr);
            uint32_t* other = fwd_branch(1, T1, T2);
            jump_to(body_start);
            patch_here(other);
         }
         exit_dynamic(b, b->ds_state);
         if (nt)
         {
            patch_here(nt);
            emit_ds_static(b, b->fall);
            exit_to(b, b->fall, b->ds_state);
         }
      }
      else if (last->op == FXN_BRA || last->op == FXN_IWT)
      {
         emit_ds_static(b, b->target);
         exit_to(b, b->target, b->ds_state);
      }
      else
      {
         uint32_t* nt = branch_cond(last->op);
         emit_ds_static(b, b->target);
         exit_to(b, b->target, b->ds_state);
         patch_here(nt);
         emit_ds_static(b, b->fall);
         exit_to(b, b->fall, b->ds_state);
      }
      return buf;
   }
   switch (b->exit)
   {
   case FXJ_EXIT_NEXT: /* R15 one past the next, which is in PIPE */
      exit_to(b, b->next, 0);
      return buf;
   case FXJ_EXIT_JUMP:
      call((const void*)delay_slot);
      break;
   default:
      break;
   }
   li(A0, 0);
   epilogue();
   return buf;
}
