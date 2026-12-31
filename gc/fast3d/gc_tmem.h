/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// Texture memory (TMEM) emulation for GoldenEye.
//
// SM64 always loaded one image per tile, so the original fast3d took the
// texture straight from the loaded RAM address. GoldenEye loads blocks into
// TMEM and then points tiles at offsets inside them (several images per load,
// mipmap chains, palettes in the upper half), so here every load copies into
// a 4 KB TMEM and textures are decoded from TMEM through the tile settings.
//
// Loads copy linearly: the game's runtime textures are stored linearly (their
// odd-row pre-swap is disabled), so TMEM holds plain rows of `line` 64-bit
// words. 32-bit texels are kept as 4 linear bytes (the hardware splits them
// over both TMEM halves); the pitch of a 32-bit tile is therefore line * 16.

#ifndef GC_TMEM_H
#define GC_TMEM_H

struct GcTile {
    uint8_t fmt, siz, palette;
    uint8_t cms, cmt, masks, maskt, shifts, shiftt;
    uint16_t line, tmem;          // line in 64-bit words, tmem in 64-bit words
    uint16_t uls, ult, lrs, lrt;  // U10.2
};

static uint8_t gc_tmem[4096];
static struct GcTile gc_tiles[8];
static struct {
    const uint8_t *addr;
    uint8_t fmt, siz;
    uint32_t width; // texels
} gc_timg;
static uint8_t gc_tex_tile; // tile of TEXEL0 (G_TEXTURE), TEXEL1 uses the next one

// Where TMEM's contents came from, so a texture can be identified by its source
// address instead of hashing TMEM on every use.
struct GcLoad { const uint8_t *src; uint32_t dst, n; };
// What the last texture load looked like in RAM, for hi-res texture lookups
// (the pack names textures by a checksum of their RAM rows, GLideN64-style).
struct GcRamLoad { const uint8_t *ram; uint32_t dst, bpl, w, h, siz, tile_load; };
static struct GcRamLoad gc_ramloads[8];
static int gc_nramloads;
static void gc_note_ramload(uint32_t dst, const uint8_t *ram, uint32_t bpl, uint32_t w, uint32_t h, uint32_t siz, uint32_t tile_load) {
    if (gc_nramloads == 8) { memmove(&gc_ramloads[0], &gc_ramloads[1], 7 * sizeof(gc_ramloads[0])); gc_nramloads = 7; }
    struct GcRamLoad *r = &gc_ramloads[gc_nramloads++];
    r->ram = ram; r->dst = dst; r->bpl = bpl; r->w = w; r->h = h; r->siz = siz; r->tile_load = tile_load;
}
static struct GcLoad gc_loads[8];
static int gc_nloads;

static void gc_note_load(uint32_t dst, const uint8_t *src, uint32_t n) {
    int i, j = 0;
    for (i = 0; i < gc_nloads; i++) {
        struct GcLoad *l = &gc_loads[i];
        if (l->dst + l->n <= dst || dst + n <= l->dst) {
            gc_loads[j++] = *l; // keep loads it does not overlap
        }
    }
    gc_nloads = j;
    if (gc_nloads == 8) {
        memmove(&gc_loads[0], &gc_loads[1], 7 * sizeof(gc_loads[0]));
        gc_nloads = 7;
    }
    gc_loads[gc_nloads].src = src;
    gc_loads[gc_nloads].dst = dst;
    gc_loads[gc_nloads].n = n;
    gc_nloads++;
}

static const struct GcLoad *gc_find_load(uint32_t base, uint32_t bytes) {
    int i;
    for (i = gc_nloads - 1; i >= 0; i--) {
        const struct GcLoad *l = &gc_loads[i];
        if (l->dst <= base && base + bytes <= l->dst + l->n) {
            return l;
        }
    }
    return NULL;
}

static uint32_t gc_tmem_gen = 1; // bumped on every TMEM write
static uint32_t m_gen, m_salt, m_base, m_tlut, m_hash; // last slow-path hash
static inline void gc_tmem_put(uint32_t dst, const uint8_t *src, uint32_t n) {
    gc_tmem_gen++;
    // block copies (split where TMEM wraps) instead of one masked byte at a time
    dst &= 0xFFF;
    if (n > 4096) n = 4096;
    if (dst + n <= 4096) {
        memcpy(&gc_tmem[dst], src, n);
    } else {
        uint32_t first = 4096 - dst;
        memcpy(&gc_tmem[dst], src, first);
        memcpy(&gc_tmem[0], src + first, n - first);
    }
}

