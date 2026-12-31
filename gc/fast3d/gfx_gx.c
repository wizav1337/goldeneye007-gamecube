/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
#ifdef TARGET_GX

#include <malloc.h>
#ifndef GC_CLEARCOL
#define GC_CLEARCOL ((GXColor){ 0, 0, 0, 0xff })
#endif
#include <stdlib.h>
#include <string.h>

#include <ultra64.h>
#include "macros.h" // for UNUSED

#include "gfx_cc.h"
#include "gfx_rendering_api.h"
#include "gfx_gx_wm.h"

#define TEXTURE_POOL_SIZE 4096
#define DEFAULT_FIFO_SIZE 256 * 1024

// shaders
struct ShaderProgram {
    uint64_t shader_id;
    uint32_t shader_opts;
    uint32_t program_id;
    uint8_t num_floats;
    struct CCFeatures cc_features;
};

static struct ShaderProgram shader_program_pool[256];
static uint16_t shader_program_pool_size;
static int sm_dirty_y0 = 1 << 30, sm_dirty_y1 = -1; // EFB rows drawn in 3-D since the last pass
static int sc_y0, sc_y1 = 1 << 30;                   // current scissor rows (EFB)
static bool last_use_alpha;
static int last_sc[4];
static void gx_smooth_flush(void);

static uint16_t current_shader;

// textures
static uint32_t texture_index;
static uint32_t texture_units[2];
static uint32_t current_texture;

static GXTexObj texture_pool[TEXTURE_POOL_SIZE];

struct TextureStorage {
    uint16_t *data;
};

static struct TextureStorage texture_storage[TEXTURE_POOL_SIZE];
static uint16_t *deferred_texture_frees[TEXTURE_POOL_SIZE];
static size_t deferred_texture_free_count;

static unsigned char gp_fifo[DEFAULT_FIFO_SIZE] __attribute__((aligned(32)));

// Two near planes. Depth-tested scenery uses GX_NEAR_PLANE, a little under the
// game's own 10, which keeps depth precise far away (at 1, distant overlapping
// surfaces on Dam flickered). Draws without a depth test - the held gun - use
// GX_NEAR_CLOSE: nothing on a gun held right in front of Bond is cut, and with
// no depth test its precision doesn't matter.
#ifndef GX_NEAR_CLOSE
#define GX_NEAR_CLOSE 1.0f
#endif
#ifndef GX_NEAR_PLANE
#define GX_NEAR_PLANE 8.0f
#endif
#define GX_FAR_PLANE 1000000.0f // beyond any level: the N64 drew distant hills that 24000 cut off
#define GX_DECAL_BIAS 0.0001f
#define GX_TEXTURE_EDGE_ALPHA_THRESHOLD 76

static Mtx44 gx_perspective_mtx; // 3D feeds -w as z, GX divides by real w
static Mtx44 gx_perspective_close_mtx; // the same with the GX_NEAR_CLOSE near plane
static Mtx44 gx_ortho_mtx;       // 2D/HUD: pass-through of already-NDC coords

static bool gfx_gx_z_is_from_0_to_1(void)
{
    return true;
}

static void gfx_gx_vertex_array_set_attribs(UNUSED struct ShaderProgram *prg)
{
}

static bool shader_item_is_input(uint8_t item)
{
    return item >= SHADER_INPUT_1 && item <= SHADER_INPUT_4;
}

static int shader_item_input_index(uint8_t item)
{
    return shader_item_is_input(item) ? item - SHADER_INPUT_1 : -1;
}

// ---------------------------------------------------------------------------
// N64 colour combiner -> TEV
//
// Each RDP cycle is (a - b) * c + d for rgb and for alpha. TEV computes
// d + lerp(a, b, c) (op ADD) or d - lerp(a, b, c) (op SUB) per stage, with one
// texture and one raster colour per stage. Registers:
//   PREV  - running result; cycle 2's COMBINED
//   REG0  - scratch for the general 2-stage (a - b) * c + d
//   REG1  - input 2 (second vertex colour), copied in a pre-stage
//   REG2  - TEXEL1, copied in a pre-stage
//   KONST - fog colour (KCOLOR0) and the constant 1 for alpha
// Main stages are ordered with TEXMAP0 and COLOR0A0, so TEXEL0 = TEXC and
// input 1 = RASC.
// ---------------------------------------------------------------------------

static bool features_use(const struct CCFeatures *cc, uint8_t item)
{
    int rows = cc->opt_2cyc ? 4 : 2;
    for (int r = 0; r < rows; r++)
    {
        if ((r & 1) && !cc->opt_alpha)
            continue;
        for (int i = 0; i < 4; i++)
            if (cc->c[r][i] == item)
                return true;
    }
    return false;
}

void gx_set_input_konst(int input, uint32_t rgba)
{
    GXColor c = { rgba >> 24, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, rgba & 0xFF };
    GX_SetTevKColor(input == 2 ? GX_KCOLOR1 : GX_KCOLOR2, c);
}

static uint8_t gx_csrc(uint8_t item)
{
    switch (item)
    {
        case SHADER_1:         return GX_CC_ONE;
        case SHADER_INPUT_1:   return GX_CC_RASC;
        case SHADER_INPUT_2:   return GX_CC_C1;
        case SHADER_INPUT_3:   // only two vertex colours fit: inputs 3 and 4 are
        case SHADER_INPUT_4:   return GX_CC_KONST; // per-draw constants in K1/K2
        case SHADER_TEXEL0:    return GX_CC_TEXC;
        case SHADER_TEXEL0A:   return GX_CC_TEXA;
        case SHADER_TEXEL1:    return GX_CC_C2;
        case SHADER_TEXEL1A:   return GX_CC_A2;
        case SHADER_COMBINED:  return GX_CC_CPREV;
        case SHADER_COMBINEDA: return GX_CC_APREV;
        default:               return GX_CC_ZERO;
    }
}

static uint8_t gx_asrc(uint8_t item)
{
    switch (item)
    {
        case SHADER_1:         return GX_CA_KONST; // KASEL_1
        case SHADER_INPUT_1:   return GX_CA_RASA;
        case SHADER_INPUT_2:   return GX_CA_A1;
        case SHADER_INPUT_3:
        case SHADER_INPUT_4:   return GX_CA_KONST;
        case SHADER_TEXEL0:
        case SHADER_TEXEL0A:   return GX_CA_TEXA;
        case SHADER_TEXEL1:
        case SHADER_TEXEL1A:   return GX_CA_A2;
        case SHADER_COMBINED:
        case SHADER_COMBINEDA: return GX_CA_APREV;
        default:               return GX_CA_ZERO;
    }
}

// How many stages a row needs: 1, or 2 for the general (a - b) * c + d.
static int row_stages(const uint8_t c[4])
{
    if (c[2] == SHADER_0 || c[0] == c[1])
        return 1; // d
    if (c[1] == SHADER_0 || c[1] == c[3] || c[0] == SHADER_0)
        return 1;
    return 2;
}

