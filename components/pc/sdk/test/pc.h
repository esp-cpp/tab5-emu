// For test/keeptest.c: what pc_keep.c needs of tiny386's pc.h, for a machine that is only its memory and what it knows of its disk
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "snapshot.h"

typedef struct IDEIFState { int nothing; } IDEIFState;
typedef struct {
  IDEIFState *ide, *ide2;
  char *phys_mem;
  long phys_mem_size;
  char *vga_mem;
  int vga_mem_size;
} PC;
typedef struct {
  long mem_size, vga_mem_size;
  const char *disks[4];
  int iscd[4];
  const char *fdd[2];
  int cpu_gen, fpu;
} PCConfig;
int pc_snapshot_memory(PC *pc, Snapshot *sn);
int pc_snapshot(PC *pc, Snapshot *sn);
struct DiskUndo;
int ide_set_undo(IDEIFState *s, int drive, struct DiskUndo *undo);
int ide_sync(IDEIFState *s, int drive);
