/* vt_timecycle.c -- Verified 5-byte Timecycle hook, presets & live override builder. */
#include "vt_timecycle.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Compile-time ABI checks so vt_shm always matches the x86-64 code cave. */
_Static_assert(sizeof(struct vt_shm_entry) == 8, "vt_shm_entry must be 8 bytes");
_Static_assert(__builtin_offsetof(struct vt_shm, frame_count) == 0x00, "frame_count offset");
_Static_assert(__builtin_offsetof(struct vt_shm, enabled)     == 0x08, "enabled offset");
_Static_assert(__builtin_offsetof(struct vt_shm, count)       == 0x0c, "count offset");
_Static_assert(__builtin_offsetof(struct vt_shm, entries)     == 0x10, "entries offset");

/* Original 7-byte mov rax, qword ptr [rip + 0x3f36039] (# 0xa3e9fa8) at 0x64b3f68 */
const uint8_t VT_TC_HOOK_ORIG[7] = {
    0x48, 0x8b, 0x05, 0x39, 0x60, 0xf3, 0x03
};

/* Patched 7-byte call 0x8f6a800; nop; nop at 0x64b3f68 (PostFX cbuffer builder entry) */
const uint8_t VT_TC_HOOK_PATCH[7] = {
    0xe8, 0x93, 0x68, 0xab, 0x02, 0x90, 0x90
};

/* Verified 160-byte dual-buffer x86-64 handler placed at 0x8f6a800 (clear of CheatRunner):
 *   1. Saves rcx, rdx, r8, r10, r11, xmm0
 *   2. Increments uint64_t frame_count at 0xdc86000 (live FPS telemetry)
 *   3. If enabled && count > 0, applies up to 64 SET/MUL/ADD float overrides
 *      to BOTH 0xd799580 (PostFX/Update) AND 0xd79ac40 (Render, +0x16c0)
 *      immediately before 0x64b50b6..0x64b56f8 load them into GPU cbuffers
 *   4. Restores registers, replays mov rax, [0xa3e9fa8], and returns cleanly */
const uint8_t VT_TC_CAVE_BYTES[160] = {
    0x51, 0x52, 0x41, 0x50, 0x41, 0x52, 0x41, 0x53, 0x4c, 0x8d, 0x15, 0xf1,
    0xb7, 0xd1, 0x04, 0x49, 0xff, 0x02, 0x41, 0x83, 0x7a, 0x08, 0x00, 0x74,
    0x77, 0x41, 0x8b, 0x4a, 0x0c, 0x85, 0xc9, 0x74, 0x6f, 0x83, 0xf9, 0x40,
    0x76, 0x05, 0xb9, 0x40, 0x00, 0x00, 0x00, 0x4c, 0x8d, 0x1d, 0x4e, 0xed,
    0x82, 0x04, 0x4d, 0x8d, 0x42, 0x10, 0x48, 0x83, 0xec, 0x10, 0xf3, 0x0f,
    0x11, 0x04, 0x24, 0x41, 0x0f, 0xb7, 0x00, 0x3d, 0x7f, 0x05, 0x00, 0x00,
    0x73, 0x35, 0x41, 0x0f, 0xb7, 0x50, 0x02, 0xf3, 0x41, 0x0f, 0x10, 0x40,
    0x04, 0x83, 0xfa, 0x01, 0x74, 0x07, 0x83, 0xfa, 0x02, 0x74, 0x0a, 0xeb,
    0x0e, 0xf3, 0x41, 0x0f, 0x59, 0x04, 0x83, 0xeb, 0x06, 0xf3, 0x41, 0x0f,
    0x58, 0x04, 0x83, 0xf3, 0x41, 0x0f, 0x11, 0x04, 0x83, 0xf3, 0x41, 0x0f,
    0x11, 0x84, 0x83, 0xc0, 0x16, 0x00, 0x00, 0x49, 0x83, 0xc0, 0x08, 0xff,
    0xc9, 0x75, 0xb8, 0xf3, 0x0f, 0x10, 0x04, 0x24, 0x48, 0x83, 0xc4, 0x10,
    0x41, 0x5b, 0x41, 0x5a, 0x41, 0x58, 0x5a, 0x59, 0x48, 0x8b, 0x05, 0x09,
    0xf7, 0x47, 0x01, 0xc3
};

