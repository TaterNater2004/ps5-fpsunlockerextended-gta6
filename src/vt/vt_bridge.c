/* vt_bridge.c -- ViceTuner live modules & HTTP Web UI bridge. */
#include "offsets.h"
#include "vt_bridge.h"

#include "vt_antidowngrade.h"
#include "vt_camera.h"
#include "vt_mediatile.h"
#include "vt_timecycle.h"
#include "fg_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define G_DRS_SCALE_RVA      VT_DRS_SCALE_RVA

static struct vt_bridge_io g_io;
static struct vt_state     g_st;
static int                 g_srv_fd = -1;
static unsigned long       g_last_fps_ms = 0;
static unsigned long       g_last_temp_ms = 0;
static uint64_t            g_last_fc = 0;
static int                 g_low_streak = 0;
static int                 g_high_streak = 0;
static int                 g_drs_low_streak = 0;
static int                 g_drs_high_streak = 0;

static unsigned long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long)((uint64_t)t.tv_sec * 1000ull + (uint64_t)t.tv_nsec / 1000000ull);
}

static void push_shm_to_game(struct vt_state *st) {
    if (!st->game_attached || !g_io.write_mem) return;
    g_io.write_mem((uint32_t)st->game_pid,
                   st->game_base + VT_TC_SHM_RVA + 8u,
                   (const uint8_t *)&st->shm.enabled,
                   sizeof(st->shm) - 8u);
}

static void push_camera_to_game(struct vt_state *st) {
    if (!st->game_attached || !g_io.write_mem) return;
    g_io.write_mem((uint32_t)st->game_pid,
                   st->game_base + VT_CAM_SHM_RVA,
                   (const uint8_t *)&st->cam_shm,
                   sizeof(st->cam_shm));
}

static void apply_patch_group(uint32_t pid, uint64_t base,
                              const struct vt_patch_site *sites, size_t n, int enable) {
    size_t i;
    if (!g_io.read_mem || !g_io.write_mem) return;
    for (i = 0; i < n; i++) {
        uint8_t cur[16];
        const uint8_t *want = enable ? sites[i].patched : sites[i].orig;
        const uint8_t *other = enable ? sites[i].orig : sites[i].patched;
        if (sites[i].len > sizeof(cur)) continue;
        if (g_io.read_mem(pid, base + sites[i].rva, cur, sites[i].len)) continue;
        if (memcmp(cur, want, sites[i].len) == 0) continue;
        if (memcmp(cur, other, sites[i].len) != 0) continue;
        g_io.write_mem(pid, base + sites[i].rva, want, sites[i].len);
    }
}