static inline uint32_t gc_bytes_for(uint32_t texels, uint8_t siz) {
    return siz == 0 ? (texels + 1) >> 1 : texels << (siz - 1);
}

static inline bool gc_timg_ok(const char *what) {
    uint32_t a = (uint32_t) (uintptr_t) gc_timg.addr;
    if (a >= 0x80000000u && a < 0x81800000u) return true;
    {
        extern void SYS_Report(const char *, ...);
        static int r;
        if (r++ < 12) SYS_Report("tmem %s: bad timg %08x fmt %u siz %u w %u\n", what, a, gc_timg.fmt, gc_timg.siz, gc_timg.width);
    }
    return false;
}

extern int gc_load_log;
static void gc_tmem_load_block(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs) {
    if (!gc_timg_ok("block")) return;
    if (gc_load_log > 0) { extern void SYS_Report(const char *, ...); gc_load_log--; SYS_Report("LB tile %u tmem %u uls %u ult %u lrs %u timg %p siz %u w %u\n", tile, gc_tiles[tile].tmem, uls, ult, lrs, gc_timg.addr, gc_timg.siz, gc_timg.width); }
    uint32_t texels = lrs - uls + 1;
    uint32_t n = gc_bytes_for(texels, gc_timg.siz);
    if (n > 4096) n = 4096;
    const uint8_t *src = gc_timg.addr + gc_bytes_for(ult * gc_timg.width + uls, gc_timg.siz);
    gc_tmem_put(gc_tiles[tile].tmem * 8u, src, n);
    gc_note_load(gc_tiles[tile].tmem * 8u, src, n);
    gc_note_ramload(gc_tiles[tile].tmem * 8u, src, 0, texels, 1, gc_timg.siz, 0);
}

static void gc_tmem_load_tile(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t lrt) {
    if (!gc_timg_ok("tile")) return;
    uint32_t s0 = uls >> 2, t0 = ult >> 2, s1 = lrs >> 2, t1 = lrt >> 2;
    if (s1 < s0 || t1 < t0) return;
    uint32_t src_pitch = gc_bytes_for(gc_timg.width, gc_timg.siz);
    uint32_t n = gc_bytes_for(s1 - s0 + 1, gc_timg.siz);
    uint32_t pitch = gc_tiles[tile].line * 8u;
    if (gc_timg.siz == 3) pitch *= 2;
    if (pitch == 0) pitch = (n + 7) & ~7u;
    uint32_t dst = gc_tiles[tile].tmem * 8u;
    for (uint32_t t = t0; t <= t1 && (t - t0) * pitch < 4096; t++) {
        gc_tmem_put(dst + (t - t0) * pitch, gc_timg.addr + t * src_pitch + gc_bytes_for(s0, gc_timg.siz), n);
    }
    // a tile load is not a straight copy: identify it by hash only
    gc_note_load(dst, NULL, (t1 - t0 + 1) * pitch);
    gc_note_ramload(dst, gc_timg.addr + t0 * src_pitch + gc_bytes_for(s0, gc_timg.siz), src_pitch, s1 - s0 + 1, t1 - t0 + 1, gc_timg.siz, 1);
}

// TLUT entries sit 4x apart in real TMEM (quadrupled); keep them packed:
// palette bank p of a CI4 tile then starts at 0x800 + p * 32.
// LoadTLUT takes s coordinates like LoadTile: entries uls..lrs of the texture
// image (GoldenEye keeps each palette right after its image and passes the
// image size as uls).
static void gc_tmem_load_tlut(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs) {
    if (!gc_timg_ok("tlut")) return;
    if (gc_load_log > 0) { extern void SYS_Report(const char *, ...); gc_load_log--; SYS_Report("LT tile %u tmem %u uls %u lrs %u timg %p siz %u\n", tile, gc_tiles[tile].tmem, uls, lrs, gc_timg.addr, gc_timg.siz); }
    if (lrs < uls) return;
    uint32_t entries = lrs - uls + 1;
    uint32_t taddr = gc_tiles[tile].tmem * 8u;
    uint32_t dst = 0x800 + (taddr >= 0x800 ? (taddr - 0x800) / 4 : 0);
    if (entries > 256) entries = 256;
    // The source is (ult * image width + uls) entries in: GoldenEye puts the
    // palette right after the pixels and, for big textures, reaches it with
    // ult because uls is only 10 bits.
    const uint8_t *src = gc_timg.addr + (ult * gc_timg.width + uls) * 2;
    gc_tmem_put(dst, src, entries * 2);
    gc_note_load(dst, src, entries * 2);
}

