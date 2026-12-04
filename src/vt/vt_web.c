/* vt_web.c -- Lightweight single-thread select() HTTP server for PS5 & host. */
#include "vt_web.h"
#include "vt_icon_data.h"
#include "vt_ui_blob.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int vt_web_get_local_ip(char *buf, size_t cap) {
    if (!buf || cap < 16) return -1;
    snprintf(buf, cap, "<PS5-IP>");

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(53);
    dst.sin_addr.s_addr = htonl(0x01010101u); /* 1.1.1.1 (no packet sent) */

    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
        struct sockaddr_in local;
        socklen_t len = sizeof(local);
        if (getsockname(fd, (struct sockaddr *)&local, &len) == 0) {
            const char *ip = inet_ntoa(local.sin_addr);
            if (ip && strcmp(ip, "0.0.0.0") != 0 && strcmp(ip, "127.0.0.1") != 0) {
                snprintf(buf, cap, "%s", ip);
                close(fd);
                return 0;
            }
        }
    }
    close(fd);
    return -1;
}

int vt_web_start(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family      = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port        = htons(port);

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    if (listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void vt_web_stop(int srv_fd) {
    if (srv_fd >= 0) close(srv_fd);
}

static void send_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static void send_response(int fd, const char *status, const char *ctype,
                          const char *body, size_t body_len) {
    char hdr[256];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n",
        status, ctype, body_len);
    if (hlen > 0) send_all(fd, hdr, (size_t)hlen);
    if (body && body_len > 0) send_all(fd, body, body_len);
}

static void send_attachment(int fd, const char *ctype, const char *fname,
                            const char *body, size_t body_len) {
    char hdr[320];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "Content-Disposition: attachment; filename=\"%s\"\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n",
        ctype, fname, body_len);
    if (hlen > 0) send_all(fd, hdr, (size_t)hlen);
    if (body && body_len > 0) send_all(fd, body, body_len);
}

struct probe_req {
    int      clear;
    int      have_idx, have_val;
    uint32_t idx;
    uint32_t mode;
    float    val;
};

static void probe_kv_cb(const char *k, const char *v, void *ctx) {
    struct probe_req *pr = (struct probe_req *)ctx;
    if (strcmp(k, "clear") == 0) {
        pr->clear = (atoi(v) != 0);
    } else if (strcmp(k, "idx") == 0) {
        pr->idx = (uint32_t)strtoul(v, NULL, 0);   /* decimal or 0x hex */
        pr->have_idx = 1;
    } else if (strcmp(k, "mode") == 0) {
        if      (strcmp(v, "set") == 0) pr->mode = VT_MODE_SET;
        else if (strcmp(v, "mul") == 0) pr->mode = VT_MODE_MUL;
        else if (strcmp(v, "add") == 0) pr->mode = VT_MODE_ADD;
        else                            pr->mode = (uint32_t)strtoul(v, NULL, 10);
    } else if (strcmp(k, "val") == 0) {
        pr->val = (float)atof(v);
        pr->have_val = 1;
    }
}

static void send_ui_html(int fd) {
    send_response(fd, "200 OK", "text/html; charset=utf-8",
                  (const char *)VT_UI_HTML, sizeof(VT_UI_HTML));
}

static void parse_form_kv(char *body, void (*cb)(const char *k, const char *v, void *ctx),
                          void *ctx) {
    char *p = body;
    while (p && *p) {
        char *amp = strchr(p, '&');
        if (amp) *amp = '\0';
        char *eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            cb(p, eq + 1, ctx);
        }
        p = amp ? (amp + 1) : NULL;
    }
}

static void slider_kv_cb(const char *k, const char *v, void *ctx) {
    struct vt_sliders *sl = (struct vt_sliders *)ctx;
    float fv = (float)atof(v);
    uint32_t uv = (uint32_t)strtoul(v, NULL, 10);

    if      (strcmp(k, "saturation") == 0)    sl->saturation = fv;
    else if (strcmp(k, "exposure") == 0)      sl->exposure = fv;
    else if (strcmp(k, "bloom") == 0)         sl->bloom = fv;
    else if (strcmp(k, "neon_boost") == 0)    sl->neon_boost = fv;
    else if (strcmp(k, "black_level") == 0)   sl->black_level = fv;
    else if (strcmp(k, "hdr_white") == 0)     sl->hdr_white = fv;
    else if (strcmp(k, "lod_mult") == 0)      sl->lod_mult = fv;
    else if (strcmp(k, "far_clip_mult") == 0) sl->far_clip_mult = fv;
    else if (strcmp(k, "no_vignette") == 0)   sl->no_vignette = uv;
    else if (strcmp(k, "no_grain") == 0)      sl->no_grain = uv;
    else if (strcmp(k, "no_ca") == 0)         sl->no_ca = uv;
    else if (strcmp(k, "no_edge_dark") == 0)  sl->no_edge_dark = uv;
    else if (strcmp(k, "local_exp_on") == 0)  sl->local_exp_on = uv;
    else if (strcmp(k, "local_exp_off") == 0) sl->local_exp_off = uv;
}