static void apply_antidowngrade_to_game(struct vt_state *st) {
    if (!st->game_attached || !g_io.write_mem) return;
    uint32_t pid = (uint32_t)st->game_pid;
    uint64_t base = st->game_base;
    if (st->sky_fix) {
        static const float sky_const[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        g_io.write_mem(pid, base + VT_SKY_CONST_RVA, (const uint8_t *)sky_const, sizeof(sky_const));
    }
    apply_patch_group(pid, base, VT_SKY_FIX_SITES, VT_SKY_FIX_COUNT, (int)st->sky_fix);
    apply_patch_group(pid, base, VT_LOD_LOCK_SITES, VT_LOD_LOCK_COUNT, (int)st->lod_lock);
    apply_patch_group(pid, base, VT_QUALITY_LOCK_SITES, VT_QUALITY_LOCK_COUNT, (int)st->quality_lock);
}

static void install_timecycle_hook(struct vt_state *st) {
    uint8_t cur[7];
    uint32_t pid = (uint32_t)st->game_pid;
    uint64_t base = st->game_base;
    if (!g_io.read_mem || !g_io.write_mem) return;
    if (g_io.read_mem(pid, base + VT_TC_HOOK_RVA, cur, 7)) return;
    if (memcmp(cur, VT_TC_HOOK_PATCH, 7) == 0) {
        push_shm_to_game(st);
        return;
    }
    if (memcmp(cur, VT_TC_HOOK_ORIG, 7) != 0) {
        if (g_io.log_fn) g_io.log_fn("WARN", "vt: timecycle hook bytes mismatch");
        return;
    }
    g_io.write_mem(pid, base + VT_TC_SHM_RVA, (const uint8_t *)&st->shm, sizeof(st->shm));
    g_io.write_mem(pid, base + VT_TC_CAVE_RVA, VT_TC_CAVE_BYTES, sizeof(VT_TC_CAVE_BYTES));
    g_io.write_mem(pid, base + VT_TC_HOOK_RVA, VT_TC_HOOK_PATCH, 7);
    if (g_io.log_fn) g_io.log_fn("OK", "vt: timecycle ReShade hook installed (0x%x)", VT_TC_CAVE_RVA);
}

static void install_camera_hooks(struct vt_state *st) {
    uint8_t cur[8];
    uint32_t pid = (uint32_t)st->game_pid;
    uint64_t base = st->game_base;
    if (!g_io.read_mem || !g_io.write_mem) return;
    push_camera_to_game(st);
    if (!g_io.read_mem(pid, base + VT_CAM_FOV_RVA, cur, 8) &&
        memcmp(cur, VT_CAM_FOV_ORIG, 8) == 0) {
        g_io.write_mem(pid, base + VT_CAM_FOV_CAVE_RVA, VT_CAM_FOV_CAVE, sizeof(VT_CAM_FOV_CAVE));
        g_io.write_mem(pid, base + VT_CAM_FOV_RVA, VT_CAM_FOV_PATCH, 8);
    }
    if (!g_io.read_mem(pid, base + VT_CAM_ASP_RVA, cur, 8) &&
        memcmp(cur, VT_CAM_ASP_ORIG, 8) == 0) {
        g_io.write_mem(pid, base + VT_CAM_ASP_CAVE_RVA, VT_CAM_ASP_CAVE, sizeof(VT_CAM_ASP_CAVE));
        g_io.write_mem(pid, base + VT_CAM_ASP_RVA, VT_CAM_ASP_PATCH, 8);
    }
    if (g_io.log_fn) g_io.log_fn("OK", "vt: camera FOV/Aspect hooks installed");
}

static void on_live_update_cb(struct vt_state *st) {
    vt_config_save(&st->cfg, VT_CONFIG_PATH);
    push_shm_to_game(st);
}

static void on_camera_update_cb(struct vt_state *st) {
    push_camera_to_game(st);
}

static void on_lod_lock_update_cb(struct vt_state *st) {
    apply_antidowngrade_to_game(st);
}

static void push_fg_ctrl_to_game(struct vt_state *st) {
    struct fg_rt_ctrl ctrl;
    if (!st->game_attached || !g_io.write_mem) return;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.fg_paused = st->cfg.fg ? 0u : 1u;
    ctrl.fg_lfc    = (st->cfg.fg == 2u) ? 1u : 0u;
    g_io.write_mem((uint32_t)st->game_pid,
                   st->game_base + FG_RT_CTRL_RVA,
                   (const uint8_t *)&ctrl, sizeof(ctrl));
}

static void push_drs_scale_to_game(struct vt_state *st, uint32_t pct) {
    if (!st->game_attached || !g_io.write_mem || st->drs_max_pct == 0u) return;
    if (pct > st->drs_max_pct) pct = st->drs_max_pct;
    if (pct < 45u) pct = 45u;
    uint32_t out_w = (st->drs_out_res == 1440u) ? 2560u : (st->drs_out_res == 1080u ? 1920u : 3840u);
    uint32_t rw = ((out_w * pct + 50u) / 100u + 2u) & ~3u;
    float scale = ((float)rw + 0.45f) / (float)out_w;
    st->drs_pct = pct;
    g_io.write_mem((uint32_t)st->game_pid, st->game_base + G_DRS_SCALE_RVA,
                   (const uint8_t *)&scale, sizeof(scale));
}

/* Read `len` bytes of game memory in small chunks. Returns 0 on success. */
static int read_chunked(uint32_t pid, uint64_t addr, uint8_t *dst, size_t len) {
    size_t off = 0;
    while (off < len) {
        uint32_t n = (len - off > 2048u) ? 2048u : (uint32_t)(len - off);
        if (g_io.read_mem(pid, addr + off, dst + off, n) != 0) return -1;
        off += n;
    }
    return 0;
}

#define VT_TC_DUMP_PATH "/data/vicetuner/tc_dump.csv"
#define VT_TC_DUMP_CAP  (VT_TC_VAR_COUNT * 120u + 256u)

/* Dumps the game's 1407-entry timecycle variable table plus both live value arrays
 * as CSV (served at /tc_dump.csv and also saved to VT_TC_DUMP_PATH). */
static int on_tc_dump_cb(struct vt_state *st, char **out, size_t *out_len) {
    const uint32_t n = VT_TC_VAR_COUNT;
    const size_t tlen = (size_t)n * VT_TC_TABLE_ENTRY;
    uint8_t *table = (uint8_t *)malloc(tlen);
    float   *upd   = (float *)malloc((size_t)n * sizeof(float));
    float   *rend  = (float *)malloc((size_t)n * sizeof(float));
    char    *csv   = (char *)malloc(VT_TC_DUMP_CAP);
    int rc = -1;
    uint32_t pid;
    uint64_t base;

    if (!table || !upd || !rend || !csv) goto done;
    if (!st->game_attached || !g_io.read_mem) goto done;
    pid  = (uint32_t)st->game_pid;
    base = st->game_base;

    if (read_chunked(pid, base + VT_TC_TABLE_RVA,  table, tlen) != 0 ||
        read_chunked(pid, base + VT_TC_UPDATE_RVA, (uint8_t *)upd,  (size_t)n * sizeof(float)) != 0 ||
        read_chunked(pid, base + VT_TC_RENDER_RVA, (uint8_t *)rend, (size_t)n * sizeof(float)) != 0) {
        if (g_io.log_fn) g_io.log_fn("WARN", "vt: timecycle dump read failed");
        goto done;
    }

    {
        size_t len = vt_tc_format_csv(csv, VT_TC_DUMP_CAP, table, upd, rend, n);
        if (len == 0) goto done;
        {
            FILE *f = fopen(VT_TC_DUMP_PATH, "w");
            if (f) {
                size_t wr = fwrite(csv, 1, len, f);
                (void)wr;
                fclose(f);
            }
        }
        if (g_io.log_fn) g_io.log_fn("OK", "vt: timecycle dump %zu bytes -> %s", len, VT_TC_DUMP_PATH);
        *out = csv;
        *out_len = len;
        csv = NULL;   /* ownership passes to the caller */
        rc = 0;
    }
done:
    free(table);
    free(upd);
    free(rend);
    free(csv);
    return rc;
}

static void on_config_save_cb(struct vt_state *st) {
    vt_config_save(&st->cfg, VT_CONFIG_PATH);
    push_fg_ctrl_to_game(st);
    if (st->cfg.drs == 0u && st->drs_max_pct > 0u && st->drs_pct != st->drs_max_pct) {
        g_drs_low_streak = 0;
        g_drs_high_streak = 0;
        push_drs_scale_to_game(st, st->drs_max_pct);
    }
    if (g_io.log_fn) g_io.log_fn("INFO", "vt: saved config to %s", VT_CONFIG_PATH);
    if (g_io.on_cfg_change) g_io.on_cfg_change(&st->cfg, 1);
}

int vt_bridge_init(const struct vt_bridge_io *io, struct vt_config *out_cfg,
                   char *out_url, size_t url_cap) {
    char ip[64];
    if (io) g_io = *io;
    memset(&g_st, 0, sizeof(g_st));
    g_st.auto_lod           = 1.00f;
    g_st.on_live_update     = on_live_update_cb;
    g_st.on_camera_update   = on_camera_update_cb;
    g_st.on_lod_lock_update = on_lod_lock_update_cb;
    g_st.on_config_save     = on_config_save_cb;
    g_st.on_tc_dump         = on_tc_dump_cb;

    if (vt_config_load(&g_st.cfg, VT_CONFIG_PATH) != 0) {
        if (vt_config_load(&g_st.cfg, VT_LEGACY_PATH) == 0) {
            if (g_io.log_fn)
                g_io.log_fn("INFO", "vt: migrated legacy settings from %s", VT_LEGACY_PATH);
        }
        vt_config_save(&g_st.cfg, VT_CONFIG_PATH);
    }
    vt_sliders_from_preset(&g_st.sliders, g_st.cfg.preset);
    vt_build_shm(&g_st.shm, g_st.cfg.preset, &g_st.sliders, g_st.auto_lod);
    vt_camera_defaults(&g_st.cam);
    vt_camera_build_shm(&g_st.cam_shm, &g_st.cam);

    g_srv_fd = vt_web_start((uint16_t)g_st.cfg.web_port);
    vt_web_get_local_ip(ip, sizeof(ip));
    if (out_url && url_cap > 0)
        snprintf(out_url, url_cap, "http://%s:%u", ip, g_st.cfg.web_port);
    if (g_srv_fd >= 0) {
        if (g_io.log_fn)
            g_io.log_fn("OK", "vt: Web UI listening on http://%s:%u", ip, g_st.cfg.web_port);
    } else if (g_io.log_fn) {
        g_io.log_fn("WARN", "vt: failed to bind Web UI port %u", g_st.cfg.web_port);
    }

    vt_mediatile_setup((uint16_t)g_st.cfg.web_port, g_io.log_fn);
    g_last_fps_ms = now_ms();
    if (out_cfg) *out_cfg = g_st.cfg;
    return (g_srv_fd >= 0) ? 0 : -1;
}

void vt_bridge_set_sysinfo(int is_pro, uint32_t fw_ver) {
    g_st.is_pro = is_pro ? 1 : 0;
    g_st.fw_ver = fw_ver;
}

void vt_bridge_set_compat(int hz120_active, int fg_cave_conflict, const char *title_id) {
    g_st.hz120_active     = hz120_active ? 1 : 0;
    g_st.fg_cave_conflict = fg_cave_conflict ? 1 : 0;
    if (title_id && title_id[0]) {
        snprintf(g_st.title_id, sizeof(g_st.title_id), "%s", title_id);
    }
}

void vt_bridge_set_drs_bounds(uint32_t boot_res_pct, uint32_t output_res) {
    g_st.drs_max_pct = boot_res_pct;
    g_st.drs_pct     = boot_res_pct;
    g_st.drs_out_res = output_res;
    g_drs_low_streak = 0;
    g_drs_high_streak = 0;
}

void vt_bridge_attach(uint32_t pid, uint64_t base) {
    g_st.game_pid      = (int)pid;
    g_st.game_base     = base;
    g_st.game_attached = 1;
    g_last_fc          = 0;
    g_low_streak       = 0;
    g_high_streak      = 0;
    g_last_fps_ms      = now_ms();
    install_timecycle_hook(&g_st);
    install_camera_hooks(&g_st);
    push_fg_ctrl_to_game(&g_st);
    if (g_st.lod_lock || g_st.sky_fix || g_st.quality_lock)
        apply_antidowngrade_to_game(&g_st);
}

void vt_bridge_detach(void) {
    g_st.game_attached = 0;
    g_st.game_pid      = 0;
    g_st.game_base     = 0;
    g_st.live_fps      = 0.0f;
    g_st.auto_lod      = 1.00f;
    g_st.fg_flips      = 0u;
    g_st.fg_skips      = 0u;
    g_st.fg_avg_dt_us  = 0u;
    g_st.fg_rate       = 0u;
    g_st.fg_reg_state  = 0u;
    g_st.hz120_active  = 0;
    g_st.fg_cave_conflict = 0;
    g_st.title_id[0]   = '\0';
    g_last_fc          = 0;
    g_low_streak       = 0;
    g_high_streak      = 0;
}

void vt_bridge_poll(int timeout_ms) {
    vt_web_poll(g_srv_fd, &g_st, timeout_ms);
    unsigned long now = now_ms();
    if (g_io.read_temps && (g_last_temp_ms == 0 || now - g_last_temp_ms >= 1000u)) {
        g_last_temp_ms = now;
        g_io.read_temps(&g_st.cpu_temp_c, &g_st.soc_temp_c);
    }
    if (!g_st.game_attached || !g_io.read_mem) return;

    if (now - g_last_fps_ms < 500u) return;
    unsigned long dt = now - g_last_fps_ms;
    g_last_fps_ms = now;

    uint64_t fc = 0;
    if (g_io.read_mem((uint32_t)g_st.game_pid, g_st.game_base + VT_TC_SHM_RVA,
                      (uint8_t *)&fc, sizeof(fc)) != 0)
        return;

    g_st.shm.frame_count = fc;
    if (g_last_fc > 0 && fc >= g_last_fc && dt > 0) {
        g_st.live_fps = (float)(fc - g_last_fc) * 1000.0f / (float)dt;
        if (g_st.cfg.auto_fps == 40u || g_st.cfg.auto_fps == 60u) {
            float target = (float)g_st.cfg.auto_fps;
            if (g_st.live_fps < target - 3.0f) {
                g_high_streak = 0;
                if (++g_low_streak >= 3 && g_st.auto_lod > 0.55f) {
                    g_st.auto_lod -= 0.05f;
                    g_low_streak = 0;
                    vt_build_shm(&g_st.shm, g_st.cfg.preset, &g_st.sliders, g_st.auto_lod);
                    push_shm_to_game(&g_st);
                }
            } else if (g_st.live_fps >= target - 0.5f) {
                g_low_streak = 0;
                if (++g_high_streak >= 8 && g_st.auto_lod < 1.00f) {
                    g_st.auto_lod += 0.05f;
                    if (g_st.auto_lod > 1.00f) g_st.auto_lod = 1.00f;
                    g_high_streak = 0;
                    vt_build_shm(&g_st.shm, g_st.cfg.preset, &g_st.sliders, g_st.auto_lod);
                    push_shm_to_game(&g_st);
                }
            }
        }
        /* Dynamic Resolution Scaling (DRS): smoothly scales down within boot VRAM ceiling */
        if (g_st.cfg.drs > 0u && g_st.drs_max_pct >= 47u) {
            float target = (float)g_st.cfg.drs;
            uint32_t floor_pct = (g_st.drs_max_pct > 60u) ? (g_st.drs_max_pct - 15u) : 45u;
            if (floor_pct < 45u) floor_pct = 45u;
            if (g_st.live_fps < target - 2.5f) {
                g_drs_high_streak = 0;
                if (++g_drs_low_streak >= 2 && g_st.drs_pct > floor_pct) {
                    uint32_t next_pct = (g_st.drs_pct >= floor_pct + 2u) ? (g_st.drs_pct - 2u) : floor_pct;
                    g_drs_low_streak = 0;
                    push_drs_scale_to_game(&g_st, next_pct);
                }
            } else if (g_st.live_fps >= target - 0.5f) {
                g_drs_low_streak = 0;
                if (++g_drs_high_streak >= 6 && g_st.drs_pct < g_st.drs_max_pct) {
                    uint32_t next_pct = (g_st.drs_pct + 2u <= g_st.drs_max_pct) ? (g_st.drs_pct + 2u) : g_st.drs_max_pct;
                    g_drs_high_streak = 0;
                    push_drs_scale_to_game(&g_st, next_pct);
                }
            }
        }
    }
    g_last_fc = fc;

    /* Sample live FrameGen telemetry from FG_RT_CTX_RVA if active */
    {
        struct fg_rt_ctx fctx;
        if (g_io.read_mem((uint32_t)g_st.game_pid, g_st.game_base + FG_RT_CTX_RVA,
                          (uint8_t *)&fctx, sizeof(fctx)) == 0 &&
            fctx.reg_state != 0u) {
            g_st.fg_flips     = fctx.fg_flip_cnt;
            g_st.fg_skips     = fctx.fg_skip_cnt;
            g_st.fg_avg_dt_us = fctx.avg_dt_us;
            g_st.fg_rate      = (uint32_t)fctx.game_flip_rate;
            g_st.fg_reg_state = fctx.reg_state;
        }
    }
}

void vt_bridge_shutdown(void) {
    vt_web_stop(g_srv_fd);
    g_srv_fd = -1;
}

void vt_bridge_reload_config(void) {
    vt_config_load(&g_st.cfg, VT_CONFIG_PATH);
}

const struct vt_config *vt_bridge_config(void) {
    return &g_st.cfg;
}
