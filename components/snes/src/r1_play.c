/* SNES drawing on both cores (snes_r1.h): the renderer's second instance
 * draws the emulation's records, the lines above each frame's split, into
 * the emulation's frame buffer. Compiled with r1_names.h, so PPU, IPPU,
 * GFX, Memory... below are the instance's own (r1_PPU, ...). */
#include "r1_names.h"

#include <stdlib.h>
#include <string.h>

#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "gfx.h"
#include "display.h"

#include "snes_r1.h"
#include "snes_r1_rec.h"

/* the instance's state (globals.c has the emulation's) */
SPPU PPU SNES_FAST;
InternalPPU IPPU SNES_FAST;
SGFX GFX;
SBG BG;
SCPUState CPU; /* (its S9xEndScreenRefresh, which is never called, writes one field) */
SLineData LineData[240];
SLineMatrixData LineMatrixData[240];
CMemory* Memory_p;
uint16_t DirectColourMaps[8][256];
uint8_t Mode7Depths[2];
NormalTileRenderer DrawTilePtr = NULL;
ClippedTileRenderer DrawClippedTilePtr = NULL;
NormalTileRenderer DrawHiResTilePtr = NULL;
ClippedTileRenderer DrawHiResClippedTilePtr = NULL;
LargePixelRenderer DrawLargePixelPtr = NULL;
bool finishedFrame;

void S9xApplyCheats(void) {}

/* ppu.c's, on the instance's state */
void S9xFixColourBrightness(void)
{
   int32_t i;
   IPPU.XB = mul_brightness[PPU.Brightness];
   for (i = 0; i < 256; i++)
   {
      IPPU.Red[i] = IPPU.XB[PPU.CGDATA[i] & 0x1f];
      IPPU.Green[i] = IPPU.XB[(PPU.CGDATA[i] >> 5) & 0x1f];
      IPPU.Blue[i] = IPPU.XB[(PPU.CGDATA[i] >> 10) & 0x1f];
      IPPU.ScreenColors[i] = BUILD_PIXEL(IPPU.Red[i], IPPU.Green[i], IPPU.Blue[i]);
   }
}

#define SCREEN_SAFETY 32
static CMemory memory;

bool snes_r1_play_init(int32_t frames_per_second)
{
   memset(&memory, 0, sizeof memory);
   memset(&PPU, 0, sizeof PPU);
   memset(&IPPU, 0, sizeof IPPU);
   memset(&GFX, 0, sizeof GFX);
   memset(&BG, 0, sizeof BG);
   Memory_p = &memory;
   memory.ROMFramesPerSecond = frames_per_second;
   memory.VRAM = (uint8_t*)snes_host_r1_alloc(0x10000);
   memory.FillRAM = (uint8_t*)snes_host_r1_alloc(0x8000);
   IPPU.TileCache[TILE_2BIT] = (uint8_t*)snes_host_r1_alloc(MAX_2BIT_TILES * 128);
   IPPU.TileCache[TILE_4BIT] = (uint8_t*)snes_host_r1_alloc(MAX_4BIT_TILES * 128);
   IPPU.TileCache[TILE_8BIT] = (uint8_t*)snes_host_r1_alloc(MAX_8BIT_TILES * 128);
   IPPU.TileCached[TILE_2BIT] = (uint8_t*)snes_host_r1_alloc(MAX_2BIT_TILES);
   IPPU.TileCached[TILE_4BIT] = (uint8_t*)snes_host_r1_alloc(MAX_4BIT_TILES);
   IPPU.TileCached[TILE_8BIT] = (uint8_t*)snes_host_r1_alloc(MAX_8BIT_TILES);
   GFX.Pitch = IMAGE_WIDTH * 2; /* (the emulation's: they share the frame buffers) */
   if (!memory.VRAM || !memory.FillRAM || !IPPU.TileCache[TILE_2BIT] || !IPPU.TileCache[TILE_4BIT] ||
       !IPPU.TileCache[TILE_8BIT] || !IPPU.TileCached[TILE_2BIT] || !IPPU.TileCached[TILE_4BIT] ||
       !IPPU.TileCached[TILE_8BIT])
   {
      snes_r1_play_deinit();
      return false;
   }
   memset(memory.VRAM, 0, 0x10000);
   memset(memory.FillRAM, 0, 0x8000);
   memset(IPPU.TileCached[TILE_2BIT], 0, MAX_2BIT_TILES);
   memset(IPPU.TileCached[TILE_4BIT], 0, MAX_4BIT_TILES);
   memset(IPPU.TileCached[TILE_8BIT], 0, MAX_8BIT_TILES);
   if (!S9xInitGFX())
   {
      snes_r1_play_deinit();
      return false;
   }
   /* (with the frame buffers' margin on either side, as the glue's) */
   snes_strip_zbuffer = (uint8_t*)snes_host_r1_alloc_fast(2 * UPDATE_STRIP_LINES * GFX.ZPitch + 2 * SCREEN_SAFETY);
   if (snes_strip_zbuffer)
      snes_strip_zbuffer += SCREEN_SAFETY;
   IPPU.RenderedScreenWidth = SNES_WIDTH;
   IPPU.RenderedScreenHeight = SNES_HEIGHT;
   return true;
}