// Program one part (colour or alpha) of `stage`. part = 0 for the only/first
// stage of a 1-stage row this is the formula; for 2-stage rows: part 0 = a*c + d
// into REG0, part 1 = REG0 - b*c into PREV. pass = true: keep PREV.
static void gx_color_part(uint8_t stage, const uint8_t c[4], int n, int part, bool pass)
{
    uint8_t a = c[0], b = c[1], k = c[2], d = c[3];
    if (pass)
    {
        GX_SetTevColorIn(stage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        return;
    }
    if (k == SHADER_0 || a == b)
    {
        GX_SetTevColorIn(stage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, gx_csrc(d));
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (b == SHADER_0)
    {
        // a * c + d
        GX_SetTevColorIn(stage, GX_CC_ZERO, gx_csrc(a), gx_csrc(k), gx_csrc(d));
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (b == d)
    {
        // lerp(b, a, c)
        GX_SetTevColorIn(stage, gx_csrc(b), gx_csrc(a), gx_csrc(k), GX_CC_ZERO);
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (a == SHADER_0)
    {
        // d - b * c
        GX_SetTevColorIn(stage, GX_CC_ZERO, gx_csrc(b), gx_csrc(k), gx_csrc(d));
        GX_SetTevColorOp(stage, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (n == 2 && part == 0)
    {
        GX_SetTevColorIn(stage, GX_CC_ZERO, gx_csrc(a), gx_csrc(k), gx_csrc(d));
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVREG0);
    }
    else
    {
        GX_SetTevColorIn(stage, GX_CC_ZERO, gx_csrc(b), gx_csrc(k), GX_CC_C0);
        GX_SetTevColorOp(stage, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
}

static void gx_alpha_part(uint8_t stage, const uint8_t c[4], int n, int part, bool pass)
{
    uint8_t a = c[0], b = c[1], k = c[2], d = c[3];
    if (pass)
    {
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        return;
    }
    if (k == SHADER_0 || a == b)
    {
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, gx_asrc(d));
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (b == SHADER_0)
    {
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, gx_asrc(a), gx_asrc(k), gx_asrc(d));
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (b == d)
    {
        GX_SetTevAlphaIn(stage, gx_asrc(b), gx_asrc(a), gx_asrc(k), GX_CA_ZERO);
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (a == SHADER_0)
    {
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, gx_asrc(b), gx_asrc(k), gx_asrc(d));
        GX_SetTevAlphaOp(stage, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    else if (n == 2 && part == 0)
    {
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, gx_asrc(a), gx_asrc(k), gx_asrc(d));
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVREG0);
    }
    else
    {
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, gx_asrc(b), gx_asrc(k), GX_CA_A0);
        GX_SetTevAlphaOp(stage, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
}

enum FogSource
{
    FOG_NONE,
    FOG_OWN_CHANNEL,  // factor has a raster channel of its own
    FOG_INPUT0_ALPHA, // factor travels in the otherwise unused alpha of input 0/1
    FOG_INPUT1_ALPHA,
    FOG_TEXCOORD,     // both alphas busy: factor goes in a texture coordinate that reads a ramp
};

// GX only has two raster channels, so find somewhere to carry the per-vertex fog factor
static enum FogSource fog_source(const struct CCFeatures *cc)
{
    if (!cc->opt_fog)
        return FOG_NONE;
    if (cc->num_inputs < 2)
        return FOG_OWN_CHANNEL;

    bool alpha_used[2] = { false, false };
    if (cc->opt_alpha)
    {
        int rows = cc->opt_2cyc ? 4 : 2;
        for (int r = 1; r < rows; r += 2)
            for (int i = 0; i < 4; i++)
            {
                int input = shader_item_input_index(cc->c[r][i]);
                if (input == 0 || input == 1)
                    alpha_used[input] = true;
            }
    }
    if (!alpha_used[0])
        return FOG_INPUT0_ALPHA;
    if (!alpha_used[1])
        return FOG_INPUT1_ALPHA;
#ifdef GC_NOFOGTC
    return FOG_NONE;
#endif
    return FOG_TEXCOORD;
}

// 256-step ramp (I8): texel s holds s, so a texture coordinate can carry the
// fog factor into the TEV when no colour channel has room for it
static GXTexObj fog_ramp_obj;
static u8 *fog_ramp_data;
static void gx_fog_ramp_init(void)
{
    if (fog_ramp_data != NULL)
        return;
    fog_ramp_data = memalign(32, 256 * 4);
    for (int tx = 0; tx < 32; tx++)          // I8 tiles are 8x4 texels
        for (int row = 0; row < 4; row++)
            for (int x = 0; x < 8; x++)
                fog_ramp_data[tx * 32 + row * 8 + x] = (u8) (tx * 8 + x);
    DCFlushRange(fog_ramp_data, 256 * 4);
    GX_InitTexObj(&fog_ramp_obj, fog_ramp_data, 256, 4, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&fog_ramp_obj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
}

// Both textures used: TEXEL1 gets its own coordinates (its own tile's size,
// shift and offset: explosions put a 4x-scaled fire picture over the smoke)
static inline bool gx_dual_tc(const struct CCFeatures *cc)
{
    return cc->used_textures[0] && cc->used_textures[1];
}

static int gx_num_color_channels(const struct CCFeatures *cc)
{
    int n = cc->num_inputs > 2 ? 2 : cc->num_inputs;
    return fog_source(cc) == FOG_OWN_CHANNEL ? n + 1 : n;
}

// Final stage: mix(previous colour, fog colour, fog factor), alpha untouched
static uint8_t gx_add_fog_stage(const struct CCFeatures *cc, uint8_t stage)
{
    int channel;
    switch (fog_source(cc))
    {
        case FOG_OWN_CHANNEL:  channel = cc->num_inputs; break;
        case FOG_INPUT0_ALPHA: channel = 0; break;
        case FOG_INPUT1_ALPHA: channel = 1; break;
        case FOG_TEXCOORD:
        {
            bool has_tex = cc->used_textures[0] || cc->used_textures[1];
            GX_SetTevOrder(stage, GX_TEXCOORD0 + (has_tex ? 1 : 0) + (gx_dual_tc(cc) ? 1 : 0), GX_TEXMAP2, GX_COLORNULL);
            GX_SetTevKColorSel(stage, GX_TEV_KCSEL_K0);
            GX_SetTevColorIn(stage, GX_CC_CPREV, GX_CC_KONST, GX_CC_TEXA, GX_CC_ZERO);
            GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
            GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
            GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
            return stage + 1;
        }
        default: return stage;
    }
    GX_SetTevOrder(stage, GX_TEXCOORDNULL, GX_TEXMAP_NULL, channel == 0 ? GX_COLOR0A0 : GX_COLOR1A1);
    GX_SetTevKColorSel(stage, GX_TEV_KCSEL_K0);
    GX_SetTevColorIn(stage, GX_CC_CPREV, GX_CC_KONST, GX_CC_RASA, GX_CC_ZERO);
    GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    return stage + 1;
}

// Returns the number of TEV stages used (fog included)
static uint8_t update_tev(struct ShaderProgram *prg)
{
    const struct CCFeatures *cc = &prg->cc_features;
    bool has_tex = cc->used_textures[0] || cc->used_textures[1];
    int num_chans = gx_num_color_channels(cc);
    uint8_t stage = GX_TEVSTAGE0;
    static const uint8_t pass_alpha[4] = { SHADER_0, SHADER_0, SHADER_0, SHADER_COMBINED };
    static const uint8_t one_alpha[4] = { SHADER_0, SHADER_0, SHADER_0, SHADER_1 };

    GX_SetNumChans(num_chans);
    for (int i = 0; i < num_chans; i++)
    {
        GX_SetChanCtrl(GX_COLOR0A0 + i, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX,
                       GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    }

    bool fog_tc = fog_source(cc) == FOG_TEXCOORD;
    const bool dual = gx_dual_tc(cc);
    GX_SetNumTexGens((has_tex ? 1 : 0) + (dual ? 1 : 0) + (fog_tc ? 1 : 0));
    if (has_tex)
    {
        GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    }
    if (dual)
    {
        GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);
    }
    if (fog_tc)
    {
        GX_SetTexCoordGen(GX_TEXCOORD0 + (has_tex ? 1 : 0) + (dual ? 1 : 0), GX_TG_MTX2x4, dual ? GX_TG_TEX2 : GX_TG_TEX1, GX_IDENTITY);
    }

    // Pre-stage: TEXEL1 into REG2
    if (cc->used_textures[1])
    {
        GX_SetTevOrder(stage, dual ? GX_TEXCOORD1 : GX_TEXCOORD0, GX_TEXMAP1, GX_COLORNULL);
        GX_SetTevColorIn(stage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);
        stage++;
    }
    // Pre-stage: input 2 into REG1
    if (cc->num_inputs >= 2)
    {
        GX_SetTevOrder(stage, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR1A1);
        GX_SetTevColorIn(stage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
        GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
        GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG1);
        GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG1);
        stage++;
    }

    int cycles = cc->opt_2cyc ? 2 : 1;
    for (int cyc = 0; cyc < cycles; cyc++)
    {
        const uint8_t *rgb = cc->c[cyc * 2];
        const uint8_t *alpha = cc->opt_alpha ? cc->c[cyc * 2 + 1] : (cyc == 0 ? one_alpha : pass_alpha);
        int nc = row_stages(rgb), na = row_stages(alpha);
        int n = nc > na ? nc : na;
        for (int part = 0; part < n; part++)
        {
            GX_SetTevOrder(stage, cc->used_textures[0] ? GX_TEXCOORD0 : GX_TEXCOORDNULL,
                           cc->used_textures[0] ? GX_TEXMAP0 : GX_TEXMAP_NULL,
                           num_chans > 0 ? GX_COLOR0A0 : GX_COLORNULL);
            GX_SetTevKAlphaSel(stage, GX_TEV_KASEL_1);
            // a 1-stage row is computed in the last stage of the cycle
            gx_color_part(stage, rgb, nc, nc == 2 ? part : 0, nc == 1 && part != n - 1);
            gx_alpha_part(stage, alpha, na, na == 2 ? part : 0, na == 1 && part != n - 1);
            {
                // inputs 3/4 (prim, env, LOD ... constant for the draw) come from
                // the TEV konst registers K1/K2; a stage selects one of each
                int ci = 0, ai = 0;
                for (int q = 0; q < 4; q++) {
                    if (rgb[q] == SHADER_INPUT_3 && !ci) ci = 3; else if (rgb[q] == SHADER_INPUT_4 && !ci) ci = 4;
                    if (alpha[q] == SHADER_INPUT_3 && !ai) ai = 3; else if (alpha[q] == SHADER_INPUT_4 && !ai) ai = 4;
                }
                if (ci) GX_SetTevKColorSel(stage, ci == 3 ? GX_TEV_KCSEL_K1 : GX_TEV_KCSEL_K2);
                if (ai) GX_SetTevKAlphaSel(stage, ai == 3 ? GX_TEV_KASEL_K1_A : GX_TEV_KASEL_K2_A);
            }
            stage++;
        }
    }

    stage = gx_add_fog_stage(cc, stage);
    GX_SetNumTevStages(stage);
    return stage;
}

static void update_vtx_desc(struct ShaderProgram *prg)
{
    bool has_tex = prg->cc_features.used_textures[0] || prg->cc_features.used_textures[1];

    // clear description
    GX_InvVtxCache();
    GX_ClearVtxDesc();
    // we always have a position xyz
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    // rgba colours
    int num_chans = gx_num_color_channels(&prg->cc_features);
    for (int i = 0; i < num_chans; i++)
    {
        GX_SetVtxDesc(GX_VA_CLR0 + i, GX_DIRECT);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0 + i, GX_CLR_RGBA, GX_RGBA8, 0);
    }
    // tex coords
    if (has_tex)
    {
        GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    }
    if (gx_dual_tc(&prg->cc_features))
    {
        GX_SetVtxDesc(GX_VA_TEX1, GX_DIRECT);
        GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0);
    }
    if (fog_source(&prg->cc_features) == FOG_TEXCOORD)
    {
        const int va = gx_dual_tc(&prg->cc_features) ? GX_VA_TEX2 : GX_VA_TEX1;
        GX_SetVtxDesc(va, GX_DIRECT);
        GX_SetVtxAttrFmt(GX_VTXFMT0, va, GX_TEX_ST, GX_F32, 0);
    }
}

static void gfx_gx_load_shader(struct ShaderProgram *new_prg)
{
    current_shader = new_prg->program_id;

    update_vtx_desc(new_prg);

    update_tev(new_prg);

    if (new_prg->cc_features.opt_texture_edge && new_prg->cc_features.opt_alpha)
    {
        // Reject alpha before Z otherwise invisible billboards hide distant shadows
        GX_SetAlphaCompare(GX_GREATER, GX_TEXTURE_EDGE_ALPHA_THRESHOLD, GX_AOP_AND, GX_ALWAYS, 0);
        GX_SetZCompLoc(GX_FALSE);
    }
    else
    {
        GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
        GX_SetZCompLoc(GX_TRUE);
    }
}

static void gfx_gx_unload_shader(UNUSED struct ShaderProgram *old_prg)
{
}

static struct ShaderProgram *gfx_gx_create_and_load_new_shader(uint64_t shader_id, uint32_t opts)
{
    if (shader_program_pool_size == sizeof(shader_program_pool) / sizeof(shader_program_pool[0]))
        shader_program_pool_size = 0; // recycle; every program is rebuilt on load anyway
    int id = shader_program_pool_size;

    struct ShaderProgram *prg = &shader_program_pool[shader_program_pool_size++];

    prg->program_id = id;

    prg->shader_id = shader_id;
    prg->shader_opts = opts;
    gfx_cc_get_features(shader_id, opts, &prg->cc_features);

    prg->num_floats = 4;

    if (prg->cc_features.used_textures[0] || prg->cc_features.used_textures[1])
    {
        prg->num_floats += 2;
    }
    if (gx_dual_tc(&prg->cc_features))
    {
        prg->num_floats += 2; // TEXEL1's own coordinates
    }
    if (prg->cc_features.opt_fog)
    {
        prg->num_floats += 1;
    }
    prg->num_floats += MIN(prg->cc_features.num_inputs, 2); // packed colours

    gfx_gx_load_shader(prg);

    return prg;
}

static struct ShaderProgram *gfx_gx_lookup_shader(uint64_t shader_id, uint32_t opts)
{
    for (uint16_t i = 0; i < shader_program_pool_size; i++)
    {
        if (shader_program_pool[i].shader_id == shader_id && shader_program_pool[i].shader_opts == opts)
        {
            return &shader_program_pool[i];
        }
    }
    return NULL;
}

static void gfx_gx_shader_get_info(struct ShaderProgram *prg, uint8_t *num_inputs, bool used_textures[2])
{
    *num_inputs = prg->cc_features.num_inputs;
    used_textures[0] = prg->cc_features.used_textures[0];
    used_textures[1] = prg->cc_features.used_textures[1];
}

static uint32_t gfx_gx_new_texture(void)
{
    if (texture_index == TEXTURE_POOL_SIZE)
        return 0; // out of textures

    return texture_index++;
}

static void gfx_gx_select_texture(int tile, uint32_t texture_id)
{
    current_texture = texture_id;
    texture_units[tile] = texture_id;

    if (texture_storage[texture_id].data != NULL)
        GX_LoadTexObj(&texture_pool[texture_id], tile == 0 ? GX_TEXMAP0 : GX_TEXMAP1);
}

// from https://github.com/camthesaxman/neverball-wii/blob/master/share/wiigl.c
static uint32_t round_up(uint32_t number, uint32_t multiple)
{
    return ((number + multiple - 1) / multiple) * multiple;
}

// GX can still be reading old texture memory after commands enter the FIFO
static void gx_free_deferred_texture_data(void)
{
    for (size_t i = 0; i < deferred_texture_free_count; i++)
    {
        free(deferred_texture_frees[i]);
    }
    deferred_texture_free_count = 0;
}

static void gx_defer_texture_free(uint16_t *data)
{
    if (data == NULL)
        return;

    if (deferred_texture_free_count == TEXTURE_POOL_SIZE)
    {
        GX_DrawDone();
        gx_free_deferred_texture_data();
    }

    deferred_texture_frees[deferred_texture_free_count++] = data;
}

static void convert_to_rgb5a3(uint16_t *dest, const uint8_t *data, uint32_t width, uint32_t height,
                              uint32_t buffer_width, uint32_t buffer_height)
{
    for (uint32_t x = 0; x < buffer_width; x++)
    {
        uint32_t blockX = x / 4;
        uint32_t remX = x % 4;
        uint32_t srcX = MIN(x, width - 1);

        for (uint32_t y = 0; y < buffer_height; y++)
        {
            uint8_t r, g, b, a;
            uint16_t pixel;
            uint32_t srcY = MIN(y, height - 1);
            uint32_t srcIndex = 4 * (srcX + srcY * width);

            if (data[srcIndex + 3] == 255)
            {
                r = (data[srcIndex + 0] >> 3) & 31;
                g = (data[srcIndex + 1] >> 3) & 31;
                b = (data[srcIndex + 2] >> 3) & 31;
                pixel = (1 << 15) | (r << 10) | (g << 5) | b;
            }
            else
            {
                r = (data[srcIndex + 0] >> 4) & 15;
                g = (data[srcIndex + 1] >> 4) & 15;
                b = (data[srcIndex + 2] >> 4) & 15;
                a = (data[srcIndex + 3] >> 5) & 7;
                pixel = (a << 12) | (r << 8) | (g << 4) | b;
            }

            uint32_t blockY = y / 4;
            uint32_t remY = y % 4;
            uint32_t index = 16 * (blockX + blockY * buffer_width / 4) + (remY * 4 + remX);
            dest[index] = pixel;
        }
    }
}

// Grey textures (GoldenEye's many I4/I8/IA8 images: glass, smoke, light
// beams, rails, fonts) go to the GPU in GX's own intensity formats: exact
// instead of squeezed through RGB5A3, and a half or a quarter of the memory,
// so more of the level stays resident and less is uploaded again.
enum { TXF_RGB5A3, TXF_I4, TXF_I8, TXF_IA4, TXF_IA8 };
static int tex_pick_format(const uint8_t *p, int w, int h)
{
    int n = w * h, gray = 1, aeqi = 1, four = 1;
    for (int i = 0; i < n; i++, p += 4)
    {
        if (p[0] != p[1] || p[0] != p[2]) { gray = 0; break; }
        if (p[3] != p[0]) aeqi = 0;
        if ((p[0] >> 4) * 17 != p[0] || (p[3] >> 4) * 17 != p[3]) four = 0;
    }
    if (!gray) return TXF_RGB5A3;
    if (aeqi) return four ? TXF_I4 : TXF_I8;
    return four ? TXF_IA4 : TXF_IA8;
}
static const struct { u8 gx, bw, bh, bpp; } txf_info[5] = {
    { GX_TF_RGB5A3, 4, 4, 16 }, { GX_TF_I4, 8, 8, 4 }, { GX_TF_I8, 8, 4, 8 }, { GX_TF_IA4, 8, 4, 8 }, { GX_TF_IA8, 4, 4, 16 },
};
static uint32_t txf_level_size(int f, int w, int h)
{
    return round_up(round_up(w, txf_info[f].bw) * round_up(h, txf_info[f].bh) * txf_info[f].bpp / 8, 32);
}
static void convert_gray(int f, uint8_t *dest, const uint8_t *data, int width, int height)
{
    const int bw = txf_info[f].bw, bh = txf_info[f].bh;
    const int W = round_up(width, bw), H = round_up(height, bh);
    const int blocks_x = W / bw;
    for (int y = 0; y < H; y++)
    {
        const int sy = MIN(y, height - 1);
        for (int x = 0; x < W; x++)
        {
            const uint8_t *px = data + 4 * (MIN(x, width - 1) + sy * width);
            const int blk = (y / bh) * blocks_x + (x / bw), in = (y % bh) * bw + (x % bw);
            switch (f)
            {
                case TXF_I4: {
                    uint8_t *o = dest + blk * 32 + (in >> 1);
                    if (in & 1) *o = (*o & 0xF0) | (px[0] >> 4); else *o = (px[0] & 0xF0) | (*o & 0x0F);
                    break;
                }
                case TXF_I8: dest[blk * 32 + in] = px[0]; break;
                case TXF_IA4: dest[blk * 32 + in] = (px[3] & 0xF0) | (px[0] >> 4); break;
                default: dest[blk * 32 + in * 2] = px[3]; dest[blk * 32 + in * 2 + 1] = px[0]; break; // IA8
            }
        }
    }
}

static bool texture_has_mips[TEXTURE_POOL_SIZE];
// Real GX hardware only wraps power-of-two sizes; Dolphin is lenient.
static bool texture_npot_s[TEXTURE_POOL_SIZE], texture_npot_t[TEXTURE_POOL_SIZE];
#define GX_IS_POT(x) (((x) & ((x) - 1)) == 0)
static uint8_t mip_scratch[2][128 * 128 * 4];

static bool is_pow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

// Box-filter an RGBA8888 image to half size (alpha-weighted colour, so cut-out
// edges don't bleed dark fringes).
static void mip_halve(const uint8_t *src, int w, int h, uint8_t *dst)
{
    int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
    for (int y = 0; y < nh; y++)
        for (int x = 0; x < nw; x++)
        {
            uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++)
                {
                    int sx = MIN(x * 2 + dx, w - 1), sy = MIN(y * 2 + dy, h - 1);
                    const uint8_t *p = &src[4 * (sx + sy * w)];
                    r += p[0] * p[3]; g += p[1] * p[3]; b += p[2] * p[3]; a += p[3]; n++;
                }
            uint8_t *o = &dst[4 * (x + y * nw)];
            if (a) { o[0] = r / a; o[1] = g / a; o[2] = b / a; } else { o[0] = o[1] = o[2] = 0; }
            o[3] = a / n;
        }
}

// Free a texture's pixel data (the texture cache forgot it to make room).
void gx_drop_texture(uint32_t id)
{
    if (texture_storage[id].data != NULL)
    {
        gx_defer_texture_free(texture_storage[id].data);
        texture_storage[id].data = NULL;
    }
}

static void gfx_gx_upload_texture(const uint8_t *rgba32_buf, int width, int height)
{
    // N64 GoldenEye mip-maps its world textures (it lerps between LOD tiles by
    // distance). Give the GPU real mip levels for repeating power-of-two
    // textures, so walls and floors look as soft at a distance as on the N64.
    int levels = 1;
#ifdef GC_NOMIPS
    if (0)
#else
    // (front-end screens are flat pages: no mips there. The dossier page came
    // out striped from them after returning from a mission.)
    extern int g_StageNum;
#ifdef GC_MENUMIPS
    if (is_pow2(width)
#else
    if (g_StageNum != 90 && is_pow2(width)
#endif
        && is_pow2(height) && width >= 16 && height >= 16 && width <= 128 && height <= 128)
#endif
    {
        int w = width, h = height;
        while ((w > 4 || h > 4) && levels < 6) { w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; levels++; }
    }
#ifdef GC_TEX16ONLY
    const int txf = TXF_RGB5A3;
#else
    const int txf = tex_pick_format(rgba32_buf, width, height);
#endif
    size_t texture_size = 0;
    {
        int w = width, h = height;
        for (int l = 0; l < levels; l++)
        {
            texture_size += txf_level_size(txf, w, h);
            w = w > 1 ? w / 2 : 1;
            h = h > 1 ? h / 2 : 1;
        }
        size_t gx = GX_GetTexBufferSize(width, height, txf_info[txf].gx, levels > 1 ? GX_TRUE : GX_FALSE, levels - 1);
        if (gx > texture_size) texture_size = gx;
    }

    uint16_t *dest = memalign(32, texture_size);
    if (dest == NULL)
    {
        GX_DrawDone();
        gx_free_deferred_texture_data();
        dest = memalign(32, texture_size);
        // Still no room: release textures that weren't drawn this frame
        // (they upload again if needed) until this one fits.
        for (int tries = 0; dest == NULL && tries < 4; tries++)
        {
            extern int gc_tex_cache_shed(int aggressive);
            if (gc_tex_cache_shed(tries) == 0 && tries > 0)
                break;
            GX_DrawDone();
            gx_free_deferred_texture_data();
            dest = memalign(32, texture_size);
        }
        if (dest == NULL)
        {
#ifdef GC_DEBUG
            { extern void SYS_Report(const char *, ...); static int n; if (n++ < 20) SYS_Report("TEXUPLOAD FAILED %dx%d size %u\n", width, height, (unsigned) texture_size); }
#endif
            return;
        }
    }

    {
        uint8_t *out = (uint8_t *)dest;
        const uint8_t *src = rgba32_buf;
        int w = width, h = height;
        for (int l = 0; l < levels; l++)
        {
            if (txf == TXF_RGB5A3)
            {
                uint32_t bw = round_up(w, 4), bh = round_up(h, 4);
                convert_to_rgb5a3((uint16_t *)out, src, w, h, bw, bh);
            }
            else
            {
                convert_gray(txf, out, src, w, h);
            }
            out += txf_level_size(txf, w, h);
            if (l + 1 < levels)
            {
                uint8_t *nxt = mip_scratch[l & 1];
                mip_halve(src, w, h, nxt);
                src = nxt;
                w = w > 1 ? w / 2 : 1;
                h = h > 1 ? h / 2 : 1;
            }
        }
    }

    DCFlushRange(dest, texture_size);
    // The GPU's texture cache is keyed by address: when low memory makes us
    // free textures mid-frame, a new texture can land where an old one was
    // drawn this frame, and the stale cached texels (striped mip levels on
    // the dossier page) would be used. Drop the cache after every upload.
    GX_InvalidateTexAll();

    // GX_InitTexObj resets wrap/filter
    // Please preserve the sampler state gfx_pc configured just before this
    // It did hard work, okay.
    GXTexObj *obj = &texture_pool[current_texture];
    u8 wrap_s = GX_GetTexObjWrapS(obj);
    u8 wrap_t = GX_GetTexObjWrapT(obj);
    u8 min_filt, mag_filt;
    GX_GetTexObjFilterMode(obj, &min_filt, &mag_filt);

    gx_defer_texture_free(texture_storage[current_texture].data);
    texture_storage[current_texture].data = dest;

    texture_has_mips[current_texture] = levels > 1;
    texture_npot_s[current_texture] = !GX_IS_POT(width);
#ifdef GC_DEBUG
    if (!GX_IS_POT(width) || !GX_IS_POT(height)) { extern void SYS_Report(const char *, ...); static int n; if (n++ < 60) SYS_Report("NPOTTEX unit %d %dx%d\n", current_texture, width, height); }
#endif
    texture_npot_t[current_texture] = !GX_IS_POT(height);
    // On the console a repeat/mirror wrap on a size that is not a power of two
    // samples the wrong texels (text and icons came out stretched); clamp.
    if (texture_npot_s[current_texture]) wrap_s = GX_CLAMP;
    if (texture_npot_t[current_texture]) wrap_t = GX_CLAMP;
    GX_InitTexObj(obj, dest, width, height, txf_info[txf].gx, wrap_s, wrap_t, levels > 1 ? GX_TRUE : GX_FALSE);
    if (levels > 1)
    {
        // trilinear + 2x anisotropic: floors and walls seen at a glancing angle
        // stay sharp without the shimmer of an unfiltered far texture
        GX_InitTexObjLOD(obj, mag_filt == GX_LINEAR ? GX_LIN_MIP_LIN : GX_NEAR_MIP_NEAR, mag_filt, 0.0f, (f32)(levels - 1), 0.0f,
                         GX_TRUE, GX_TRUE, mag_filt == GX_LINEAR ? GX_ANISO_2 : GX_ANISO_1);
    }
    else
    {
        GX_InitTexObjFilterMode(obj, min_filt, mag_filt);
    }
}

static uint32_t gfx_cm_to_gx(uint32_t val)
{
    return (val & G_TX_CLAMP) ? GX_CLAMP : (val & G_TX_MIRROR) ? GX_MIRROR : GX_REPEAT;
}

static void gfx_gx_set_sampler_parameters(int tile, bool linear_filter, uint32_t cms, uint32_t cmt)
{
    {
        u32 t0 = texture_units[tile];
#ifdef GC_DEBUG
        if ((texture_npot_s[t0] && !(cms & G_TX_CLAMP)) || (texture_npot_t[t0] && !(cmt & G_TX_CLAMP))) {
            extern void SYS_Report(const char *, ...); static int n;
            if (n++ < 40) SYS_Report("NPOTWRAP unit %u cms %u cmt %u\n", (unsigned)t0, (unsigned)cms, (unsigned)cmt);
        }
#endif
        GX_InitTexObjWrapMode(&texture_pool[t0], texture_npot_s[t0] ? GX_CLAMP : gfx_cm_to_gx(cms),
                              texture_npot_t[t0] ? GX_CLAMP : gfx_cm_to_gx(cmt));
    }
    {
        u32 t = texture_units[tile];
        u8 mag = linear_filter ? GX_LINEAR : GX_NEAR;
        u8 min = texture_has_mips[t] ? (linear_filter ? GX_LIN_MIP_LIN : GX_NEAR_MIP_NEAR) : mag;
        GX_InitTexObjFilterMode(&texture_pool[t], min, mag);
    }
}

static bool depth_test_on;
static bool depth_mask_on;
static bool zmode_decal_on;

static int vp_x, vp_y, vp_w, vp_h;

static f32 applied_far_z = 1.0f;

#ifndef GC_ZTEST_OFF
#define GC_ZTEST_OFF 0
#endif
int gc_zclear_force; // set while drawing a depth-clear rectangle (see gfx_dp_fill_rectangle)
static void set_z_mode()
{
    if (gc_zclear_force) {
        GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
        GX_SetColorUpdate(GX_FALSE);
        GX_SetAlphaUpdate(GX_FALSE);
        return;
    }
    GX_SetColorUpdate(GX_TRUE);
    GX_SetZMode(GC_ZTEST_OFF ? GX_FALSE : depth_test_on, GX_LEQUAL, depth_mask_on);
}

static void gfx_gx_set_depth_test(bool depth_test)
{
#ifdef GC_NODEPTH
    depth_test = false;
#endif
    depth_test_on = depth_test;
    set_z_mode();
}

static void gfx_gx_set_depth_mask(bool z_upd)
{
    depth_mask_on = z_upd;
    set_z_mode();
}

static void gx_issue_viewport(f32 far_z)
{
    GX_SetViewport((f32)vp_x, (f32)vp_y, (f32)vp_w, (f32)vp_h, 0.0f, far_z); // near z, far z
    applied_far_z = far_z;
}

static void gfx_gx_set_zmode_decal(bool zmode_decal)
{
    zmode_decal_on = zmode_decal;
}

static void gfx_gx_set_viewport(int x, int y, int width, int height)
{
    // fast3d hands over a bottom-left-origin (OpenGL style) rectangle; GX is
    // top-left, exactly as in gfx_gx_set_scissor. Full-screen views look the
    // same either way, split-screen quarters do not.
    GXRModeObj *rmode = gfx_gx_wm_get_rmode();
    vp_x = x;
    vp_y = rmode->efbHeight - y - height;
    vp_w = width;
    vp_h = height;
    gx_issue_viewport(1.0f);
}

static void gfx_gx_set_scissor(int x, int y, int width, int height)
{
    // OpenGL has a bottom left origin, GX has top right
    // This took me hours to find out
    GXRModeObj *rmode = gfx_gx_wm_get_rmode();
#ifdef GC_NOSCISSOR
    GX_SetScissor(0, 0, rmode->fbWidth, rmode->efbHeight); return;
#endif
    GX_SetScissor(x, rmode->efbHeight - y - height, width, height);
    last_sc[0] = x; last_sc[1] = rmode->efbHeight - y - height; last_sc[2] = width; last_sc[3] = height;
    sc_y0 = last_sc[1]; sc_y1 = last_sc[1] + height;
}

static void gfx_gx_set_use_alpha(bool use_alpha)
{
    last_use_alpha = use_alpha;
    if (use_alpha)
    {
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR); // guess
    }
    else
    {
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR); // another guess
    }
}

static void gfx_gx_draw_triangles(float buf_vbo[], UNUSED size_t buf_vbo_len, size_t buf_vbo_num_tris)
{
    bool hasFog = shader_program_pool[current_shader].cc_features.opt_fog;
    bool hasTex = shader_program_pool[current_shader].cc_features.used_textures[0]
                  || shader_program_pool[current_shader].cc_features.used_textures[1];

    uint8_t num_floats =  shader_program_pool[current_shader].num_floats;
    uint8_t num_inputs = shader_program_pool[current_shader].cc_features.num_inputs;

    {
        // edge smoothing: 3-D marks its rows; the first 2-D after it (the HUD)
        // smooths the view first, so the HUD itself stays sharp
        const bool flat = (buf_vbo[3] == 1.0f);
        if (!flat)
        {
            if (sc_y0 < sm_dirty_y0) sm_dirty_y0 = sc_y0;
            if (sc_y1 > sm_dirty_y1) sm_dirty_y1 = sc_y1;
        }
        else if (sm_dirty_y1 > sm_dirty_y0)
        {
            gx_smooth_flush();
        }
    }

    // Reload here so every draw uses the fully-initialized texobj
    if (shader_program_pool[current_shader].cc_features.used_textures[0]
        && texture_storage[texture_units[0]].data != NULL)
        GX_LoadTexObj(&texture_pool[texture_units[0]], GX_TEXMAP0);
    if (shader_program_pool[current_shader].cc_features.used_textures[1]
        && texture_storage[texture_units[1]].data != NULL)
        GX_LoadTexObj(&texture_pool[texture_units[1]], GX_TEXMAP1);

    // gfx_pc emits 2D rectangles with w == 1
    bool is_2d = (buf_vbo[3] == 1.0f);


    if (is_2d)
        GX_LoadProjectionMtx(gx_ortho_mtx, GX_ORTHOGRAPHIC);
    else
        GX_LoadProjectionMtx(depth_test_on ? gx_perspective_mtx : gx_perspective_close_mtx, GX_PERSPECTIVE);

    const f32 want_far_z = (!is_2d && zmode_decal_on) ? (1.0f - GX_DECAL_BIAS) : 1.0f;
    if (want_far_z != applied_far_z)
        gx_issue_viewport(want_far_z);

    const enum FogSource fog = fog_source(&shader_program_pool[current_shader].cc_features);
#ifdef GC_DEBUG
    { extern int gc_fognone; if (hasFog && fog == FOG_TEXCOORD) gc_fognone += buf_vbo_num_tris; }
#endif
    const uint32_t *packed = (const uint32_t *) buf_vbo;
    const bool dualTc = gx_dual_tc(&shader_program_pool[current_shader].cc_features);
    const int fogOffs = 4 + (hasTex ? 2 : 0) + (dualTc ? 2 : 0);
    if (fog == FOG_TEXCOORD)
    {
        gx_fog_ramp_init();
        GX_LoadTexObj(&fog_ramp_obj, GX_TEXMAP2);
    }
    if (fog != FOG_NONE)
    {
        // gfx_pc flushes whenever the fog colour changes, so it is constant per draw
        uint32_t c = packed[fogOffs];
        GX_SetTevKColor(GX_KCOLOR0, (GXColor){ c >> 24, c >> 16, c >> 8, 255 });
    }

    const int colors = MIN(num_inputs, 2);
    const int colorOffs = fogOffs + (hasFog ? 1 : 0);
    const int fogInput = fog == FOG_INPUT0_ALPHA ? 0 : fog == FOG_INPUT1_ALPHA ? 1 : -1;

    GX_Begin(GX_TRIANGLES, GX_VTXFMT0, 3 * buf_vbo_num_tris);
    for (size_t i = 3 * buf_vbo_num_tris; i > 0; i--, packed += num_floats)
    {
        const float *v = (const float *) packed;
        GX_Position3f32(v[0], v[1], is_2d ? v[2] : -v[3]);
        for (int j = 0; j < colors; j++)
        {
            uint32_t c = packed[colorOffs + j];
            if (j == fogInput)
                c = (c & 0xFFFFFF00) | (packed[fogOffs] & 0xFF);
            GX_Color1u32(c);
        }
        if (fog == FOG_OWN_CHANNEL)
            GX_Color1u32(packed[fogOffs] & 0xFF);
        if (hasTex)
            GX_TexCoord2f32(v[4], v[5]);
        if (dualTc)
            GX_TexCoord2f32(v[6], v[7]);
        if (fog == FOG_TEXCOORD)
            GX_TexCoord2f32(((packed[fogOffs] & 0xFF) + 0.5f) * (1.0f / 256.0f), 0.5f);
    }
    GX_End();
}

// Configure the embedded framebuffer and the EFB->XFB copy
static void gx_setup_efb(void)
{
    GXRModeObj *rmode = gfx_gx_wm_get_rmode();

    GX_SetCopyClear(GC_CLEARCOL, GX_MAX_Z24);

    vp_x = 0;
    vp_y = 0;
    vp_w = rmode->fbWidth;
    vp_h = rmode->efbHeight;
    gx_issue_viewport(1.0f); // plain (0, 1) range
    GX_SetScissor(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopyYScale((f32)rmode->xfbHeight / (f32)rmode->efbHeight);
    GX_SetDispCopySrc(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopyDst(rmode->fbWidth, rmode->xfbHeight);
    GX_SetCopyFilter(rmode->aa, rmode->sample_pattern, GX_TRUE, rmode->vfilter);
    GX_SetFieldMode(rmode->field_rendering, ((rmode->viHeight == 2 * rmode->xfbHeight) ? GX_ENABLE : GX_DISABLE));

    if (rmode->aa)
        GX_SetPixelFmt(GX_PF_RGB565_Z16, GX_ZC_LINEAR);
    else
        GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);

    GX_SetDispCopyGamma(GX_GM_1_0);
}

static void gx_build_projection(void)
{
    const f32 n = GX_NEAR_PLANE;
    const f32 f = GX_FAR_PLANE;

    memset(gx_perspective_mtx, 0, sizeof(gx_perspective_mtx));
    gx_perspective_mtx[0][0] = 1.0f;
    gx_perspective_mtx[1][1] = 1.0f;
    gx_perspective_mtx[2][2] = -n / (f - n);       // near (w=n) -> NDC z -1
    gx_perspective_mtx[2][3] = -(n * f) / (f - n); // far  (w=f) -> NDC z  0
    gx_perspective_mtx[3][2] = -1.0f;
    gx_perspective_mtx[3][3] = 0.0f;
    {
        const f32 nc = GX_NEAR_CLOSE;
        memcpy(gx_perspective_close_mtx, gx_perspective_mtx, sizeof(gx_perspective_mtx));
        gx_perspective_close_mtx[2][2] = -nc / (f - nc);
        gx_perspective_close_mtx[2][3] = -(nc * f) / (f - nc);
    }

    memset(gx_ortho_mtx, 0, sizeof(gx_ortho_mtx));
    gx_ortho_mtx[0][0] = 1.0f;
    gx_ortho_mtx[1][1] = 1.0f;
    gx_ortho_mtx[2][2] = 1.0f;
    gx_ortho_mtx[2][3] = -1.0f; // z [0,1] -> [-1,0]
    gx_ortho_mtx[3][3] = 1.0f;
}

static void gx_init()
{
    // initialise graphics
    GX_Init(gp_fifo, DEFAULT_FIFO_SIZE);

    gx_setup_efb();

    // other gx setup
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);

    __Mtx ident;
    guMtxIdentity(ident);
    GX_LoadPosMtxImm(ident, GX_PNMTX0);

    gx_build_projection();
}

static void gfx_gx_init(void)
{
    gx_init();
}

static void gfx_gx_on_resize(void)
{
}

static void gfx_gx_start_frame(void)
{
    GX_SetCopyClear(GC_CLEARCOL, GX_MAX_Z24);

    GX_InvalidateTexAll();
    set_z_mode();
}

static void gfx_gx_end_frame(void)
{
    GX_DrawDone();
    gx_free_deferred_texture_data();

    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetColorUpdate(GX_TRUE);
}

static void gfx_gx_finish_render(void)
{
}


// ---------------------------------------------------------------------------
// Edge smoothing (on by default; Z + D-pad Up toggles it in game).
// GameCube multisampling needs a 16-bit colour and depth buffer and two
// render passes a frame; instead each finished 3-D view gets a light filter
// much like the N64's own video smoothing, before its HUD is drawn (so text,
// menus and the radar stay sharp): every pixel takes 1/6 of each neighbour
// across and up/down - four bilinear samples a third of a pixel off centre,
// averaged - drawn back over the view strip by strip from a copy.
#ifndef GC_SMOOTH_DEFAULT
#define GC_SMOOTH_DEFAULT 0 // the post-pass blur flickered on edges and looked muddy; Z + D-pad Up turns it on
#endif
int gc_smooth_enabled = GC_SMOOTH_DEFAULT;
#define SM_STRIP 16
// Sample offset is 1/GC_SMOOTH_DIV pixel: 4 gives each neighbour 1/8 (3 was
// 1/6, which looked muddy, worst in split-screen)
#ifndef GC_SMOOTH_DIV
#define GC_SMOOTH_DIV 4.0f
#endif
static u8 *sm_buf[2];
// strips already smoothed this frame (a fixed 16-row grid): every row is
// smoothed exactly once, at the same place, every frame - a strip grid that
// moved with what was drawn made edges shimmer from frame to frame
static u32 sm_done[2];

static void gx_smooth_rows(int r0, int r1)
{
    GXRModeObj *rm = gfx_gx_wm_get_rmode();
    const int W = rm->fbWidth, H = rm->efbHeight;
    r0 &= ~1;
    if (r0 < 0) r0 = 0;
    if (r1 > H) r1 = H;
    if (r1 - r0 < 4)
        return;
    for (int i = 0; i < 2; i++)
        if (sm_buf[i] == NULL && (sm_buf[i] = memalign(32, W * (SM_STRIP + 4) * 2)) == NULL)
            return;

    GX_SetViewport(0, 0, W, H, 0, 1);
    GX_SetScissor(0, 0, W, H);
    GX_SetScissorBoxOffset(0, 0);
    GX_LoadProjectionMtx(gx_ortho_mtx, GX_ORTHOGRAPHIC); // position matrix 0 is the identity
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetNumChans(0);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevKAlphaSel(GX_TEVSTAGE0, GX_TEV_KASEL_K0_A);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
    GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT7, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT7, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);

    static const u8 blend_a[4] = { 255, 128, 85, 64 }; // running average of the four samples
    static const f32 offs[4][2] = { { -1, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 } };
    r0 -= r0 % SM_STRIP;
    for (int y = r0, k = 0; y < r1; y += SM_STRIP, k ^= 1)
    {
        const int si = y / SM_STRIP;
        if (sm_done[si >> 5] & (1u << (si & 31)))
            continue;
        sm_done[si >> 5] |= 1u << (si & 31);
        const int h = (H - y) < SM_STRIP ? (H - y) : SM_STRIP;
        // copy the strip with two rows above and below (for the vertical taps)
        const int c0 = y - 2 < 0 ? 0 : y - 2;
        int c1 = y + h + 2 > H ? H : y + h + 2;
        if ((c1 - c0) & 1) c1--;
        const int ch = c1 - c0;
        GX_SetTexCopySrc(0, c0, W, ch);
        GX_SetTexCopyDst(W, ch, GX_TF_RGB565, GX_FALSE);
        GX_CopyTex(sm_buf[k], GX_FALSE);
        GX_PixModeSync();
        GX_InvalidateTexAll();
        GXTexObj t;
        GX_InitTexObj(&t, sm_buf[k], W, ch, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&t, GX_LINEAR, GX_LINEAR);
        GX_LoadTexObj(&t, GX_TEXMAP0);
        const f32 y0 = 1.0f - 2.0f * y / H, y1 = 1.0f - 2.0f * (y + h) / H;
        const f32 v0 = (f32)(y - c0) / ch, v1 = (f32)(y + h - c0) / ch;
        for (int pass = 0; pass < 4; pass++)
        {
            const f32 du = offs[pass][0] / (GC_SMOOTH_DIV * W), dv = offs[pass][1] / (GC_SMOOTH_DIV * ch);
            GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 0, 0, 0, blend_a[pass] });
            if (pass == 0)
                GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
            else
                GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
            GX_Begin(GX_QUADS, GX_VTXFMT7, 4);
            GX_Position3f32(-1.0f, y0, 0.5f); GX_TexCoord2f32(0 + du, v0 + dv);
            GX_Position3f32( 1.0f, y0, 0.5f); GX_TexCoord2f32(1 + du, v0 + dv);
            GX_Position3f32( 1.0f, y1, 0.5f); GX_TexCoord2f32(1 + du, v1 + dv);
            GX_Position3f32(-1.0f, y1, 0.5f); GX_TexCoord2f32(0 + du, v1 + dv);
            GX_End();
        }
#ifdef GC_SMOOTH_SYNC
        GX_DrawDone();
#endif
    }
    // put back what the renderer had set
    GX_SetTevKAlphaSel(GX_TEVSTAGE0, GX_TEV_KASEL_1);
    GX_SetAlphaUpdate(GX_TRUE);
    GX_SetScissor(last_sc[0], last_sc[1], last_sc[2], last_sc[3]);
    if (last_use_alpha)
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    else
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    set_z_mode();
    applied_far_z = -1.0f; // the next draw issues the viewport again
    if (current_shader < shader_program_pool_size)
        gfx_gx_load_shader(&shader_program_pool[current_shader]);
}

// a 3-D view is finished (its HUD starts, or the frame ends): smooth it
static void gx_smooth_flush(void)
{
    if (sm_dirty_y1 > sm_dirty_y0 && gc_smooth_enabled)
        gx_smooth_rows(sm_dirty_y0, sm_dirty_y1);
    sm_dirty_y0 = 1 << 30;
    sm_dirty_y1 = -1;
}

void gx_smooth_efb(void)
{
    gx_smooth_flush();
    sm_done[0] = sm_done[1] = 0; // next frame
}

struct GfxRenderingAPI gfx_gx_api = {
    gfx_gx_z_is_from_0_to_1,
    gfx_gx_unload_shader,
    gfx_gx_load_shader,
    gfx_gx_create_and_load_new_shader,
    gfx_gx_lookup_shader,
    gfx_gx_shader_get_info,
    gfx_gx_new_texture,
    gfx_gx_select_texture,
    gfx_gx_upload_texture,
    gfx_gx_set_sampler_parameters,
    gfx_gx_set_depth_test,
    gfx_gx_set_depth_mask,
    gfx_gx_set_zmode_decal,
    gfx_gx_set_viewport,
    gfx_gx_set_scissor,
    gfx_gx_set_use_alpha,
    gfx_gx_draw_triangles,
    gfx_gx_init,
    gfx_gx_on_resize,
    gfx_gx_start_frame,
    gfx_gx_end_frame,
    gfx_gx_finish_render
};

#endif
