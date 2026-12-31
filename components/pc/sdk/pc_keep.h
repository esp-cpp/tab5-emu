// A PC kept as it is when its session ends, and gone on with at the next one.
//
// <ini>.kept0 and .kept1: the last two times (the machine's memory and its
// devices' state, tiny386's snapshot.h). <image>.old, for each hard disk: what
// its pieces had before they were written since, and since the last time the PC
// was shut down (tiny386's diskundo.h). So a kept PC only goes on with its disks
// as they were then; if the newest can't be read, the one before it is taken,
// and its disks put back.
#pragma once

#include "pc.h"
#include "pc_sdk.h"

/// Before pc_new(): the disks' files. 0, or -1 (why): a disk was half put back
/// when the power went, and it can't be finished
int keep_open(const PCConfig *conf, const char *ini_path, char *why, size_t why_size);
/// After pc_new(), before the machine runs: 1: it goes on where it was, 0: it is to be started; -1 as above
int keep_start(PC *pc, const PglueStart *how, char *why, size_t why_size);
/// Around changes to the first disk's image by others than the machine (keep_attach() not called yet)
void keep_changing(void);
void keep_changed(void);
/// The machine's writes from here on
void keep_attach(void);
/// What the core gave to keep; NULL if the PC was started anew
const void *keep_core(void);
int keep_end(PglueEnd how, const void *core);
/// The start failed after keep_open()
void keep_leave(void);