static const char *const PRESET_NAMES[VT_PRESET_COUNT] = {
    "Stock",
    "Vice City Neon",
    "Crisp & Clear",
    "Filmic Cinema",
    "Clear Night",
    "Miami Sunset",
    "OLED True Black",
    "Natural Daylight",
    "Gritty Liberty",
    "Neo-Noir B&W",
    "Cyberpunk 2084",
    "80s VHS Retro",
    "Tropical HDR",
    "Teal & Orange",
    "Vintage Sepia",
    "Emerald Cinema"
};

const char *vt_preset_name(uint32_t preset_id) {
    if (preset_id >= VT_PRESET_COUNT) return PRESET_NAMES[0];
    return PRESET_NAMES[preset_id];
}

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void vt_sliders_defaults(struct vt_sliders *sl) {
    memset(sl, 0, sizeof(*sl));
    sl->saturation    = 1.00f;
    sl->exposure      = 0.00f;
    sl->bloom         = 1.00f;
    sl->neon_boost    = 1.00f;
    sl->black_level   = 1.00f;
    sl->hdr_white     = 1.00f;
    sl->lod_mult      = 1.00f;
    sl->far_clip_mult = 1.00f;
    sl->no_vignette   = 0u;
    sl->no_grain      = 0u;
    sl->no_ca         = 0u;
    sl->no_edge_dark  = 0u;
    sl->local_exp_on  = 0u;
    sl->local_exp_off = 0u;
}

void vt_sliders_from_preset(struct vt_sliders *sl, uint32_t preset_id) {
    vt_sliders_defaults(sl);
    switch (preset_id) {
    case VT_PRESET_VICE_NEON:
        sl->saturation  = 1.60f;
        sl->exposure    = 0.20f;
        sl->bloom       = 2.10f;
        sl->neon_boost  = 2.60f;
        sl->no_vignette = 1u;
        sl->no_grain    = 1u;
        break;
    case VT_PRESET_CRISP:
        sl->saturation    = 1.08f;
        sl->exposure      = 0.10f;
        sl->bloom         = 0.25f;
        sl->hdr_white     = 1.15f;
        sl->far_clip_mult = 1.30f;
        sl->no_vignette   = 1u;
        sl->no_grain      = 1u;
        sl->no_ca         = 1u;
        break;
    case VT_PRESET_FILMIC:
        sl->saturation  = 0.88f;
        sl->exposure    = -0.15f;
        sl->bloom       = 1.25f;
        sl->black_level = 0.76f;
        sl->hdr_white   = 1.40f;
        sl->no_grain    = 1u;
        break;
    case VT_PRESET_CLEAR_NIGHT:
        sl->saturation  = 1.25f;
        sl->exposure    = 0.55f;
        sl->bloom       = 1.50f;
        sl->neon_boost  = 2.80f;
        sl->no_vignette = 1u;
        sl->no_grain    = 1u;
        break;
    case VT_PRESET_MIAMI_SUN:
        sl->saturation  = 1.40f;
        sl->exposure    = 0.15f;
        sl->bloom       = 1.75f;
        sl->neon_boost  = 1.50f;
        sl->hdr_white   = 1.25f;
        sl->no_grain    = 1u;
        break;
    case VT_PRESET_OLED_BLACK:
        sl->saturation  = 1.22f;
        sl->exposure    = -0.05f;
        sl->bloom       = 1.05f;
        sl->black_level = 0.60f;
        sl->hdr_white   = 1.55f;
        sl->no_vignette = 1u;
        sl->no_grain    = 1u;
        sl->no_ca       = 1u;
        break;
    case VT_PRESET_NATURAL:
        sl->saturation    = 0.95f;
        sl->exposure      = -0.05f;
        sl->bloom         = 0.70f;
        sl->far_clip_mult = 1.20f;
        sl->no_vignette   = 1u;
        sl->no_grain      = 1u;
        sl->no_ca         = 1u;
        break;
    case VT_PRESET_GRITTY:
        sl->saturation  = 0.45f;
        sl->exposure    = -0.30f;
        sl->bloom       = 0.80f;
        sl->black_level = 0.88f;
        sl->no_ca       = 1u;
        break;
    case VT_PRESET_NOIR_BW:
        sl->saturation  = 0.00f;
        sl->exposure    = -0.10f;
        sl->bloom       = 1.45f;
        sl->black_level = 0.68f;
        sl->hdr_white   = 1.50f;
        sl->no_ca       = 1u;
        break;
    case VT_PRESET_CYBERPUNK:
        sl->saturation  = 1.35f;
        sl->exposure    = 0.05f;
        sl->bloom       = 1.75f;
        sl->neon_boost  = 3.00f;
        sl->black_level = 0.72f;
        sl->hdr_white   = 1.30f;
        sl->no_vignette = 1u;
        sl->no_grain    = 1u;
        break;
    case VT_PRESET_VHS_80S:
        sl->saturation  = 1.15f;
        sl->exposure    = 0.10f;
        sl->bloom       = 1.85f;
        sl->black_level = 1.32f;
        sl->hdr_white   = 0.85f;
        break;
    case VT_PRESET_TROPICAL:
        sl->saturation    = 1.55f;
        sl->exposure      = 0.25f;
        sl->bloom         = 0.90f;
        sl->hdr_white     = 1.60f;
        sl->far_clip_mult = 1.35f;
        sl->no_vignette   = 1u;
        sl->no_grain      = 1u;
        sl->no_ca         = 1u;
        break;
    case VT_PRESET_TEAL_ORANGE:
        sl->saturation  = 1.25f;
        sl->exposure    = -0.05f;
        sl->bloom       = 1.20f;
        sl->black_level = 0.80f;
        sl->hdr_white   = 1.30f;
        sl->no_grain    = 1u;
        sl->no_ca       = 1u;
        break;
    case VT_PRESET_SEPIA:
        sl->saturation  = 0.20f;
        sl->exposure    = 0.05f;
        sl->bloom       = 1.20f;
        sl->black_level = 1.15f;
        sl->no_ca       = 1u;
        break;
    case VT_PRESET_MATRIX:
        sl->saturation  = 0.65f;
        sl->exposure    = -0.10f;
        sl->bloom       = 1.25f;
        sl->black_level = 0.78f;
        sl->no_vignette = 1u;
        sl->no_ca       = 1u;
        break;
    case VT_PRESET_STOCK:
    default:
        break;
    }
}

