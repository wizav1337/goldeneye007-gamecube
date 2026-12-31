/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
#ifndef GC_PERF_H
#define GC_PERF_H
// Developer-only frame profiler, enabled with -DGC_PERF_REPORT
#include <stdint.h>
static inline uint32_t perf_ticks(void) {
    uint32_t t;
    __asm__ volatile("mftb %0" : "=r"(t));
    return t;
}
#define PERF_US(t) ((uint32_t)((t) * 2 / 81)) // 40.5 MHz time base
extern void SYS_Report(char const *const fmt_, ...);
extern uint32_t gPerfGfx, gPerfWait, gPerfVsync, gPerfTris, gPerfDraws;
#endif