void snes_r1_play_deinit(void)
{
   if (GFX.ZERO)
      S9xDeinitGFX();
   if (snes_strip_zbuffer)
      snes_host_r1_free(snes_strip_zbuffer - SCREEN_SAFETY);
   snes_strip_zbuffer = NULL;
   for (int t = 0; t < 3; t++)
   {
      snes_host_r1_free(IPPU.TileCache[t]);
      snes_host_r1_free(IPPU.TileCached[t]);
      IPPU.TileCache[t] = IPPU.TileCached[t] = NULL;
   }
   snes_host_r1_free(memory.VRAM);
   snes_host_r1_free(memory.FillRAM);
   memory.VRAM = memory.FillRAM = NULL;
}

/* VRAM blocks the emulation wrote: the tiles cached from what changed are
 * stale (as REGISTER_2118 marks them, by 16-byte unit) */
extern uint64_t r1_play_vram_us;
static void apply_vram(uint64_t blocks, const uint8_t* data)
{
   const uint64_t t0 = snes_host_r1_time_us();
   for (; blocks; blocks &= blocks - 1, data += 1024)
   {
      const uint32_t base = (uint32_t)__builtin_ctzll(blocks) * 1024u;
      const uint64_t* a = (const uint64_t*)(memory.VRAM + base);
      uint64_t b[2];
      for (uint32_t i = 0; i < 1024u / 16u; i++)
      {
         memcpy(b, data + i * 16u, 16);
         if (a[2 * i] != b[0] || a[2 * i + 1] != b[1])
         {
            const uint32_t addr = base + (i << 4);
            IPPU.TileCached[TILE_2BIT][addr >> 4] = false;
            IPPU.TileCached[TILE_4BIT][addr >> 5] = false;
            IPPU.TileCached[TILE_8BIT][addr >> 6] = false;
         }
      }
      memcpy(memory.VRAM + base, data, 1024u);
   }
   r1_play_vram_us += snes_host_r1_time_us() - t0;
}

/* the emulation's frame buffers, as it had them when it recorded: a frame
 * can start in one of the host's frames and go on in the next, which draws
 * into another buffer (the glue swaps them between host frames) */
static void take_buffers(const R1Rec* h)
{
   if (GFX.Screen == h->screen && GFX.SubScreen == h->sub_screen && GFX.ZBuffer == h->zbuffer &&
       GFX.SubZBuffer == h->sub_zbuffer)
      return;
   GFX.Screen = h->screen;
   GFX.SubScreen = h->sub_screen;
   GFX.ZBuffer = h->zbuffer;
   GFX.SubZBuffer = h->sub_zbuffer;
   GFX.Delta = (GFX.SubScreen - GFX.Screen) >> 1;
   GFX.DepthDelta = GFX.SubZBuffer - GFX.ZBuffer;
}