// GLideN64 / Rice texture checksum ("RiceCRC32"), over big-endian RAM rows.
static uint32_t gc_rice_crc32(const uint8_t *src, int width, int height, int size, int stride) {
    uint32_t crc = 0;
    int bpl = (width << size) >> 1;
    if (bpl < 4) { src = src - 4 + bpl; bpl = 4; }
    for (int y = height - 1; y >= 0; y--) {
        uint32_t esi = 0;
        for (int x = bpl - 4; x >= 0; x -= 4) {
            esi = ((uint32_t) src[x] << 24 | (uint32_t) src[x + 1] << 16 | (uint32_t) src[x + 2] << 8 | src[x + 3]) ^ (uint32_t) x;
            crc = (crc << 4) + ((crc >> 28) & 15);
            crc += esi;
        }
        esi ^= (uint32_t) y;
        crc += esi;
        src += stride;
    }
    return crc;
}

// Hi-res name of the texture a tile draws: crc of its RAM rows and, for CI,
// of the palette entries it uses. Returns false if the source is unknown.
static bool gc_hires_crc(const struct GcTile *t, uint32_t tlut_mode, uint32_t *crc, uint32_t *palcrc, uint32_t *palcrc_alt) {
    uint32_t base = t->tmem * 8u;
    const struct GcRamLoad *r = NULL;
    for (int i = gc_nramloads - 1; i >= 0; i--) {
        if (gc_ramloads[i].dst == base || (!gc_ramloads[i].tile_load && gc_ramloads[i].dst <= base && base < gc_ramloads[i].dst + gc_bytes_for(gc_ramloads[i].w, gc_ramloads[i].siz))) { r = &gc_ramloads[i]; break; }
    }
    if (r == NULL || r->ram == NULL) return false;
    const uint8_t *addr; int width, height, bpl;
    if (r->tile_load) {
        addr = r->ram; bpl = r->bpl;
        width = r->w; if (r->siz > t->siz) width <<= r->siz - t->siz;
        height = r->h;
    } else {
        addr = r->ram + (base - r->dst);
        int tw = ((t->lrs - t->uls) >> 2) + 1, th = ((t->lrt - t->ult) >> 2) + 1;
        int mw = t->masks ? 1 << t->masks : tw, mh = t->maskt ? 1 << t->maskt : th;
        width = ((t->cms & G_TX_CLAMP) && tw <= 256) ? (mw < tw ? mw : tw) : mw;
        height = (((t->cmt & G_TX_CLAMP) && th <= 256) || mh > 256) ? (mh < th ? mh : th) : mh;
        bpl = t->siz == 3 ? t->line << 4 : t->line << 3;
    }
    if (width <= 0 || height <= 0) return false;
#ifdef GC_HRESDUMP
    if (t->fmt == G_IM_FMT_CI) {
        extern void SYS_Report(const char *, ...);
        static int dumped;
        if (dumped < 12 && width * height <= 4096) {
            int nb = (height + 2) * bpl; if (nb > 3000) nb = 3000;
            dumped++;
            SYS_Report("HDUMP %d w %d h %d siz %u bpl %d tile %u lrs %u lrt %u ms %u mt %u cms %u cmt %u line %u pal %u ram %p tl %u\n", dumped, width, height, t->siz, bpl, (unsigned) 0, t->lrs, t->lrt, t->masks, t->maskt, t->cms, t->cmt, t->line, t->palette, addr, r->tile_load);
            for (int o = -64; o < nb; o += 48) {
                char hx[100]; int k;
                for (k = 0; k < 48; k++) { static const char *H = "0123456789abcdef"; uint8_t b = addr[o + k]; hx[2*k] = H[b >> 4]; hx[2*k+1] = H[b & 15]; }
                hx[96] = 0;
                SYS_Report("HD%d %d %s\n", dumped, o, hx);
            }
            for (int o = 0; o < 512; o += 48) {
                char hx[100]; int k;
                for (k = 0; k < 48; k++) { static const char *H = "0123456789abcdef"; uint8_t b = gc_tmem[(0x800 + o + k) & 0xFFF]; hx[2*k] = H[b >> 4]; hx[2*k+1] = H[b & 15]; }
                hx[96] = 0;
                SYS_Report("HP%d %d %s\n", dumped, o, hx);
            }
        }
    }
#endif
    *crc = gc_rice_crc32(addr, width, height, t->siz, bpl);
    *palcrc = *palcrc_alt = 0;
    if (t->siz < 2 && (tlut_mode != G_TT_NONE || t->fmt == G_IM_FMT_CI)) {
        int cimax = 0;
        for (int y = 0; y < height; y++) {
            const uint8_t *row = addr + y * bpl;
            if (t->siz == 1) { for (int x = 0; x < width; x++) if (row[x] > cimax) cimax = row[x]; }
            else { for (int x = 0; x < width / 2; x++) { int a = row[x] >> 4, b = row[x] & 15; if (a > cimax) cimax = a; if (b > cimax) cimax = b; } }
        }
        const uint8_t *pal = &gc_tmem[0x800 + (t->siz == 0 ? t->palette * 32u : 0)];
        uint8_t sw[512];
        int n = (cimax + 1) * 2; if (n < 4) n = 4;
        for (int i = 0; i < n && i < 512; i += 4) { sw[i] = pal[i + 2]; sw[i + 1] = pal[i + 3]; sw[i + 2] = pal[i]; sw[i + 3] = pal[i + 1]; }
        *palcrc = gc_rice_crc32(pal, cimax + 1, 1, 2, 512);
        *palcrc_alt = gc_rice_crc32(sw, cimax + 1, 1, 2, 512);
    }
    return true;
}

