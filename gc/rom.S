/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
#if 0 /* old disc build: the ROM was read from the disc at run time */
/* Disc build: the apploader reads the ROM image from the disc to 0x80BF0000
 * (just below the FST it puts at the top of RAM); the DOL stays small. */
    .global gc_rom
    .set gc_rom, 0x80BF0000
    .global gc_rom_end
    .set gc_rom_end, 0x80BF0000 + 0xC00000
#else
/* The ROM image is part of the DOL (section .gcrom, placed by Makefile.gc). */
    .section .gcrom,"aw"
    .global gc_rom
gc_rom:
    .incbin "baserom.u.z64"
    .global gc_rom_end
gc_rom_end:
#endif