void vt_sliders_clamp(struct vt_sliders *sl) {
    sl->saturation    = clampf(sl->saturation,    0.00f, 1.80f);
    sl->exposure      = clampf(sl->exposure,     -1.50f, 1.50f);
    sl->bloom         = clampf(sl->bloom,         0.00f, 2.50f);
    sl->neon_boost    = clampf(sl->neon_boost,    0.50f, 3.00f);
    sl->black_level   = clampf(sl->black_level,   0.50f, 1.50f);
    sl->hdr_white     = clampf(sl->hdr_white,     0.50f, 2.00f);
    sl->lod_mult      = clampf(sl->lod_mult,      0.40f, 1.50f);
    sl->far_clip_mult = clampf(sl->far_clip_mult, 0.50f, 1.50f);
    sl->no_vignette   = sl->no_vignette ? 1u : 0u;
    sl->no_grain      = sl->no_grain ? 1u : 0u;
    sl->no_ca         = sl->no_ca ? 1u : 0u;
    sl->no_edge_dark  = sl->no_edge_dark ? 1u : 0u;
    if (sl->probe_n > VT_PROBE_MAX) sl->probe_n = VT_PROBE_MAX;
    sl->local_exp_on  = sl->local_exp_on ? 1u : 0u;
    sl->local_exp_off = sl->local_exp_off ? 1u : 0u;
}

int vt_sliders_to_json(const struct vt_sliders *sl, char *buf, size_t cap) {
    return snprintf(buf, cap,
        "{\"saturation\":%.2f,\"exposure\":%.2f,\"bloom\":%.2f,\"neon_boost\":%.2f,"
        "\"black_level\":%.2f,\"hdr_white\":%.2f,"
        "\"lod_mult\":%.2f,\"far_clip_mult\":%.2f,"
        "\"no_vignette\":%u,\"no_grain\":%u,\"no_ca\":%u,"
        "\"no_edge_dark\":%u,\"local_exp_on\":%u,\"local_exp_off\":%u}",
        (double)sl->saturation, (double)sl->exposure, (double)sl->bloom,
        (double)sl->neon_boost, (double)sl->black_level, (double)sl->hdr_white,
        (double)sl->lod_mult, (double)sl->far_clip_mult,
        sl->no_vignette, sl->no_grain, sl->no_ca,
        sl->no_edge_dark, sl->local_exp_on, sl->local_exp_off);
}

