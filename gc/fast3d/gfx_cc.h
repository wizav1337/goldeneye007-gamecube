#ifndef GFX_CC_H
#define GFX_CC_H

#include <stdint.h>
#include <stdbool.h>

// Colour combiner sources as stored in rdp.combine_mode (4 bits each).
// The first eight keep SM64's values.
enum {
    CC_0,
    CC_TEXEL0,
    CC_TEXEL1,
    CC_PRIM,
    CC_SHADE,
    CC_ENV,
    CC_TEXEL0A,
    CC_LOD,
    CC_1,
    CC_COMBINED,
    CC_COMBINEDA,
    CC_TEXEL1A,
    CC_PRIMA,
    CC_SHADEA,
    CC_ENVA,
    CC_PRIMLOD
};

// Shader items (4 bits each in a shader id). Inputs are per-vertex colours
// computed on the CPU (prim, shade, env, lod and their alpha variants).
enum {
    SHADER_0,
    SHADER_INPUT_1,
    SHADER_INPUT_2,
    SHADER_INPUT_3,
    SHADER_INPUT_4,
    SHADER_TEXEL0,
    SHADER_TEXEL0A,
    SHADER_TEXEL1,
    SHADER_1,
    SHADER_COMBINED,
    SHADER_COMBINEDA,
    SHADER_TEXEL1A
};

#define SHADER_OPT_ALPHA (1 << 0)
#define SHADER_OPT_FOG (1 << 1)
#define SHADER_OPT_TEXTURE_EDGE (1 << 2)
#define SHADER_OPT_NOISE (1 << 3)
#define SHADER_OPT_2CYC (1 << 4)

// Row r of a combiner: 0 = cycle 1 rgb, 1 = cycle 1 alpha, 2 = cycle 2 rgb, 3 = cycle 2 alpha.
// Slot s: (a - b) * c + d.
static inline uint8_t cc_get(uint64_t id, int row, int slot) {
    return (uint8_t) ((id >> (row * 16 + slot * 4)) & 0xF);
}

struct CCFeatures {
    uint8_t c[4][4];
    bool opt_alpha;
    bool opt_fog;
    bool opt_texture_edge;
    bool opt_noise;
    bool opt_2cyc;
    bool used_textures[2];
    int num_inputs;
};

#ifdef __cplusplus
extern "C" {
#endif

void gfx_cc_get_features(uint64_t shader_id, uint32_t opts, struct CCFeatures *cc_features);

#ifdef __cplusplus
}
#endif

#endif
