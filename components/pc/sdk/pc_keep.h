// A PC kept as it is when its session ends, and gone on with at the next one.
//
// <ini>.kept0 and .kept1: the last two times (the machine's memory and its
// devices' state, tiny386's snapshot.h). <image>.old, for each hard disk: what
// its pieces had before they were written since, and since the PC was shut down
// last (tiny386's diskundo.h). So a kept PC only goes on with its disks as they
// were then; if the newest file is damaged, the one before it is taken, and its
// disks put back. No session writes to an image without that record, unless what
// the record says was made void before.
#pragma once

#include "pc.h"
#include "pc_sdk.h"

/// Before pc_new(): the disks' files. 0, or -1 (why): no machine may run from them now
int keep_open(const PCConfig *conf, const char *ini_path, char *why, size_t why_size);
/// After pc_new(), before the machine runs: 1: it goes on where it was, 0: it is to be started; -1 as above
int keep_start(PC *pc, const PglueStart *how, char *why, size_t why_size);
/// Around changes to the first disk's image by others than the machine (keep_attach() not called yet). 0, or -1 as above
int keep_changing(char *why, size_t why_size);
void keep_changed(void);
/// The machine's writes from here on. 0, or -1 as above
int keep_attach(char *why, size_t why_size);
/// The PC can be kept (it has a disk, no floppies, and the card takes the files)
int keep_possible(void);
/// What the core gave to keep; NULL if the PC was started anew
const void *keep_core(void);
int keep_end(PglueEnd how, const void *core);
/// The start failed after keep_open(), or nothing of the machine ran
void keep_leave(void);