static inline uint8_t gc_tm8(uint32_t a) { return gc_tmem[a & 0xFFF]; }
static inline uint16_t gc_tm16(uint32_t a) { return (uint16_t) (gc_tm8(a) << 8 | gc_tm8(a + 1)); }

static inline void gc_px16(uint8_t *o, uint16_t c, bool ia16) {
    if (ia16) {
        o[0] = o[1] = o[2] = c >> 8;
        o[3] = c & 0xFF;
    } else {
        o[0] = SCALE_5_8(c >> 11);
        o[1] = SCALE_5_8((c >> 6) & 0x1F);
        o[2] = SCALE_5_8((c >> 1) & 0x1F);
        o[3] = (c & 1) ? 255 : 0;
    }
}

// Decode a tile from TMEM. Returns false if the tile has no sensible size.
static uint8_t gc_tex_buf[64 * 1024 * 4 / 4];
static uint32_t gc_fill_wlimit = 0xFFFFFFFFu; // texels from this column on read as 0 (see gc_tmem_decode)
// Per-frame memo of image hashes (cleared by bumping the frame number).
#define GC_HMEMO 1024
struct GcHashMemo { const uint8_t *src; uint32_t bytes, salt, frame, key, maxi, sig; };
static struct GcHashMemo gc_hmemo[GC_HMEMO];
static uint32_t gc_hmemo_frame = 1;

// Hash an image. Small ones (the blood drip, screen effects) are redrawn every
// frame at the same address, so every byte counts; big ones use 256 spread
// samples. Two independent lanes keep the multiply chain short on the PPC.
static uint32_t gc_hash_bytes(const uint8_t *src, uint32_t bytes, uint32_t key) {
    if (bytes <= 16384) {
        uint32_t a = key, b = key ^ 0x9E3779B9u, i = 0;
        for (; i + 8 <= bytes; i += 8) {
            uint32_t w0, w1;
            __builtin_memcpy(&w0, src + i, 4);
            __builtin_memcpy(&w1, src + i + 4, 4);
            a = (a ^ w0) * 16777619u;
            b = (b ^ w1) * 16777619u;
        }
        for (; i < bytes; i++) a = (a ^ src[i]) * 16777619u;
        return a ^ (b * 2654435761u);
    }
    uint32_t k2 = key, step = bytes / 256;
    for (uint32_t i = 0; i < 256; i++) {
        k2 = (k2 ^ (src[i * step] << 8 | src[i * step + step / 2])) * 16777619u;
    }
    return k2;
}

