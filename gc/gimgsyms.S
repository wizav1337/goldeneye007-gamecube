/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
/* The global image bank (assets/oddtextures.c) is linked into segment 2 on the N64:
 * its symbols are 0x02000000 + offset. texReset() rebases them onto the RAM copy
 * (ptr - 0x02000000 + sym), and DLs that call them directly go through the segment table. */
.global globalDL_0x000
.set globalDL_0x000, 0x02000000
.global globalDL_0x078
.set globalDL_0x078, 0x02000078
.global globalDL_0x120
.set globalDL_0x120, 0x02000120
.global globalDL_0x1c8
.set globalDL_0x1c8, 0x020001C8
.global globalDL_0x270
.set globalDL_0x270, 0x02000270
.global globalDL_0x318
.set globalDL_0x318, 0x02000318
.global globalDL_0x3c0
.set globalDL_0x3c0, 0x020003C0
.global globalDL_0x468
.set globalDL_0x468, 0x02000468
.global globalDL_0x510
.set globalDL_0x510, 0x02000510
.global globalDL_0x5b8
.set globalDL_0x5b8, 0x020005B8
.global globalDL_0x660
.set globalDL_0x660, 0x02000660
.global globalDL_0x708
.set globalDL_0x708, 0x02000708
.global globalDL_0x7b0
.set globalDL_0x7b0, 0x020007B0
.global globalDL_0x858
.set globalDL_0x858, 0x02000858
.global globalDL_0x900
.set globalDL_0x900, 0x02000900
.global globalDL_0x9a8
.set globalDL_0x9a8, 0x020009A8
.global globalDL_0xa50
.set globalDL_0xa50, 0x02000A50
.global s_genericimage
.set s_genericimage, 0x02000AC8
.global s_impactimages
.set s_impactimages, 0x02000AD4
.global s_explosion_smokeimages
.set s_explosion_smokeimages, 0x02000BC4
.global s_scattered_explosions
.set s_scattered_explosions, 0x02000C0C
.global s_flareimage1
.set s_flareimage1, 0x02000C48
.global s_flareimage2
.set s_flareimage2, 0x02000C54
.global s_flareimage3
.set s_flareimage3, 0x02000C60
.global s_flareimage4
.set s_flareimage4, 0x02000C6C
.global s_flareimage5
.set s_flareimage5, 0x02000C78
.global s_ammo9mmimage
.set s_ammo9mmimage, 0x02000C84
.global s_rifleammoimage
.set s_rifleammoimage, 0x02000C90
.global s_shotgunammoimage
.set s_shotgunammoimage, 0x02000C9C
.global s_knifeammoimage
.set s_knifeammoimage, 0x02000CA8
.global s_glammoimage
.set s_glammoimage, 0x02000CB4
.global s_rocketammoimage
.set s_rocketammoimage, 0x02000CC0
.global s_genericmineammoimage
.set s_genericmineammoimage, 0x02000CCC
.global s_grenadeammoimage
.set s_grenadeammoimage, 0x02000CD8
.global s_magnumammoimage
.set s_magnumammoimage, 0x02000CE4
.global s_goldengunammoimage
.set s_goldengunammoimage, 0x02000CF0
.global s_remotemineammoimage
.set s_remotemineammoimage, 0x02000CFC
.global s_timedmineammoimage
.set s_timedmineammoimage, 0x02000D08
.global s_proxmineammoimage
.set s_proxmineammoimage, 0x02000D14
.global s_tankammoimage
.set s_tankammoimage, 0x02000D20
.global s_crosshairimage
.set s_crosshairimage, 0x02000D2C
.global s_betacrosshairimage
.set s_betacrosshairimage, 0x02000D38
.global s_glassoverlayimage
.set s_glassoverlayimage, 0x02000D44
.global s_monitorimages
.set s_monitorimages, 0x02000D5C
.global s_skywaterimages
.set s_skywaterimages, 0x02000FB4
.global s_mainfolderimages
.set s_mainfolderimages, 0x02000FD8
.global s_mpradarimages
.set s_mpradarimages, 0x02001020
.global s_mpcharselimages
.set s_mpcharselimages, 0x0200102C
.global s_mpstageselimages
.set s_mpstageselimages, 0x0200132C
