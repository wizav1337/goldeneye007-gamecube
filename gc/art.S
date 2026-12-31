/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
/* Disc banner image (96x32 RGB5A3) for the boot screen, made by gc/art.py */
.section .rodata
.balign 32
.global gc_disc_banner
gc_disc_banner:
.incbin "build/art/disc_banner.bin"
