/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// Debug: report malloc lock use with interrupts disabled.
#include <gccore.h>
extern void __real___syscall_malloc_lock(struct _reent *r);
extern void __real___syscall_malloc_unlock(struct _reent *r);
static int sReported;
void __wrap___syscall_malloc_lock(struct _reent *r) {
    u32 msr;
    __asm__ volatile("mfmsr %0" : "=r"(msr));
    if (!(msr & 0x8000) && sReported < 20) {
        sReported++;
        SYS_Report("malloc with IRQs off: ra %p %p thread %08x\n", __builtin_return_address(0),
                   __builtin_return_address(1), (unsigned) LWP_GetSelf());
    }
    __real___syscall_malloc_lock(r);
}
void __wrap___syscall_malloc_unlock(struct _reent *r) {
    __real___syscall_malloc_unlock(r);
}

// Debug: stack smashing reports (build with -fstack-protector-strong).
unsigned long __stack_chk_guard = 0x2A5F1D3C;
void __stack_chk_fail(void) {
    SYS_Report("STACK SMASH in function returning to %p (frame of caller %p)\n", __builtin_return_address(0),
               __builtin_return_address(1));
    for (;;) {
        VIDEO_WaitVSync();
    }
}

// Debug: who stops the program.
extern void __real_abort(void);
extern void __real_exit(int);
void __wrap_abort(void) {
    SYS_Report("ABORT from %p %p\n", __builtin_return_address(0), __builtin_return_address(1));
    for (;;) VIDEO_WaitVSync();
}
void __wrap_exit(int c) {
    SYS_Report("EXIT %d from %p %p\n", c, __builtin_return_address(0), __builtin_return_address(1));
    for (;;) VIDEO_WaitVSync();
}
