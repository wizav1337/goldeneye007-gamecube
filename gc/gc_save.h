/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
#ifndef GC_SAVE_H
#define GC_SAVE_H
typedef enum {
    GC_SAVE_NO_CARD,
    GC_SAVE_NO_FILE,
    GC_SAVE_FULL,
    GC_SAVE_DAMAGED,
    GC_SAVE_OK,
    GC_SAVE_DISABLED,
    GC_SAVE_ERROR
} GcSaveState;

typedef struct {
    int slot;
    int freeBlocks;
    int mainBlocks;
    int pakBlocks;
    int hasSave;
    int hasPak;
} GcSaveInfo;

GcSaveState gc_save_probe(GcSaveInfo *info);
int gc_save_create(void);
void gc_save_disable(void);
void gc_save_abandon(void);
extern volatile int gc_save_step;
void gc_save_start(void);
int gc_save_busy(void);
void gc_save_shutdown(void);
#endif
