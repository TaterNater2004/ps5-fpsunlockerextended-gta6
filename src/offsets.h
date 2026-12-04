/* offsets.h -- Centralized PPSA38500 (v01.000.000 / v01.002.002) eboot.bin RVAs.
 *
 * Memory layout summary (all caves placed above CheatRunner 0x8f69300..0x8f6a7b0):
 *   .text tail caves:
 *     0x08f6a800 .. 0x08f6a89f : VT_TC_CAVE_RVA      (160 B, Timecycle ReShade hook)
 *     0x08f6a8b0 .. 0x08f6a8da : VT_CAM_FOV_CAVE_RVA ( 43 B, Camera FOV + TAA sync)
 *     0x08f6a8e0 .. 0x08f6a8fb : VT_CAM_ASP_CAVE_RVA ( 28 B, Ultrawide Aspect hook)
 *     0x08f6a900 .. 0x08f6a96e : FORCE120_CAVE_RVA   (111 B, HDMI 120 Hz GOT hook)
 *     0x08f6a970 .. 0x08f6c000 : FG_RUNTIME_BLOB     (dynamic top-down placement)
 *   RELRO padding (untouched by crt0 .bss zeroing):
 *     0x0a3eda20               : VT_DRS_SCALE_RVA    (  4 B, live DRS render scale)
 *     0x0a3eda30               : FG_RT_CTRL_RVA      ( 16 B, FrameGen live control)
 *     0x0a3eda40               : FG_RT_SYMS_RVA      (immutable fg_rt_syms)
 *   .bss scratch (0x0dc86000..0x0dc86fff):
 *     0x0dc86000               : VT_TC_SHM_RVA       (Timecycle SHM)
 *     0x0dc86300               : VT_CAM_SHM_RVA      (Camera SHM)
 *     0x0dc86900               : FG_RT_CTX_RVA       (FrameGen runtime ctx)
 */
#ifndef OFFSETS_H
#define OFFSETS_H

/* FrameGen runtime & game globals */
#define FG_RT_CAVE_MIN_RVA     0x08f69300u
#define FG_RT_CAVE_END_RVA     0x08f6c000u
#define FG_RT_CTRL_RVA         0x0a3eda30u
#define FG_RT_SYMS_RVA         0x0a3eda40u
#define FG_RT_CTX_RVA          0x0dc86900u
#define FG_TARGET_FT_US_RVA    0x0e3be220ull /* g_TargetFrameTimeUs in eboot.bin */
#define FG_WEATHER_STATE_RVA   0x0d796d10ull /* CWeather runtime state for telemetry */

/* Live Dynamic Resolution Scaling (RELRO padding, untouched by crt0) */
#define VT_DRS_SCALE_RVA       0x0a3eda20u

/* ViceTuner Timecycle / ReShade hook & game buffers */
#define VT_TC_HOOK_RVA         0x064b3f68u  /* mov rax, [0xa3e9fa8] (7B) in PostFX builder */
#define VT_TC_CAVE_RVA         0x08f6a800u  /* executable padding at end of .text */
#define VT_TC_SHM_RVA          0x0dc86000u  /* unused zero RW space in .bss (4 KB) */
#define VT_TC_UPDATE_RVA       0x0d799580u  /* update-thread 1407-float array */
#define VT_TC_RENDER_RVA       0x0d79ac40u  /* render-thread 1407-float double buffer */
#define VT_TC_TABLE_RVA        0x09e48870u  /* 1407 x 24 B variable table: idx, joaat, default, ... (issue #20) */
#define VT_TC_TABLE_ENTRY      24u
#define VT_FWTIMER_FPS_RVA     0x0e76ac94u  /* fwTimer computed 1.0f / dt float */

/* ViceTuner Camera FOV & Ultrawide Aspect hooks */
#define VT_CAM_FOV_RVA         0x00a7a35bu  /* vmovss xmm0, dword ptr [rbp - 0xe30] (8B) */
#define VT_CAM_ASP_RVA         0x00a7a32cu  /* vmovss dword ptr [rbp - 0xee0], xmm1 (8B) */
#define VT_CAM_FOV_CAVE_RVA    0x08f6a8b0u  /* 43-byte FOV + TAA sync cave */
#define VT_CAM_ASP_CAVE_RVA    0x08f6a8e0u  /* 28-byte Aspect multiplier cave */
#define VT_CAM_SHM_RVA         0x0dc86300u  /* 8 bytes in .bss: {fov_scale, asp_scale} */

#endif /* OFFSETS_H */
