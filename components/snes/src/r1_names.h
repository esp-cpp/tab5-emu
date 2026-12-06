/* The renderer's second instance (snes_r1.h): gfx.c, tile.c and clip.c
 * compiled again (r1_gfx.c, r1_tile.c, r1_clip.c) with every piece of state
 * they use and every global function they define renamed, so it draws from
 * its own copies of the PPU, VRAM, tile caches and buffers. Included first
 * by those files and by r1_play.c, which defines the state. */
#pragma once

#define SNES_R1_INSTANCE 1

/* state */
#define PPU r1_PPU
#define IPPU r1_IPPU
#define GFX r1_GFX
#define BG r1_BG
#define CPU r1_CPU
#define LineData r1_LineData
#define LineMatrixData r1_LineMatrixData
#define Memory_p r1_Memory_p
#define DirectColourMaps r1_DirectColourMaps
#define Mode7Depths r1_Mode7Depths
#define DrawTilePtr r1_DrawTilePtr
#define DrawClippedTilePtr r1_DrawClippedTilePtr
#define DrawHiResTilePtr r1_DrawHiResTilePtr
#define DrawHiResClippedTilePtr r1_DrawHiResClippedTilePtr
#define DrawLargePixelPtr r1_DrawLargePixelPtr
#define snes_strip_zbuffer r1_snes_strip_zbuffer
#define finishedFrame r1_finishedFrame

/* gfx.c */
#define S9xUpdateScreen r1_S9xUpdateScreen
#define S9xStartScreenRefresh r1_S9xStartScreenRefresh
#define S9xEndScreenRefresh r1_S9xEndScreenRefresh
#define RenderLine r1_RenderLine
#define S9xBuildDirectColourMaps r1_S9xBuildDirectColourMaps
#define S9xInitGFX r1_S9xInitGFX
#define S9xDeinitGFX r1_S9xDeinitGFX
#define S9xSetupOBJ r1_S9xSetupOBJ
/* clip.c */
#define ComputeClipWindows r1_ComputeClipWindows
/* what they call outside (r1_play.c has the instance's own) */
#define S9xFixColourBrightness r1_S9xFixColourBrightness
#define S9xApplyCheats r1_S9xApplyCheats
/* tile.c */
#define DrawTile16 r1_DrawTile16
#define DrawClippedTile16 r1_DrawClippedTile16
#define DrawTile16HalfWidth r1_DrawTile16HalfWidth
#define DrawClippedTile16HalfWidth r1_DrawClippedTile16HalfWidth
#define DrawTile16x2 r1_DrawTile16x2
#define DrawClippedTile16x2 r1_DrawClippedTile16x2
#define DrawTile16x2x2 r1_DrawTile16x2x2
#define DrawClippedTile16x2x2 r1_DrawClippedTile16x2x2
#define DrawLargePixel16 r1_DrawLargePixel16
#define DrawLargePixel16HalfWidth r1_DrawLargePixel16HalfWidth
#define DrawTile16Add r1_DrawTile16Add
#define DrawClippedTile16Add r1_DrawClippedTile16Add
#define DrawTile16Add1_2 r1_DrawTile16Add1_2
#define DrawClippedTile16Add1_2 r1_DrawClippedTile16Add1_2
#define DrawTile16FixedAdd1_2 r1_DrawTile16FixedAdd1_2
#define DrawClippedTile16FixedAdd1_2 r1_DrawClippedTile16FixedAdd1_2
#define DrawTile16Sub r1_DrawTile16Sub
#define DrawClippedTile16Sub r1_DrawClippedTile16Sub
#define DrawTile16Sub1_2 r1_DrawTile16Sub1_2
#define DrawClippedTile16Sub1_2 r1_DrawClippedTile16Sub1_2
#define DrawTile16FixedSub1_2 r1_DrawTile16FixedSub1_2
#define DrawClippedTile16FixedSub1_2 r1_DrawClippedTile16FixedSub1_2
#define DrawLargePixel16Add r1_DrawLargePixel16Add
#define DrawLargePixel16Add1_2 r1_DrawLargePixel16Add1_2
#define DrawLargePixel16Sub r1_DrawLargePixel16Sub
#define DrawLargePixel16Sub1_2 r1_DrawLargePixel16Sub1_2