static bool gc_tmem_decode(const struct GcTile *t, uint32_t tlut_mode, uint32_t *pw, uint32_t *ph,
                           uint32_t *phash) {
#ifdef GC_PERF_REPORT
    extern uint32_t gc_last_slow; gc_last_slow = 0;
#endif
    uint32_t w = ((uint32_t) (t->lrs - t->uls) >> 2) + 1;
    uint32_t h = ((uint32_t) (t->lrt - t->ult) >> 2) + 1;
    if (t->lrs < t->uls) w = 1;
    if (t->lrt < t->ult) h = 1;
    // A wrapping tile repeats every 2^mask texels; the image is that big.
    if (t->masks && !(t->cms & G_TX_CLAMP)) w = 1u << t->masks;
    if (t->maskt && !(t->cmt & G_TX_CLAMP)) h = 1u << t->maskt;
    if (t->masks && (t->cms & G_TX_CLAMP) && w > (1u << t->masks) && (t->cms & 1) == 0) {
        // clamp beyond the mask: keep the tile size
    }
    uint32_t w_tile = w; // what the tile itself covers (the widening below adds stale TMEM)
#ifndef GC_NOLINEWRAP
    // Neither clamped nor masked, the RDP does not limit a coordinate at all:
    // it addresses TMEM straight along the row. Guards' guns use 1-texel-wide
    // tiles over 8-texel rows (the KF7's wood, Dam): the whole row shows on
    // the N64, a stretched first column here (white stripes).
    if (!t->masks && !(t->cms & G_TX_CLAMP) && t->line) {
        uint32_t lp = t->line * 8u, lw;
        lw = t->siz == 0 ? lp * 2 : t->siz == 1 ? lp : t->siz == 2 ? lp / 2 : lp / 2; // RGBA32 rows are split: 4 bytes per texel over 2 halves
        if (lw > w) w = lw;
    }
    if (!t->maskt && !(t->cmt & G_TX_CLAMP) && t->line) {
        uint32_t lp = t->line * 8u * (t->siz == 3 ? 2 : 1), base = t->tmem * 8u;
        for (int li = 0; li < gc_nloads; li++) {
            const struct GcLoad *l = &gc_loads[li];
            if (base >= l->dst && base < l->dst + l->n) {
                uint32_t rows = (l->dst + l->n - base) / lp;
                if (rows > h) h = rows;
                break;
            }
        }
    }
#endif
    if (w > 1024) w = 1024;
    if (h > 1024) h = 1024;
    while (w * h * 4 > sizeof(gc_tex_buf)) {
        if (h > 1) h >>= 1; else w >>= 1;
    }
    uint32_t pitch = t->line * 8u;
    if (t->siz == 3) pitch *= 2;
    if (pitch == 0) pitch = (gc_bytes_for(w, t->siz) + 7) & ~7u;
    uint32_t base = t->tmem * 8u;
    bool ia_tlut = tlut_mode == G_TT_IA16;

    // Columns past the tile's own width hold whatever earlier textures left
    // in TMEM (GoldenEye's guns sample them: "inherited" junk on the N64 that
    // changes with draw order). Draw them as colour index 0 instead, which is
    // what they hold when the TMEM there was clear: steady, and dark on the
    // guns, as the N64 shows them most of the time. Hash only the real part.
    if (w_tile > w) w_tile = w;
    gc_fill_wlimit = w_tile;
    // hash what the tile reads
    uint32_t hsh = 2166136261u ^ (t->fmt << 8 | t->siz << 4 | t->palette) ^ (w << 20) ^ (h << 10) ^ pitch;
    *pw = w;
    *ph = h;
    {
        // Fast path: the tile lies inside one straight copy from RAM (and its
        // palette inside another): name it by those addresses plus a few
        // sampled words, which catches textures rewritten in place.
        uint32_t bytes = (h - 1) * pitch + gc_bytes_for(w_tile, t->siz);
        const struct GcLoad *img = gc_find_load(base, bytes);
#ifdef GC_NOFASTTEX
        img = NULL;
#endif
        if (img && img->src) {
            const uint8_t *src = img->src + (base - img->dst);
            uint32_t maxi = 255;
            // Small images are hashed whole, so their key is their content
            // alone: the game's texture pool moves the same picture around.
            uint32_t key = bytes <= 16384 ? hsh : hsh ^ (uint32_t) (uintptr_t) src * 2654435761u;
            key = (key ^ (src[0] << 24 | src[1] << 16 | src[bytes / 2] << 8 | src[bytes - 1])) * 16777619u;
            {
                // The same image is usually loaded several times a frame (each
                // split-screen view, each model part): hash it once per frame.
                uint32_t slot = ((uint32_t) (uintptr_t) src ^ bytes * 40503u ^ hsh) & (GC_HMEMO - 1);
                struct GcHashMemo *m = &gc_hmemo[slot];
                // 8 words sampled across the picture: if the memory was refilled
                // with another picture they differ. The memo then lasts across
                // frames (re-hashing every texture in view 30 times a second
                // took ~4 ms a frame in 4-player split-screen); a full re-hash
                // every 128 frames stays as a safety net.
                uint32_t sig = 0x811C9DC5u;
                for (uint32_t q = 0; q < 8; q++) {
                    uint32_t o = (bytes >= 4 ? (bytes - 4) * q / 7 : 0) & ~3u;
                    sig = (sig ^ (src[o] << 24 | src[o + 1] << 16 | src[o + 2] << 8 | src[o + 3])) * 16777619u;
                }
                if (m->src == src && m->bytes == bytes && m->salt == hsh && m->sig == sig &&
                    (uint32_t) (gc_hmemo_frame - m->frame) < 128u) {
                    key = m->key;
                    maxi = m->maxi;
                } else {
                    key = gc_hash_bytes(src, bytes, key);
                    maxi = 255;
                    if (t->siz == 1 && bytes <= 16384) {
                        // highest colour index the picture uses
                        uint32_t mx = 0;
                        for (uint32_t i = 0; i < bytes; i++) if (src[i] > mx) mx = src[i];
                        maxi = mx;
                    }
                    m->src = src; m->bytes = bytes; m->salt = hsh; m->frame = gc_hmemo_frame; m->key = key; m->maxi = maxi; m->sig = sig;
                }
            }
            if (t->fmt == G_IM_FMT_CI || (t->siz == 2 && tlut_mode != G_TT_NONE)) {
                uint32_t pa = 0x800 + (t->siz == 0 ? t->palette * 32u : 0);
                // only the colours the picture uses must have been loaded: the
                // game often loads a short palette, and asking for all 256
                // colours sent most CI textures down the slow path
                const struct GcLoad *pal = gc_find_load(pa, t->siz == 0 ? 32 : (maxi + 1) * 2);
                if (!pal || !pal->src) {
                    goto slow;
                }
                {
                    // Hash the palette itself, not just where it came from:
                    // screens reuse the same memory for new palettes. Only the
                    // colours the picture uses count: a short palette load
                    // leaves the rest of TMEM holding stale colours.
                    const uint8_t *pp = pal->src + (pa - pal->dst);
                    uint32_t pn = t->siz == 0 ? 32 : (maxi + 1) * 2;
                    // palettes are memoised like pictures (sampled words + a
                    // full re-hash every 128 frames)
                    static struct { const uint8_t *pp; uint32_t pn, sig, frame, h; } pm[256];
                    uint32_t psig = 0x811C9DC5u, ph;
                    for (uint32_t q = 0; q < 4; q++) {
                        uint32_t o = (pn >= 4 ? (pn - 4) * q / 3 : 0) & ~3u;
                        psig = (psig ^ (pp[o] << 24 | pp[o + 1] << 16 | pp[o + 2] << 8 | pp[o + 3])) * 16777619u;
                    }
                    {
                        uint32_t ps = ((uint32_t) (uintptr_t) pp >> 5 ^ pn * 40503u) & 255;
                        if (pm[ps].pp == pp && pm[ps].pn == pn && pm[ps].sig == psig && (uint32_t) (gc_hmemo_frame - pm[ps].frame) < 128u) {
                            ph = pm[ps].h;
                        } else {
                            ph = 0x811C9DC5u;
                            for (uint32_t i = 0; i + 4 <= pn; i += 4) {
                                ph = (ph ^ (pp[i] << 24 | pp[i + 1] << 16 | pp[i + 2] << 8 | pp[i + 3])) * 16777619u;
                            }
                            pm[ps].pp = pp; pm[ps].pn = pn; pm[ps].sig = psig; pm[ps].frame = gc_hmemo_frame; pm[ps].h = ph;
                        }
                    }
                    key = (key ^ ph) * 16777619u;
                }
                key ^= ia_tlut ? 0x9E3779B9u : 0;
            }
            *phash = key | 1u; // never 0
#ifdef GC_DEBUG
            { extern uint32_t gc_tm_fast; gc_tm_fast++; }
#endif
            return true;
        }
    }
slow:
#ifdef GC_PERF_REPORT
    { extern uint32_t gc_last_slow; gc_last_slow = 1; }
#endif
#ifdef GC_DEBUG
    { extern uint32_t gc_tm_slow; gc_tm_slow++; }
    {
        extern void SYS_Report(const char *, ...); static uint32_t seen[48]; static int ns;
        uint32_t bytes = (h - 1) * pitch + gc_bytes_for(w_tile, t->siz);
        const struct GcLoad *img = gc_find_load(base, bytes);
        uint32_t k = t->fmt << 28 | t->siz << 26 | w << 13 | h;
        int f = 0; for (int q = 0; q < ns; q++) if (seen[q] == k) f = 1;
        if (!f && ns < 48) { seen[ns++] = k; SYS_Report("TMSLOW fmt %u siz %u %ux%u wt %u pitch %u tmem %u loads %d img %s src %s\n", t->fmt, t->siz, w, h, w_tile, pitch, base, gc_nloads, img ? "found" : "none", img && img->src ? "ok" : "null"); }
    }
#endif
    {
        // TMEM untouched since the same tile was last hashed: same answer
        // (a texture is often imported again for every draw that uses it)
        if (m_gen == gc_tmem_gen && m_salt == hsh && m_base == base && m_tlut == tlut_mode) {
            *phash = m_hash;
            return true;
        }
        m_gen = gc_tmem_gen; m_salt = hsh; m_base = base; m_tlut = tlut_mode;
    }
    {
        uint32_t row = gc_bytes_for(w_tile, t->siz), mx = 0;
        for (uint32_t y = 0; y < h; y++) {
            uint32_t a = base + y * pitch;
            if ((a & 3) == 0 && ((a + row + 3) & ~0xFFFu) == 0 && (row & 3) == 0) {
                // the row lies in TMEM without wrapping: read whole words
                const uint8_t *q = &gc_tmem[a];
                for (uint32_t x = 0; x < row; x += 4) {
                    uint32_t w4;
                    __builtin_memcpy(&w4, q + x, 4); // big-endian: same order as below
                    hsh = (hsh ^ w4) * 16777619u;
                    if (t->siz == 1) {
                        uint32_t b0 = w4 >> 24, b1 = (w4 >> 16) & 0xFF, b2 = (w4 >> 8) & 0xFF, b3 = w4 & 0xFF;
                        if (b0 > mx) mx = b0;
                        if (b1 > mx) mx = b1;
                        if (b2 > mx) mx = b2;
                        if (b3 > mx) mx = b3;
                    }
                }
                continue;
            }
            for (uint32_t x = 0; x < row; x += 4) {
                uint32_t b0 = gc_tm8(a + x), b1 = gc_tm8(a + x + 1), b2 = gc_tm8(a + x + 2), b3 = gc_tm8(a + x + 3);
                hsh = (hsh ^ (b0 << 24 | b1 << 16 | b2 << 8 | b3)) * 16777619u;
                if (t->siz == 1) {
                    if (b0 > mx) mx = b0;
                    if (b1 > mx) mx = b1;
                    if (b2 > mx) mx = b2;
                    if (b3 > mx) mx = b3;
                }
            }
        }
        if (t->fmt == G_IM_FMT_CI || (t->siz == 2 && tlut_mode != G_TT_NONE)) {
            uint32_t pa = 0x800 + (t->siz == 0 ? t->palette * 32u : 0);
            uint32_t pn = t->siz == 0 ? 32 : (t->siz == 1 ? (mx + 1) * 2 : 512);
            for (uint32_t x = 0; x < pn; x += 2) hsh = (hsh ^ gc_tm16(pa + x)) * 16777619u;
            hsh ^= ia_tlut ? 0x9E3779B9u : 0;
        }
    }
    *phash = hsh & ~1u;
    m_hash = hsh & ~1u;
    return true;
}

