/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
/* Stand-ins for the N64-only parts of the boot and debug code. */
#include <ultra64.h>
#include <bondgame.h>

/* The game's memory pools run from _bssSegmentEnd up to the TLB block that the
 * N64 version reserves at the top of RAM. Give it a fixed 4 MB arena. */
#define GC_HEAP_BYTES (4 * 1024 * 1024)
u8 gc_ge_heap[GC_HEAP_BYTES + 0x40000] __attribute__((aligned(64))); /* + guard */
__asm__(".globl _bssSegmentEnd\n.set _bssSegmentEnd, gc_ge_heap");

u8 (*tlbmanageGetTlbAllocatedBlock(void))[0x1000] {
    return (u8 (*)[0x1000]) (gc_ge_heap + GC_HEAP_BYTES);
}
void tlbmanageEstablishManagementTable(void) {}
void tlbmanageResetCurrentEntriesCount(void) {}
void tlbmanageTranslateLoadRomFromTlbAddress(u32 address) { (void) address; }
u32 jump_decompressfile(u32 source, u32 target, u32 buffer) { (void) source; (void) target; (void) buffer; return 0; }
void initTLBPrepareContext(void) {}
void resolve_TLBaddress_for_InvalidHit(void) {}

float __libm_qnan_f = __builtin_nanf("");

void osReadHost(void *buffer, u32 size) { (void) buffer; (void) size; }
void osWriteHost(void *buffer, u32 size) { (void) buffer; (void) size; }
s32 rmonGetToken(void) { return 0; }
s32 rmonStatus(void) { return 0; }
void crashRenderFrame(u16 *buffer) { (void) buffer; }
void crashInit(void) {}
void piCreateManager(OSMesgQueue *mq, int prio) { (void) mq; (void) prio; }
void viDebugRemoved(void) {}
void viInit(void) {}
OSMesgQueue vi_c_debug_MQ;

/* Microcode symbols the task setup points at; the GameCube runs the tasks in software. */
u64 rspbootTextStart[1], rspbootTextEnd[1];
u64 gsp3DTextStart[1], gsp3DDataStart[1];
u64 aspMainTextStart[1], aspMainDataStart[1];