static void shm_push(struct vt_shm *shm, uint16_t idx, uint16_t mode, float val) {
    if (shm->count >= VT_TC_MAX_ENTRIES) return;
    shm->entries[shm->count].idx  = idx;
    shm->entries[shm->count].mode = mode;
    shm->entries[shm->count].val  = val;
    shm->count++;
}

void vt_build_shm(struct vt_shm *shm, uint32_t preset_id,
                  const struct vt_sliders *sl, float auto_lod_mult) {
    /* Preserve frame_count when rebuilding in-place */
    uint64_t fc = shm->frame_count;
    memset(shm, 0, sizeof(*shm));
    shm->frame_count = fc;

    /* Preset-specific artistic color grading extras (CORRECT_COL RGB mul + SHIFT_COL + Filmic) */
    if (preset_id == VT_PRESET_VICE_NEON) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 1.18f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 0.90f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 1.22f);
        shm_push(shm, TC_POSTFX_SHIFT_COL_R,   VT_MODE_ADD, 0.03f);
        shm_push(shm, TC_POSTFX_SHIFT_COL_B,   VT_MODE_ADD, 0.05f);
    } else if (preset_id == VT_PRESET_FILMIC) {
        shm_push(shm, TC_FILMIC_A, VT_MODE_SET, 0.32f);
        shm_push(shm, TC_FILMIC_B, VT_MODE_SET, 0.35f);
        shm_push(shm, TC_FILMIC_W, VT_MODE_SET, 5.00f);
    } else if (preset_id == VT_PRESET_CLEAR_NIGHT) {
        shm_push(shm, TC_SKY_STARS_ITEN,       VT_MODE_MUL, 3.00f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 0.94f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 0.98f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 1.10f);
    } else if (preset_id == VT_PRESET_MIAMI_SUN) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 1.24f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 1.04f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 0.78f);
        shm_push(shm, TC_POSTFX_SHIFT_COL_R,   VT_MODE_ADD, 0.05f);
    } else if (preset_id == VT_PRESET_NATURAL) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 0.96f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 1.00f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 1.05f);
    } else if (preset_id == VT_PRESET_GRITTY) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 0.90f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 0.95f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 1.04f);
        shm_push(shm, TC_FILMIC_A, VT_MODE_SET, 0.28f);
        shm_push(shm, TC_FILMIC_W, VT_MODE_SET, 3.80f);
    } else if (preset_id == VT_PRESET_CYBERPUNK) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 0.80f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 1.06f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 1.26f);
        shm_push(shm, TC_POSTFX_SHIFT_COL_B,   VT_MODE_ADD, 0.05f);
    } else if (preset_id == VT_PRESET_VHS_80S) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 1.12f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 0.94f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 1.08f);
    } else if (preset_id == VT_PRESET_TROPICAL) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 1.04f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 1.08f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 1.12f);
    } else if (preset_id == VT_PRESET_TEAL_ORANGE) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 1.15f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 0.96f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 0.88f);
        shm_push(shm, TC_POSTFX_SHIFT_COL_R,   VT_MODE_ADD, -0.02f);
        shm_push(shm, TC_POSTFX_SHIFT_COL_B,   VT_MODE_ADD,  0.05f);
        shm_push(shm, TC_FILMIC_A, VT_MODE_SET, 0.30f);
        shm_push(shm, TC_FILMIC_W, VT_MODE_SET, 4.80f);
    } else if (preset_id == VT_PRESET_SEPIA) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 1.25f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 1.06f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 0.72f);
    } else if (preset_id == VT_PRESET_MATRIX) {
        shm_push(shm, TC_POSTFX_CORRECT_COL_R, VT_MODE_MUL, 0.78f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_G, VT_MODE_MUL, 1.20f);
        shm_push(shm, TC_POSTFX_CORRECT_COL_B, VT_MODE_MUL, 0.86f);
        shm_push(shm, TC_FILMIC_A, VT_MODE_SET, 0.28f);
    }

    /* Live user sliders (only push non-neutral entries to stay ultra-lightweight) */
    if (fabsf(sl->saturation - 1.0f) > 0.01f) {
        /* In RAGE, postfx_desaturation ~0.7..1.0: higher value = more saturated */
        shm_push(shm, TC_POSTFX_DESATURATION, VT_MODE_MUL, sl->saturation);
    }
    if (fabsf(sl->exposure) > 0.01f) {
        shm_push(shm, TC_POSTFX_EXPOSURE,     VT_MODE_ADD, sl->exposure);
        shm_push(shm, TC_POSTFX_EXPOSURE_MIN, VT_MODE_ADD, sl->exposure);
        shm_push(shm, TC_POSTFX_EXPOSURE_MAX, VT_MODE_ADD, sl->exposure);
    }
    if (fabsf(sl->bloom - 1.0f) > 0.01f) {
        shm_push(shm, TC_POSTFX_BLOOM, VT_MODE_MUL, sl->bloom);
    }
    if (fabsf(sl->neon_boost - 1.0f) > 0.01f) {
        shm_push(shm, TC_REFLECTION_TWEAK_EMISSIVE, VT_MODE_MUL, sl->neon_boost);
    }
    if (fabsf(sl->black_level - 1.0f) > 0.01f) {
        /* Shift PostFX RGB black floor directly (<1.0 = deeper OLED ink black, >1.0 = lifted shadows) */
        float bl_off = (sl->black_level - 1.0f) * 0.18f;
        shm_push(shm, TC_POSTFX_SHIFT_COL_R, VT_MODE_ADD, bl_off);
        shm_push(shm, TC_POSTFX_SHIFT_COL_G, VT_MODE_ADD, bl_off);
        shm_push(shm, TC_POSTFX_SHIFT_COL_B, VT_MODE_ADD, bl_off);
    }
    if (fabsf(sl->hdr_white - 1.0f) > 0.01f) {
        shm_push(shm, TC_FILMIC_W, VT_MODE_MUL, sl->hdr_white);
    }

    float eff_lod = clampf(sl->lod_mult * auto_lod_mult, 0.35f, 1.50f);
    if (fabsf(eff_lod - 1.0f) > 0.01f) {
        shm_push(shm, TC_LOD_MULT,          VT_MODE_MUL, eff_lod);
        shm_push(shm, TC_LOD_MULT_HD,       VT_MODE_MUL, eff_lod);
        shm_push(shm, TC_LOD_MULT_ORPHANHD, VT_MODE_MUL, eff_lod);
        shm_push(shm, TC_LOD_MULT_LOD,      VT_MODE_MUL, eff_lod);
        shm_push(shm, TC_LOD_MULT_SLOD1,    VT_MODE_MUL, eff_lod);
        shm_push(shm, TC_LOD_MULT_SLOD2,    VT_MODE_MUL, eff_lod);
        shm_push(shm, TC_LOD_MULT_SLOD3,    VT_MODE_MUL, eff_lod);
        shm_push(shm, TC_LOD_MULT_SLOD4,    VT_MODE_MUL, eff_lod);
    }

    if (fabsf(sl->far_clip_mult - 1.0f) > 0.01f) {
        shm_push(shm, TC_FAR_CLIP, VT_MODE_MUL, sl->far_clip_mult);
    }
    if (sl->no_vignette) {
        shm_push(shm, TC_POSTFX_VIGNETTE, VT_MODE_SET, 0.0f);
    }
    if (sl->no_grain) {
        shm_push(shm, TC_POSTFX_NOISE, VT_MODE_SET, 0.0f);
    }
    if (sl->no_ca) {
        shm_push(shm, TC_CHROM_ABERRATION,  VT_MODE_SET, 0.0f);
        shm_push(shm, TC_CHROM_ABERRATION2, VT_MODE_SET, 0.0f);
    }

    if (sl->no_edge_dark) {
        /* Same end state as the manual patch in issue #20: dynamic mults read 0
         * (the game's own OFF modifier) and col_mults read 1.0 (their default). */
        unsigned i;
        for (i = 0; i < 3u; i++) {
            shm_push(shm, (uint16_t)(TC_GRAD_DYN_MULT_TOP  + i), VT_MODE_SET, 0.0f);
            shm_push(shm, (uint16_t)(TC_GRAD_DYN_MULT_LEFT + i), VT_MODE_SET, 0.0f);
            shm_push(shm, (uint16_t)(TC_GRAD_COL_MULT_TOP  + i), VT_MODE_SET, 1.0f);
        }
    }
    if (sl->local_exp_off) {
        shm_push(shm, TC_POSTFX_LOCAL_EXPOSURE_EN, VT_MODE_SET, 0.0f);
    } else if (sl->local_exp_on) {
        shm_push(shm, TC_POSTFX_LOCAL_EXPOSURE_EN, VT_MODE_SET, 1.0f);
    }

    /* Probes go last so they win over everything above. */
    {
        uint32_t i;
        for (i = 0; i < sl->probe_n && i < VT_PROBE_MAX; i++)
            shm_push(shm, sl->probe[i].idx, sl->probe[i].mode, sl->probe[i].val);
    }

    shm->enabled = (shm->count > 0u) ? 1u : 0u;
}