/* the registers the drawing reads, as the emulation had them; returns
 * what follows them in the record */
static const uint8_t* take_state(const R1Rec* h)
{
   const uint8_t* p = (const uint8_t*)(h + 1);
   const bool recompute = PPU.RecomputeClipWindows;
   r1_regs_unpack(&PPU, p);
   p += R1_ALIGN(r1_regs_size);
   PPU.RecomputeClipWindows = recompute || (h->flags & R1F_CLIP);
   if (h->flags & R1F_PALETTE)
   {
      memcpy(PPU.CGDATA, p + offsetof(R1Palette, cgdata), sizeof PPU.CGDATA);
      memcpy(IPPU.ScreenColors, p + offsetof(R1Palette, colors), sizeof IPPU.ScreenColors);
      p += sizeof(R1Palette);
   }
   if (h->flags & R1F_OAM)
   {
      memcpy(PPU.OBJ, p + offsetof(R1Oam, obj), sizeof PPU.OBJ);
      memcpy(PPU.OAMData, p + offsetof(R1Oam, oam), sizeof PPU.OAMData);
      p += sizeof(R1Oam);
   }
   IPPU.XB = (uint8_t*)h->xb;
   IPPU.Interlace = (h->flags & R1F_INTERLACE) != 0;
   if (h->flags & R1F_OBJ)
      IPPU.OBJChanged = true;
   if (h->flags & R1F_DCM)
      IPPU.DirectColourMapsNeedRebuild = true;
   memcpy(memory.FillRAM + 0x2100, h->regs, sizeof h->regs);
   return p;
}

/* a step of a flush: from `from` (its first: the record's prev, which takes
 * the record's state in) at most R1_STEP_LINES lines, so the two cores can
 * take turns within a frame; returns the line the next step starts at (the
 * record's cur: done). The strips are those of one call over the whole
 * range (steps of whole strips, from the same start), the pixels the same;
 * hi-res and interlaced ranges are drawn in one step (their line doubling
 * works on the whole range). */
int32_t snes_r1_play_lines(const void* record, int32_t from)
{
   const R1Rec* h = (const R1Rec*)record;
   if (from == h->prev)
   {
      const uint32_t lines = (uint32_t)(h->cur - h->prev);
      const uint32_t ld = lines * sizeof(SLineData), lm = lines * sizeof(SLineMatrixData);
      const uint8_t* p = take_state(h);
      take_buffers(h);
      memcpy(LineData + h->prev, p, ld);
      memcpy(LineMatrixData + h->prev, p + ld, lm);
      apply_vram(((uint64_t)h->vram_blocks_hi << 32) | h->vram_blocks_lo, p + ld + lm);
   }
   int32_t to = h->cur;
   if (UPDATE_STRIP_LINES && !IPPU.Interlace && !IPPU.DoubleHeightPixels && !IPPU.DoubleWidthPixels &&
       PPU.BGMode != 5 && PPU.BGMode != 6 && to - from > R1_STEP_LINES)
      to = from + R1_STEP_LINES;
   IPPU.PreviousLine = from;
   IPPU.CurrentLine = to;
   S9xUpdateScreen();
   return to;
}

void snes_r1_play(const void* record)
{
   const R1Rec* h = (const R1Rec*)record;
   switch (h->type)
   {
   case R1_START:
      apply_vram(((uint64_t)h->vram_blocks_hi << 32) | h->vram_blocks_lo, take_state(h));
      /* the emulation's frame buffers: this draws the lines above the split */
      take_buffers(h);
      IPPU.RenderThisFrame = true;
      S9xStartScreenRefresh();
      /* (what changed in frames the emulation drew or skipped by itself) */
      IPPU.OBJChanged = true;
      IPPU.DirectColourMapsNeedRebuild = true;
      break;
   case R1_FLUSH:
      for (int32_t line = h->prev; line < h->cur;)
         line = snes_r1_play_lines(h, line);
      break;
   default:
      break;
   }
}
