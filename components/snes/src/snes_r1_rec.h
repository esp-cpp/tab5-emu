/* The records the emulation makes for the renderer's second instance
 * (snes_r1.h). Only types: included by snes_r1_rec.c (the emulation's
 * names) and r1_play.c (the instance's). */
#pragma once

#include "snes9x.h"
#include "ppu.h"
#include "gfx.h"
#include "display.h"

enum { R1_START = 1, R1_FLUSH, R1_PRESENT, R1_WRAP };

/* what the emulation changed since the last record (the instance ORs them
 * into its own flags), and what the record carries */
enum {
   R1F_OBJ = 1,        /* IPPU.OBJChanged: sprites to set up again */
   R1F_CLIP = 2,       /* PPU.RecomputeClipWindows */
   R1F_DCM = 4,        /* IPPU.DirectColourMapsNeedRebuild */
   R1F_INTERLACE = 16, /* IPPU.Interlace */
   R1F_PALETTE = 32,   /* R1Palette follows */
   R1F_OAM = 64        /* R1Oam follows */
};

/* SPPU in three parts: what changes all the time (every record carries it,
 * ~200 bytes), the palette and the sprite table (only when they changed) */
typedef struct
{
   uint16_t cgdata[256];  /* PPU.CGDATA */
   uint16_t colors[256];  /* IPPU.ScreenColors (CGDATA at the brightness) */
} R1Palette;
typedef struct
{
   SOBJ obj[128];             /* PPU.OBJ (OAMData decoded) */
   uint8_t oam[512 + 32];     /* PPU.OAMData */
} R1Oam;

typedef struct
{
   uint32_t type;  /* R1_* */
   uint32_t bytes; /* the whole record, a multiple of 8 (R1_WRAP: to the ring's end) */
   int32_t prev;   /* R1_FLUSH: the lines [prev, cur); R1_START: cur = the split */
   int32_t cur;
   uint32_t flags; /* R1F_* */
   uint32_t vram_blocks_lo, vram_blocks_hi; /* the 1 KB VRAM blocks that follow */
   const uint8_t* xb; /* IPPU.XB (a brightness row of mul_brightness) */
   /* R1_START, R1_FLUSH: the emulation's frame buffers, both draw into
    * (the sub-screen and depth buffers too: a line keeps what the last
    * frame drew in them, whichever side that was); R1_PRESENT: the frame
    * to show (screen) */
   uint8_t *screen, *sub_screen, *zbuffer, *sub_zbuffer;
   /* R1_PRESENT: the host's frame (its count), its size and pitch */
   uint32_t frame;
   int32_t width, height, pitch;
   uint8_t regs[0x100]; /* Memory.FillRAM[0x2100..0x21FF] */
   /* then: the PPU's registers (r1_regs_size bytes, r1_regs_pack), then
    * R1Palette, R1Oam as flagged; R1_FLUSH: SLineData[cur - prev],
    * SLineMatrixData[cur - prev]; then the VRAM blocks, 1 KB each, in order
    * (R1_START too) */
} R1Rec;

/* the SPPU bytes outside CGDATA, OBJ and OAMData, packed / unpacked */
#include <stddef.h>
#include <string.h>
#define R1_PPU_A_END offsetof(SPPU, CGDATA)
#define R1_PPU_B (offsetof(SPPU, CGDATA) + sizeof(((SPPU*)0)->CGDATA))
#define R1_PPU_B_END offsetof(SPPU, OBJ)
#define R1_PPU_C (offsetof(SPPU, OBJ) + sizeof(((SPPU*)0)->OBJ))
#define R1_PPU_C_END offsetof(SPPU, OAMData)
#define R1_PPU_D (offsetof(SPPU, OAMData) + sizeof(((SPPU*)0)->OAMData))
#define r1_regs_size (R1_PPU_A_END + (R1_PPU_B_END - R1_PPU_B) + (R1_PPU_C_END - R1_PPU_C) + (sizeof(SPPU) - R1_PPU_D))
static inline void r1_regs_pack(uint8_t* out, const SPPU* p)
{
   const uint8_t* s = (const uint8_t*)p;
   memcpy(out, s, R1_PPU_A_END); out += R1_PPU_A_END;
   memcpy(out, s + R1_PPU_B, R1_PPU_B_END - R1_PPU_B); out += R1_PPU_B_END - R1_PPU_B;
   memcpy(out, s + R1_PPU_C, R1_PPU_C_END - R1_PPU_C); out += R1_PPU_C_END - R1_PPU_C;
   memcpy(out, s + R1_PPU_D, sizeof(SPPU) - R1_PPU_D);
}
static inline void r1_regs_unpack(SPPU* p, const uint8_t* in)
{
   uint8_t* d = (uint8_t*)p;
   memcpy(d, in, R1_PPU_A_END); in += R1_PPU_A_END;
   memcpy(d + R1_PPU_B, in, R1_PPU_B_END - R1_PPU_B); in += R1_PPU_B_END - R1_PPU_B;
   memcpy(d + R1_PPU_C, in, R1_PPU_C_END - R1_PPU_C); in += R1_PPU_C_END - R1_PPU_C;
   memcpy(d + R1_PPU_D, in, sizeof(SPPU) - R1_PPU_D);
}

#define R1_ALIGN(n) (((n) + 7u) & ~7u)

/* the most lines a step of the drawing draws (snes_r1_play_lines): a strip,
 * ~1 ms on the Tab5 */
#define R1_STEP_LINES UPDATE_STRIP_LINES