static void camera_kv_cb(const char *k, const char *v, void *ctx) {
    struct vt_camera_cfg *cam = (struct vt_camera_cfg *)ctx;
    if      (strcmp(k, "fov_scale") == 0)   cam->fov_scale = (float)atof(v);
    else if (strcmp(k, "aspect_mode") == 0) cam->aspect_mode = (uint32_t)strtoul(v, NULL, 10);
}

static void config_kv_cb(const char *k, const char *v, void *ctx) {
    struct vt_config *cfg = (struct vt_config *)ctx;
    vt_config_set_kv(cfg, k, v);
}

static void handle_client(int cfd, struct vt_state *st) {
    char req[4096];
    struct timeval tv;
    tv.tv_sec  = 1;
    tv.tv_usec = 0;
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    ssize_t n = recv(cfd, req, sizeof(req) - 1, 0);
    if (n <= 0) return;
    size_t total = (size_t)n;
    req[total] = '\0';

    /* Read any remaining POST body bytes when headers & body arrive in separate TCP packets */
    char *hdr_end = strstr(req, "\r\n\r\n");
    if (hdr_end) {
        size_t hdr_len = (size_t)(hdr_end + 4 - req);
        size_t clen = 0;
        const char *cl = strstr(req, "Content-Length:");
        if (!cl) cl = strstr(req, "content-length:");
        if (cl && cl < hdr_end)
            clen = (size_t)strtoul(cl + 15, NULL, 10);
        while (clen > 0 && (total - hdr_len) < clen && total < sizeof(req) - 1) {
            ssize_t r = recv(cfd, req + total, sizeof(req) - 1 - total, 0);
            if (r <= 0) break;
            total += (size_t)r;
            req[total] = '\0';
        }
    }

    /* Extract method and path */
    char method[16] = {0}, path[128] = {0};
    if (sscanf(req, "%15s %127s", method, path) != 2) {
        send_response(cfd, "400 Bad Request", "text/plain", "Bad Request", 11);
        return;
    }

    char *body = hdr_end ? (hdr_end + 4) : (req + total);

    if (strcmp(method, "GET") == 0 && strcmp(path, "/") == 0) {
        send_ui_html(cfd);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/icon.png") == 0) {
        send_response(cfd, "200 OK", "image/png",
                      (const char *)VT_ICON_PNG, sizeof(VT_ICON_PNG));
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
        char sl_json[512], cfg_json[768], cam_json[128], out[2800];
        vt_sliders_to_json(&st->sliders, sl_json, sizeof(sl_json));
        vt_config_to_json(&st->cfg, cfg_json, sizeof(cfg_json));
        vt_camera_to_json(&st->cam, cam_json, sizeof(cam_json));
        int len = snprintf(out, sizeof(out),
            "{\"version\":\"%s\",\"game_attached\":%d,\"pid\":%d,"
            "\"live_fps\":%.1f,\"frame_count\":%llu,\"auto_lod\":%.2f,\"drs_pct\":%u,"
            "\"preset\":%u,\"preset_name\":\"%s\",\"active_overrides\":%u,"
            "\"lod_lock\":%u,\"sky_fix\":%u,\"quality_lock\":%u,"
            "\"fg_flips\":%u,\"fg_skips\":%u,\"fg_avg_dt_us\":%u,"
            "\"fg_rate\":%u,\"fg_reg_state\":%u,"
            "\"cpu_temp_c\":%d,\"soc_temp_c\":%d,\"is_pro\":%d,"
            "\"fw_str\":\"%x.%02x\",\"hz120\":%d,\"fg_conflict\":%d,"
            "\"title_id\":\"%s\","
            "\"camera\":%s,\"sliders\":%s,\"config\":%s}",
            VT_VERSION, st->game_attached ? 1 : 0, st->game_pid,
            (double)st->live_fps, (unsigned long long)st->shm.frame_count,
            (double)st->auto_lod, st->drs_pct, st->cfg.preset, vt_preset_name(st->cfg.preset),
            st->shm.count, st->lod_lock, st->sky_fix, st->quality_lock,
            st->fg_flips, st->fg_skips, st->fg_avg_dt_us,
            st->fg_rate, st->fg_reg_state,
            st->cpu_temp_c, st->soc_temp_c, st->is_pro,
            st->fw_ver >> 24, (st->fw_ver >> 16) & 0xffu,
            st->hz120_active, st->fg_cave_conflict,
            st->title_id[0] ? st->title_id : "",
            cam_json, sl_json, cfg_json);
        if (len > 0) {
            if (len >= (int)sizeof(out)) len = (int)sizeof(out) - 1;
            send_response(cfd, "200 OK", "application/json", out, (size_t)len);
        }
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/tc_dump.csv") == 0) {
        static const char fail_msg[] = "Dump failed. Is GTA VI running and attached?";
        char *csv = NULL;
        size_t csv_len = 0;
        if (!st->on_tc_dump || st->on_tc_dump(st, &csv, &csv_len) != 0 || !csv) {
            send_response(cfd, "503 Service Unavailable", "text/plain",
                          fail_msg, sizeof(fail_msg) - 1);
            return;
        }
        send_attachment(cfd, "text/csv", "tc_dump.csv", csv, csv_len);
        free(csv);
        return;
    }

    /* Live probe, GET so it can be typed into a phone's address bar:
     *   /api/probe?idx=840&mode=mul&val=1.2     (mode = set | mul | add, default set)
     *   /api/probe?clear=1                      (remove all probes)
     *   /api/probe                              (list active probes) */
    if (strcmp(method, "GET") == 0 && strncmp(path, "/api/probe", 10) == 0 &&
        (path[10] == '\0' || path[10] == '?')) {
        struct probe_req pr;
        char pj[512], out[640];
        const char *err = NULL;
        memset(&pr, 0, sizeof(pr));
        if (path[10] == '?') parse_form_kv(path + 11, probe_kv_cb, &pr);
        if (pr.clear) {
            vt_probe_clear(&st->sliders);
        } else if (pr.have_idx || pr.have_val) {
            if (!pr.have_idx || !pr.have_val) {
                err = "need both idx and val";
            } else {
                int rc = vt_probe_set(&st->sliders, pr.idx, pr.mode, pr.val);
                if (rc == -1) err = "invalid idx (0-1406), mode (set/mul/add) or val";
                else if (rc == -2) err = "probe table full (max 8), use clear=1";
            }
        }
        if (!err && (pr.clear || pr.have_idx)) {
            vt_build_shm(&st->shm, st->cfg.preset, &st->sliders, st->auto_lod);
            if (st->on_live_update) st->on_live_update(st);
        }
        if (vt_probe_to_json(&st->sliders, pj, sizeof(pj)) < 0) snprintf(pj, sizeof(pj), "[]");
        int len = snprintf(out, sizeof(out), "{\"ok\":%s,%s%s%s\"probes\":%s}",
                           err ? "false" : "true",
                           err ? "\"error\":\"" : "", err ? err : "", err ? "\"," : "", pj);
        if (len > 0) {
            if (len >= (int)sizeof(out)) len = (int)sizeof(out) - 1;
            send_response(cfd, "200 OK", "application/json", out, (size_t)len);
        }
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/camera") == 0) {
        parse_form_kv(body, camera_kv_cb, &st->cam);
        vt_camera_clamp(&st->cam);
        vt_camera_build_shm(&st->cam_shm, &st->cam);
        if (st->on_camera_update) st->on_camera_update(st);
        send_response(cfd, "200 OK", "application/json", "{\"ok\":true}", 11);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/antidowngrade") == 0) {
        char *p;
        if ((p = strstr(body, "lod_lock=")) != NULL)
            st->lod_lock = (strtoul(p + 9, NULL, 10) != 0) ? 1u : 0u;
        if ((p = strstr(body, "sky_fix=")) != NULL)
            st->sky_fix = (strtoul(p + 8, NULL, 10) != 0) ? 1u : 0u;
        if ((p = strstr(body, "quality_lock=")) != NULL)
            st->quality_lock = (strtoul(p + 13, NULL, 10) != 0) ? 1u : 0u;
        if (st->on_lod_lock_update) st->on_lod_lock_update(st);
        send_response(cfd, "200 OK", "application/json", "{\"ok\":true}", 11);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/preset") == 0) {
        char *p = strstr(body, "preset=");
        if (p) {
            uint32_t pid = (uint32_t)strtoul(p + 7, NULL, 10);
            if (pid < VT_PRESET_COUNT) {
                st->cfg.preset = pid;
                vt_sliders_from_preset(&st->sliders, pid);
                vt_build_shm(&st->shm, st->cfg.preset, &st->sliders, st->auto_lod);
                if (st->on_live_update) st->on_live_update(st);
            }
        }
        send_response(cfd, "200 OK", "application/json", "{\"ok\":true}", 11);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/sliders") == 0) {
        parse_form_kv(body, slider_kv_cb, &st->sliders);
        vt_sliders_clamp(&st->sliders);
        vt_build_shm(&st->shm, st->cfg.preset, &st->sliders, st->auto_lod);
        if (st->on_live_update) st->on_live_update(st);
        send_response(cfd, "200 OK", "application/json", "{\"ok\":true}", 11);
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/config") == 0) {
        parse_form_kv(body, config_kv_cb, &st->cfg);
        if (st->on_config_save) st->on_config_save(st);
        send_response(cfd, "200 OK", "application/json", "{\"ok\":true}", 11);
        return;
    }

    send_response(cfd, "404 Not Found", "text/plain", "Not Found", 9);
}

void vt_web_poll(int srv_fd, struct vt_state *st, int timeout_ms) {
    if (srv_fd < 0) return;

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(srv_fd, &rfds);

    struct timeval tv;
    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    if (select(srv_fd + 1, &rfds, NULL, NULL, &tv) > 0 && FD_ISSET(srv_fd, &rfds)) {
        int cfd = accept(srv_fd, NULL, NULL);
        if (cfd >= 0) {
            struct timeval ctv = { 1, 0 };
            setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof(ctv));
            setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &ctv, sizeof(ctv));
            handle_client(cfd, st);
            close(cfd);
        }
    }
}