int vt_probe_set(struct vt_sliders *sl, uint32_t idx, uint32_t mode, float val) {
    uint32_t i;
    if (idx >= VT_TC_VAR_COUNT || mode > VT_MODE_ADD) return -1;
    if (!isfinite(val) || fabsf(val) > 1000.0f) return -1;
    for (i = 0; i < sl->probe_n && i < VT_PROBE_MAX; i++) {
        if (sl->probe[i].idx == (uint16_t)idx) {
            sl->probe[i].mode = (uint16_t)mode;
            sl->probe[i].val  = val;
            return 0;
        }
    }
    if (sl->probe_n >= VT_PROBE_MAX) return -2;
    sl->probe[sl->probe_n].idx  = (uint16_t)idx;
    sl->probe[sl->probe_n].mode = (uint16_t)mode;
    sl->probe[sl->probe_n].val  = val;
    sl->probe_n++;
    return 0;
}

void vt_probe_clear(struct vt_sliders *sl) {
    memset(sl->probe, 0, sizeof(sl->probe));
    sl->probe_n = 0u;
}

int vt_probe_to_json(const struct vt_sliders *sl, char *buf, size_t cap) {
    static const char *const MODE[3] = { "set", "mul", "add" };
    size_t off = 0;
    uint32_t i;
    int w = snprintf(buf, cap, "[");
    if (w < 0 || (size_t)w >= cap) return -1;
    off = (size_t)w;
    for (i = 0; i < sl->probe_n && i < VT_PROBE_MAX; i++) {
        w = snprintf(buf + off, cap - off, "%s{\"idx\":%u,\"mode\":\"%s\",\"val\":%.4f}",
                     i ? "," : "", (unsigned)sl->probe[i].idx,
                     MODE[sl->probe[i].mode > 2u ? 0u : sl->probe[i].mode],
                     (double)sl->probe[i].val);
        if (w < 0 || (size_t)w >= cap - off) return -1;
        off += (size_t)w;
    }
    w = snprintf(buf + off, cap - off, "]");
    if (w < 0 || (size_t)w >= cap - off) return -1;
    return (int)(off + (size_t)w);
}

size_t vt_tc_format_csv(char *buf, size_t cap, const uint8_t *table,
                        const float *upd, const float *rend, uint32_t n) {
    size_t off;
    uint32_t i;
    int w = snprintf(buf, cap, "pos,w0_index,w1_hash,w2,w3,w4,w5,live_update,live_render\n");
    if (w < 0 || (size_t)w >= cap) return 0;
    off = (size_t)w;
    for (i = 0; i < n; i++) {
        uint32_t wd[6];
        memcpy(wd, table + (size_t)i * VT_TC_TABLE_ENTRY, sizeof(wd));
        w = snprintf(buf + off, cap - off,
                     "%u,%08x,%08x,%08x,%08x,%08x,%08x,%.6g,%.6g\n",
                     (unsigned)i, (unsigned)wd[0], (unsigned)wd[1], (unsigned)wd[2],
                     (unsigned)wd[3], (unsigned)wd[4], (unsigned)wd[5],
                     (double)upd[i], (double)rend[i]);
        if (w < 0 || (size_t)w >= cap - off) return 0;
        off += (size_t)w;
    }
    return off;
}