static void gc_tmem_fill(const struct GcTile *t, uint32_t tlut_mode, uint32_t w, uint32_t h) {
    uint32_t pitch = t->line * 8u;
    if (t->siz == 3) pitch *= 2;
    if (pitch == 0) pitch = (gc_bytes_for(w, t->siz) + 7) & ~7u;
    uint32_t base = t->tmem * 8u;
    bool ia_tlut = tlut_mode == G_TT_IA16;
    uint8_t *o = gc_tex_buf;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t row = base + y * pitch;
        for (uint32_t x = 0; x < w; x++, o += 4) {
            if (x >= gc_fill_wlimit) {
                // past the tile's own texels: index / value 0 (see gc_tmem_decode)
                if (tlut_mode != G_TT_NONE && (t->fmt == G_IM_FMT_CI || t->siz == 2)) {
                    gc_px16(o, gc_tm16(0x800 + (t->siz == 0 ? t->palette * 32u : 0)), ia_tlut);
                } else {
                    o[0] = o[1] = o[2] = o[3] = 0;
                }
                continue;
            }
            switch (t->fmt) {
                case G_IM_FMT_RGBA:
                    if (t->siz == 3) {
                        uint32_t a = row + x * 4;
                        o[0] = gc_tm8(a); o[1] = gc_tm8(a + 1); o[2] = gc_tm8(a + 2); o[3] = gc_tm8(a + 3);
                    } else if (tlut_mode != G_TT_NONE) {
                        // RDP: with the TLUT on, a 16-bit texel's top byte is a palette index
                        gc_px16(o, gc_tm16(0x800 + (gc_tm16(row + x * 2) >> 8) * 2u), ia_tlut);
                    } else {
                        gc_px16(o, gc_tm16(row + x * 2), false);
                    }
                    break;
                case G_IM_FMT_IA:
                    if (t->siz == 0) {
                        uint8_t b = gc_tm8(row + (x >> 1));
                        uint8_t n = (x & 1) ? (b & 15) : (b >> 4);
                        o[0] = o[1] = o[2] = SCALE_3_8(n >> 1);
                        o[3] = (n & 1) ? 255 : 0;
                    } else if (t->siz == 1) {
                        uint8_t b = gc_tm8(row + x);
                        o[0] = o[1] = o[2] = SCALE_4_8(b >> 4);
                        o[3] = SCALE_4_8(b & 15);
                    } else if (tlut_mode != G_TT_NONE) {
                        gc_px16(o, gc_tm16(0x800 + (gc_tm16(row + x * 2) >> 8) * 2u), ia_tlut);
                    } else {
                        uint16_t c = gc_tm16(row + x * 2);
                        o[0] = o[1] = o[2] = c >> 8;
                        o[3] = c & 0xFF;
                    }
                    break;
                case G_IM_FMT_I:
                    if (t->siz == 0) {
                        uint8_t b = gc_tm8(row + (x >> 1));
                        uint8_t n = (x & 1) ? (b & 15) : (b >> 4);
                        o[0] = o[1] = o[2] = o[3] = SCALE_4_8(n);
                    } else {
                        uint8_t b = gc_tm8(row + x);
                        o[0] = o[1] = o[2] = o[3] = b;
                    }
                    break;
                case G_IM_FMT_CI:
                    if (tlut_mode == G_TT_NONE) {
                        // TLUT off: the RDP uses the raw index as an intensity (like I4/I8)
                        uint8_t b = t->siz == 0 ? gc_tm8(row + (x >> 1)) : gc_tm8(row + x);
                        if (t->siz == 0) {
                            uint8_t n = (x & 1) ? (b & 15) : (b >> 4);
                            b = SCALE_4_8(n);
                        }
                        o[0] = o[1] = o[2] = o[3] = b;
                    } else if (t->siz == 0) {
                        uint8_t b = gc_tm8(row + (x >> 1));
                        uint8_t n = (x & 1) ? (b & 15) : (b >> 4);
                        gc_px16(o, gc_tm16(0x800 + t->palette * 32u + n * 2u), ia_tlut);
                    } else {
                        uint8_t b = gc_tm8(row + x);
                        gc_px16(o, gc_tm16(0x800 + b * 2u), ia_tlut);
                    }
                    break;
                default:
                    o[0] = o[1] = o[2] = o[3] = 255;
                    break;
            }
#if defined(GC_TEXWHITE) || defined(GC_CCDEBUG)
            o[0] = o[1] = o[2] = o[3] = 255;
#endif
        }
    }
}

static inline float gc_shift_factor(uint8_t s) {
    if (s == 0) return 1.0f;
    if (s <= 10) return 1.0f / (float) (1u << s);
    return (float) (1u << (16 - s));
}

#endif
