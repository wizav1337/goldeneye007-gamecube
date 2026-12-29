#include "gfx_cc.h"

void gfx_cc_get_features(uint64_t shader_id, uint32_t opts, struct CCFeatures *cc_features) {
    int rows;

    cc_features->opt_alpha = (opts & SHADER_OPT_ALPHA) != 0;
    cc_features->opt_fog = (opts & SHADER_OPT_FOG) != 0;
    cc_features->opt_texture_edge = (opts & SHADER_OPT_TEXTURE_EDGE) != 0;
    cc_features->opt_noise = (opts & SHADER_OPT_NOISE) != 0;
    cc_features->opt_2cyc = (opts & SHADER_OPT_2CYC) != 0;

    cc_features->used_textures[0] = false;
    cc_features->used_textures[1] = false;
    cc_features->num_inputs = 0;

    rows = cc_features->opt_2cyc ? 4 : 2;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            uint8_t v = i < rows ? cc_get(shader_id, i, j) : SHADER_0;
            cc_features->c[i][j] = v;
            if (i >= rows) {
                continue;
            }
            if ((i & 1) && !cc_features->opt_alpha) {
                continue;
            }
            if (v >= SHADER_INPUT_1 && v <= SHADER_INPUT_4 && v > cc_features->num_inputs) {
                cc_features->num_inputs = v;
            }
            if (v == SHADER_TEXEL0 || v == SHADER_TEXEL0A) {
                cc_features->used_textures[0] = true;
            }
            if (v == SHADER_TEXEL1 || v == SHADER_TEXEL1A) {
                cc_features->used_textures[1] = true;
            }
        }
    }
}
