#define _GNU_SOURCE
#include "http_api_media.h"

#if HARMONY_NOW_PLAYING_V2

#include "config_sanitize.h"
#include "config_store.h"
#include "device_state.h"
#include "ha_catalog.h"
#include "ha_command.h"
#include "http_util.h"
#include "hw_action.h"
#include "media_now_playing.h"
#include "orchestrator.h"
#include "plugin_mgr.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_media_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_media_inited;
static np_watch_t g_watch;
static np_hold_t g_hold;
static np_wait_key_t g_wait_key;
static char g_last_activity[64];

static long long media_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static void media_ensure_init_locked(void) {
    if (!g_media_inited) {
        np_watch_init(&g_watch);
        np_hold_clear(&g_hold);
        np_wait_key_cancel(&g_wait_key);
        g_media_inited = 1;
    }
}

static void id_to_buf(const cJSON *jid, char *out, size_t sz) {
    out[0] = '\0';
    if (!jid || sz == 0) return;
    if (cJSON_IsString(jid) && jid->valuestring) snprintf(out, sz, "%s", jid->valuestring);
    else if (cJSON_IsNumber(jid)) snprintf(out, sz, "%ld", (long)jid->valuedouble);
}

static const char *playing_name(int p) {
    if (p == 1) return "playing";
    if (p == 2) return "paused";
    if (p == 3) return "idle";
    return NULL;
}

static const char *repeat_name(int r) {
    if (r == 1) return "off";
    if (r == 2) return "one";
    if (r == 3) return "all";
    return NULL;
}

static int action_code(const char *a) {
    if (!a || strcmp(a, "tap") == 0) return HW_BTN_ACTION_TAP;
    if (strcmp(a, "press") == 0) return HW_BTN_ACTION_PRESS;
    if (strcmp(a, "hold") == 0) return HW_BTN_ACTION_REPEAT;
    if (strcmp(a, "release") == 0) return HW_BTN_ACTION_RELEASE;
    return HW_BTN_ACTION_TAP;
}

/* Read the active activity's mediaDevice and deviceIds (up to max_ids).
 * Returns 1 if an activity is running (not "-1" / ""), else 0. */
static int read_active_activity(char *act_id, size_t act_sz,
                                char *media_dev, size_t md_sz,
                                char dev_ids[][64], const char *dev_ptrs[], int max_ids, int *n_devs) {
    act_id[0] = '\0';
    media_dev[0] = '\0';
    *n_devs = 0;
    const char *cur = orch_get_current_activity();
    if (!cur || !cur[0] || strcmp(cur, "-1") == 0) return 0;
    snprintf(act_id, act_sz, "%s", cur);

    cfg_snap_t *snap = NULL;
    const cJSON *root = config_store_activities_acquire(&snap);
    const cJSON *acts = root ? (cJSON_IsArray(root) ? root : cJSON_GetObjectItemCaseSensitive(root, "activities")) : NULL;
    const cJSON *a = NULL;
    int found = 0;
    cJSON_ArrayForEach(a, acts) {
        char id[64];
        id_to_buf(cJSON_GetObjectItemCaseSensitive(a, "id"), id, sizeof(id));
        if (strcmp(id, cur) != 0) continue;
        found = 1;
        const char *md = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "mediaDevice"));
        if (md && md[0]) snprintf(media_dev, md_sz, "%s", md);
        const cJSON *darr = cJSON_GetObjectItemCaseSensitive(a, "deviceIds");
        const cJSON *di = NULL;
        cJSON_ArrayForEach(di, darr) {
            if (*n_devs >= max_ids) break;
            id_to_buf(di, dev_ids[*n_devs], 64);
            if (dev_ids[*n_devs][0]) {
                dev_ptrs[*n_devs] = dev_ids[*n_devs];
                (*n_devs)++;
            }
        }
        break;
    }
    config_store_release(&snap);
    return found;
}

static void build_hold_overlay_locked(ds_np_hold_t *out) {
    memset(out, 0, sizeof(*out));
    if (!g_hold.active) return;
    snprintf(out->device, sizeof(out->device), "%s", g_hold.device);
    out->playing = g_hold.playing;
    out->has_title = g_hold.title[0] ? 1 : 0;
}

static cJSON *session_json_from_view(const char *device, const ds_media_view_t *v) {
    cJSON *s = cJSON_CreateObject();
    if (!s) return NULL;
    cJSON_AddStringToObject(s, "device", device);
    const char *pn = playing_name(v->playing);
    if (pn) cJSON_AddStringToObject(s, "playing", pn);
    else cJSON_AddNullToObject(s, "playing");
    if (v->title[0]) cJSON_AddStringToObject(s, "title", v->title);
    else cJSON_AddNullToObject(s, "title");
    if (v->artist[0]) cJSON_AddStringToObject(s, "artist", v->artist);
    else cJSON_AddNullToObject(s, "artist");
    if (v->album[0]) cJSON_AddStringToObject(s, "album", v->album);
    else cJSON_AddNullToObject(s, "album");
    if (v->app[0]) cJSON_AddStringToObject(s, "app", v->app);
    else cJSON_AddNullToObject(s, "app");
    if (v->has_elapsed) cJSON_AddNumberToObject(s, "elapsed", (double)v->elapsed);
    else cJSON_AddNullToObject(s, "elapsed");
    if (v->has_elapsed && v->elapsed_wall_ms > 0) cJSON_AddNumberToObject(s, "elapsedAt", (double)v->elapsed_wall_ms);
    else cJSON_AddNullToObject(s, "elapsedAt");
    if (v->has_duration) cJSON_AddNumberToObject(s, "duration", (double)v->duration);
    else cJSON_AddNullToObject(s, "duration");
    if (v->has_shuffle) cJSON_AddBoolToObject(s, "shuffle", v->shuffle);
    else cJSON_AddNullToObject(s, "shuffle");
    const char *rn = v->has_repeat ? repeat_name(v->repeat) : NULL;
    if (rn) cJSON_AddStringToObject(s, "repeat", rn);
    else cJSON_AddNullToObject(s, "repeat");
    if (v->cover_hash[0]) cJSON_AddStringToObject(s, "coverHash", v->cover_hash);
    else cJSON_AddNullToObject(s, "coverHash");
    if (v->controls_known) {
        cJSON *ca = cJSON_AddArrayToObject(s, "controls");
        for (int c = 0; ca && c < MC_COUNT; c++) {
            if (v->controls_mask & MC_BIT(c)) cJSON_AddItemToArray(ca, cJSON_CreateString(media_control_name(c)));
        }
    } else {
        cJSON_AddNullToObject(s, "controls");
    }
    return s;
}

static cJSON *session_json_from_hold(const np_hold_t *h) {
    cJSON *s = cJSON_CreateObject();
    if (!s) return NULL;
    cJSON_AddStringToObject(s, "device", h->device);
    cJSON_AddBoolToObject(s, "held", 1);
    const char *pn = playing_name(h->playing);
    if (pn) cJSON_AddStringToObject(s, "playing", pn);
    else cJSON_AddNullToObject(s, "playing");
    if (h->title[0]) cJSON_AddStringToObject(s, "title", h->title);
    else cJSON_AddNullToObject(s, "title");
    if (h->artist[0]) cJSON_AddStringToObject(s, "artist", h->artist);
    else cJSON_AddNullToObject(s, "artist");
    if (h->album[0]) cJSON_AddStringToObject(s, "album", h->album);
    else cJSON_AddNullToObject(s, "album");
    if (h->app[0]) cJSON_AddStringToObject(s, "app", h->app);
    else cJSON_AddNullToObject(s, "app");
    if (h->has_elapsed) cJSON_AddNumberToObject(s, "elapsed", (double)h->elapsed);
    else cJSON_AddNullToObject(s, "elapsed");
    cJSON_AddNullToObject(s, "elapsedAt");
    if (h->has_duration) cJSON_AddNumberToObject(s, "duration", (double)h->duration);
    else cJSON_AddNullToObject(s, "duration");
    if (h->has_shuffle) cJSON_AddBoolToObject(s, "shuffle", h->shuffle);
    else cJSON_AddNullToObject(s, "shuffle");
    const char *rn = h->has_repeat ? repeat_name(h->repeat) : NULL;
    if (rn) cJSON_AddStringToObject(s, "repeat", rn);
    else cJSON_AddNullToObject(s, "repeat");
    if (h->cover_hash[0]) cJSON_AddStringToObject(s, "coverHash", h->cover_hash);
    else cJSON_AddNullToObject(s, "coverHash");
    if (h->has_controls) {
        cJSON *ca = cJSON_AddArrayToObject(s, "controls");
        for (int c = 0; ca && c < MC_COUNT; c++) {
            if (h->controls & MC_BIT(c)) cJSON_AddItemToArray(ca, cJSON_CreateString(media_control_name(c)));
        }
    } else {
        cJSON_AddNullToObject(s, "controls");
    }
    return s;
}

static cJSON *json_err_obj(const char *msg) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddBoolToObject(o, "ok", 0);
    cJSON_AddStringToObject(o, "error", msg);
    return o;
}

static int find_plain_cmd(const cJSON *dev, const char *ctl_name, char *out_name, size_t out_sz) {
    const cJSON *cmds = cJSON_GetObjectItemCaseSensitive(dev, "commands");
    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, cmds) {
        const char *n = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "name"));
        if (!n || !n[0]) continue;
        if (strcasecmp(n, ctl_name) == 0 ||
            (strcmp(ctl_name, "Mute") == 0 && strcasecmp(n, "VolumeMute") == 0)) {
            snprintf(out_name, out_sz, "%s", n);
            return 1;
        }
    }
    return 0;
}

static void send_watch_datagrams(int active, const char *const *devs, int n_devs) {
    char plugins[16][64];
    int np = plugin_mgr_get_media_sources(plugins, 16);
    if (np <= 0) return;

    cJSON *msg = cJSON_CreateObject();
    if (!msg) return;
    cJSON_AddStringToObject(msg, "type", "media_watch");
    cJSON_AddBoolToObject(msg, "active", active ? 1 : 0);
    cJSON *arr = cJSON_AddArrayToObject(msg, "devices");
    for (int i = 0; arr && i < n_devs; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(devs[i]));
    }
    char *json = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    if (!json) return;
    size_t len = strlen(json);

    for (int i = 0; i < np; i++) {
        if (!plugin_mgr_is_safe_id(plugins[i])) continue;
        int s = socket(AF_UNIX, SOCK_DGRAM, 0);
        if (s < 0) continue;
        struct sockaddr_un sun;
        memset(&sun, 0, sizeof(sun));
        sun.sun_family = AF_UNIX;
        snprintf(sun.sun_path, sizeof(sun.sun_path), HARMONY_PLUGINS_RUN_DIR "/%s.sock", plugins[i]);
        (void)sendto(s, json, len, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&sun, sizeof(sun));
        close(s);
    }
    free(json);
}

int http_api_media_control_exec(const cJSON *params, cJSON **out_resp) {
    *out_resp = NULL;
    if (!cJSON_IsObject(params)) {
        *out_resp = json_err_obj("JSON object required");
        return 400;
    }
    const char *ctl_name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "control"));
    int ctl = media_control_from_name(ctl_name);
    if (ctl < 0) {
        *out_resp = json_err_obj("unknown control");
        return 400;
    }
    const cJSON *jv = cJSON_GetObjectItemCaseSensitive(params, "value");
    int has_value = 0, value = -1;
    if (jv && !cJSON_IsNull(jv)) {
        if (!cJSON_IsNumber(jv) || jv->valuedouble != (double)jv->valueint) {
            *out_resp = json_err_obj("value must be an integer");
            return 400;
        }
        has_value = 1;
        value = jv->valueint;
    }
    const char *act_str = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "action"));
    const char *dev_in = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "device"));
    char target[64] = {0};

    if (dev_in && dev_in[0]) {
        snprintf(target, sizeof(target), "%s", dev_in);
    } else {
        char aid[64], mdev[64], dids[32][64];
        const char *dptrs[32];
        int nd = 0;
        if (!read_active_activity(aid, sizeof(aid), mdev, sizeof(mdev), dids, dptrs, 32, &nd) ||
            strcmp(mdev, "none") == 0) {
            *out_resp = json_err_obj("no active media device");
            return 404;
        }
        ds_np_hold_t ov;
        pthread_mutex_lock(&g_media_lock);
        media_ensure_init_locked();
        build_hold_overlay_locked(&ov);
        pthread_mutex_unlock(&g_media_lock);
        ds_np_sel_t sel;
        if (device_state_select_now_playing(mdev, dptrs, nd, &ov, &sel)) {
            snprintf(target, sizeof(target), "%s", sel.device);
        } else if (mdev[0]) {
            snprintf(target, sizeof(target), "%s", mdev);
        } else {
            *out_resp = json_err_obj("no active media device");
            return 404;
        }
    }

    ds_media_view_t mv;
    (void)device_state_get_media_view(target, &mv);

    cfg_snap_t *dsnap = NULL;
    const cJSON *droot = config_store_devices_acquire(&dsnap);
    const cJSON *dlist = droot ? cJSON_GetObjectItemCaseSensitive(droot, "devices") : NULL;
    const cJSON *dev_obj = NULL;
    const cJSON *di = NULL;
    cJSON_ArrayForEach(di, dlist) {
        char did[64];
        id_to_buf(cJSON_GetObjectItemCaseSensitive(di, "id"), did, sizeof(did));
        if (strcmp(did, target) == 0) { dev_obj = di; break; }
    }
    if (!dev_obj) {
        config_store_release(&dsnap);
        *out_resp = json_err_obj("device not found");
        return 404;
    }

    char dev_name[64] = {0};
    const char *dn = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(dev_obj, "name"));
    if (dn) snprintf(dev_name, sizeof(dev_name), "%s", dn);

    char plugin_id[64] = {0};
    int is_plugin_src = (mv.found && mv.source == STATE_SRC_PLUGIN && mv.plugin[0]);
    if (is_plugin_src) snprintf(plugin_id, sizeof(plugin_id), "%s", mv.plugin);
    int is_media_src = is_plugin_src && plugin_mgr_is_media_source(plugin_id);
    int is_ha = ha_is_device(dev_obj);
    const cJSON *ha_cmd_obj = is_ha ? ha_find_command_by_control(dev_obj, ctl_name) : NULL;
    char plain_cmd[64] = {0};
    int has_plain = find_plain_cmd(dev_obj, ctl_name, plain_cmd, sizeof(plain_cmd));

    np_route_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.state_source_plugin = is_plugin_src;
    ctx.plugin_is_media_source = is_media_src;
    ctx.is_ha_device = is_ha;
    ctx.controls_known = mv.controls_known;
    ctx.controls_mask = mv.controls_mask;
    ctx.ha_has_control = ha_cmd_obj != NULL;
    ctx.plain_has_cmd = has_plain;
    ctx.has_duration = mv.has_duration;
    ctx.duration = mv.duration;

    np_route_result_t rr;
    np_route_control(&ctx, ctl, has_value, value, act_str, &rr);
    if (rr.http_status != 200) {
        config_store_release(&dsnap);
        *out_resp = json_err_obj(rr.error ? rr.error : "refused");
        return rr.http_status;
    }

    int rc = -1;
    if (rr.kind == NP_ROUTE_PLUGIN_CONTROL) {
        rc = hw_plugin_media_control_send(plugin_id, target, dev_name, ctl_name,
                                          action_code(rr.action), rr.value, dev_obj);
    } else if (rr.kind == NP_ROUTE_HA_CONTROL && ha_cmd_obj) {
        ha_cmd_t hcmd;
        memset(&hcmd, 0, sizeof(hcmd));
        snprintf(hcmd.device, sizeof(hcmd.device), "%s", target);
        snprintf(hcmd.device_key, sizeof(hcmd.device_key), "%s", ha_key_of(dev_obj) ? ha_key_of(dev_obj) : "");
        snprintf(hcmd.device_name, sizeof(hcmd.device_name), "%s", dev_name);
        const char *cn = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ha_cmd_obj, "name"));
        const char *ck = ha_key_of(ha_cmd_obj);
        const char *kd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ha_cmd_obj, "kind"));
        const char *cl = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ha_cmd_obj, "class"));
        snprintf(hcmd.command, sizeof(hcmd.command), "%s", cn ? cn : ctl_name);
        snprintf(hcmd.command_key, sizeof(hcmd.command_key), "%s", ck ? ck : "");
        snprintf(hcmd.kind, sizeof(hcmd.kind), "%s", kd ? kd : "button");
        ha_command_class(cl, hcmd.command, hcmd.cls, sizeof(hcmd.cls));
        if (ctl == MC_SET_VOLUME) {
            hcmd.has_value = 1;
            hcmd.num = (double)rr.value / 100.0;
        } else if (ctl == MC_SEEK_TO && mv.has_duration && mv.duration > 0) {
            hcmd.has_value = 1;
            hcmd.num = (double)rr.value / (double)mv.duration;
        } else if (ctl == MC_SHUFFLE) {
            hcmd.has_value = 1;
            int on = (rr.value == 1) ? 1 : (rr.value == 0) ? 0 : !(mv.has_shuffle && mv.shuffle);
            snprintf(hcmd.str, sizeof(hcmd.str), "%s", on ? "on" : "off");
        } else if (ctl == MC_REPEAT) {
            hcmd.has_value = 1;
            const char *rv = "one";
            if (rr.value == 0) rv = "off";
            else if (rr.value == 1) rv = "one";
            else if (rr.value == 2) rv = "all";
            else if (mv.repeat == 1) rv = "one";
            else if (mv.repeat == 2) rv = "all";
            else if (mv.repeat == 3) rv = "off";
            snprintf(hcmd.str, sizeof(hcmd.str), "%s", rv);
        }
        rc = ha_command_send(&hcmd, action_code(rr.action));
    } else if (rr.kind == NP_ROUTE_PLAIN_CMD) {
        rc = hw_device_command_send(target, plain_cmd);
    }
    config_store_release(&dsnap);

    if (rc != 0) {
        *out_resp = json_err_obj("failed to send media control");
        return 503;
    }
    cJSON *ok = cJSON_CreateObject();
    if (ok) {
        cJSON_AddBoolToObject(ok, "ok", 1);
        cJSON_AddStringToObject(ok, "device", target);
        cJSON_AddStringToObject(ok, "control", ctl_name);
    }
    *out_resp = ok;
    return 200;
}

int http_api_media_handle(int client_fd, const char *method, const char *clean_path,
                          const char *query, const char *body, const char *req) {
    (void)query;
    (void)req;

    if (strcmp(clean_path, "/api/media/now-playing") == 0 && strcmp(method, "GET") == 0) {
        char aid[64], mdev[64], dids[32][64];
        const char *dptrs[32];
        int nd = 0;
        cJSON *resp = cJSON_CreateObject();
        if (!resp) {
            send_json_error(client_fd, 500, "out of memory");
            close(client_fd);
            return 1;
        }
        cJSON_AddBoolToObject(resp, "ok", 1);
        if (read_active_activity(aid, sizeof(aid), mdev, sizeof(mdev), dids, dptrs, 32, &nd) &&
            strcmp(mdev, "none") != 0) {
            ds_np_hold_t ov;
            np_hold_t hold_copy;
            pthread_mutex_lock(&g_media_lock);
            media_ensure_init_locked();
            build_hold_overlay_locked(&ov);
            hold_copy = g_hold;
            pthread_mutex_unlock(&g_media_lock);

            ds_np_sel_t sel;
            if (device_state_select_now_playing(mdev, dptrs, nd, &ov, &sel)) {
                cJSON *sess = NULL;
                if (sel.from_hold && hold_copy.active && strcmp(hold_copy.device, sel.device) == 0) {
                    sess = session_json_from_hold(&hold_copy);
                } else {
                    ds_media_view_t mv;
                    if (device_state_get_media_view(sel.device, &mv)) {
                        sess = session_json_from_view(sel.device, &mv);
                    }
                }
                if (sess) cJSON_AddItemToObject(resp, "session", sess);
                else cJSON_AddNullToObject(resp, "session");
            } else {
                cJSON_AddNullToObject(resp, "session");
            }
        } else {
            cJSON_AddNullToObject(resp, "session");
        }
        send_cjson_resp(client_fd, 200, resp);
        cJSON_Delete(resp);
        close(client_fd);
        return 1;
    }

    if (strcmp(clean_path, "/api/media/control") == 0 && strcmp(method, "POST") == 0) {
        cJSON *params = (body && body[0]) ? cJSON_Parse(body) : NULL;
        cJSON *resp = NULL;
        int code = http_api_media_control_exec(params, &resp);
        cJSON_Delete(params);
        if (resp) send_cjson_resp(client_fd, code, resp);
        else send_json_error(client_fd, code, "error");
        cJSON_Delete(resp);
        close(client_fd);
        return 1;
    }

    if (strcmp(clean_path, "/api/rf/media-watch") == 0 && strcmp(method, "POST") == 0) {
        char cip[64] = {0};
        get_client_ip(client_fd, cip, sizeof(cip));
        if (strcmp(cip, "127.0.0.1") != 0 && strcmp(cip, "::1") != 0 && strcmp(cip, "::ffff:127.0.0.1") != 0) {
            send_json_error(client_fd, 403, "loopback only");
            close(client_fd);
            return 1;
        }
        cJSON *obj = (body && body[0]) ? cJSON_Parse(body) : NULL;
        const cJSON *js = obj ? cJSON_GetObjectItemCaseSensitive(obj, "slots") : NULL;
        if (!cJSON_IsArray(js)) {
            cJSON_Delete(obj);
            send_json_error(client_fd, 400, "slots array required");
            close(client_fd);
            return 1;
        }
        int slots[NP_MAX_SLOTS];
        int n = 0;
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, js) {
            if (n < NP_MAX_SLOTS && cJSON_IsNumber(it)) slots[n++] = it->valueint;
        }
        cJSON_Delete(obj);
        pthread_mutex_lock(&g_media_lock);
        media_ensure_init_locked();
        np_watch_set_slots(&g_watch, slots, n);
        pthread_mutex_unlock(&g_media_lock);
        cJSON *resp = cJSON_CreateObject();
        if (resp) cJSON_AddBoolToObject(resp, "ok", 1);
        send_cjson_resp(client_fd, 200, resp);
        cJSON_Delete(resp);
        close(client_fd);
        return 1;
    }

    return 0;
}

void http_api_media_ws_watch(int fd, int active, const char *device) {
    long long now = media_mono_ms();
    pthread_mutex_lock(&g_media_lock);
    media_ensure_init_locked();
    np_watch_ws_set(&g_watch, fd, active, device, now);
    pthread_mutex_unlock(&g_media_lock);
}

void http_api_media_ws_close(int fd) {
    pthread_mutex_lock(&g_media_lock);
    if (g_media_inited) np_watch_ws_close(&g_watch, fd);
    pthread_mutex_unlock(&g_media_lock);
}

void http_api_media_on_key_press(void) {
    long long now = media_mono_ms();
    pthread_mutex_lock(&g_media_lock);
    media_ensure_init_locked();
    np_watch_key_press(&g_watch, now);
    pthread_mutex_unlock(&g_media_lock);
}

void http_api_media_on_activity_change(int running, int disabled) {
    pthread_mutex_lock(&g_media_lock);
    media_ensure_init_locked();
    np_watch_set_activity(&g_watch, running, disabled);
    np_hold_clear(&g_hold);
    np_wait_key_cancel(&g_wait_key);
    pthread_mutex_unlock(&g_media_lock);
}

static int button_to_control(const char *btn) {
    if (!btn) return -1;
    if (strcmp(btn, "Play") == 0) return MC_PLAY;
    if (strcmp(btn, "Pause") == 0) return MC_PAUSE;
    if (strcmp(btn, "Stop") == 0) return MC_STOP;
    if (strcmp(btn, "SkipForward") == 0) return MC_NEXT;
    if (strcmp(btn, "SkipBackward") == 0) return MC_PREVIOUS;
    if (strcmp(btn, "VolumeUp") == 0) return MC_VOLUME_UP;
    if (strcmp(btn, "VolumeDown") == 0) return MC_VOLUME_DOWN;
    if (strcmp(btn, "Mute") == 0) return MC_MUTE;
    return -1;
}

int http_api_media_try_unbound_key(const char *button, const char *action_str,
                                   char *out_device, size_t dev_sz,
                                   const char **out_control) {
    int ctl = button_to_control(button);
    if (ctl < 0) return 0;
    char aid[64], mdev[64], dids[32][64];
    const char *dptrs[32];
    int nd = 0;
    if (!read_active_activity(aid, sizeof(aid), mdev, sizeof(mdev), dids, dptrs, 32, &nd) ||
        strcmp(mdev, "none") == 0) {
        return 0;
    }
    ds_np_hold_t ov;
    long long now = media_mono_ms();
    pthread_mutex_lock(&g_media_lock);
    media_ensure_init_locked();
    build_hold_overlay_locked(&ov);
    pthread_mutex_unlock(&g_media_lock);

    ds_np_sel_t sel;
    if (!device_state_select_now_playing(mdev, dptrs, nd, &ov, &sel)) return 0;

    ds_media_view_t mv;
    if (!device_state_get_media_view(sel.device, &mv)) return 0;
    if (sel.from_hold && !mv.controls_known) {
        /* Held session awaiting fresh report: queue non-blockingly for up to 3 s (Section 5). */
        pthread_mutex_lock(&g_media_lock);
        np_wait_key_set(&g_wait_key, ctl, sel.device, now);
        pthread_mutex_unlock(&g_media_lock);
        return 0;
    }
    if (!mv.controls_known || !(mv.controls_mask & MC_BIT(ctl))) return 0;

    const char *cname = media_control_name(ctl);
    cJSON *p = cJSON_CreateObject();
    if (!p) return 0;
    cJSON_AddStringToObject(p, "device", sel.device);
    cJSON_AddStringToObject(p, "control", cname);
    if (action_str && action_str[0]) cJSON_AddStringToObject(p, "action", action_str);
    cJSON *resp = NULL;
    int code = http_api_media_control_exec(p, &resp);
    cJSON_Delete(p);
    cJSON_Delete(resp);
    if (code == 200) {
        if (out_device && dev_sz) snprintf(out_device, dev_sz, "%s", sel.device);
        if (out_control) *out_control = cname;
        return 1;
    }
    return 0;
}

void http_api_media_tick(void) {
    char aid[64], mdev[64], dids[32][64];
    const char *dptrs[32];
    int nd = 0;
    int running = read_active_activity(aid, sizeof(aid), mdev, sizeof(mdev), dids, dptrs, 32, &nd);
    int disabled = running && strcmp(mdev, "none") == 0;
    long long now = media_mono_ms();

    int send_watch = 0, watch_active = 0;
    int fire_ctl = -1;
    char fire_dev[64] = {0};

    pthread_mutex_lock(&g_media_lock);
    media_ensure_init_locked();
    if (strcmp(aid, g_last_activity) != 0) {
        snprintf(g_last_activity, sizeof(g_last_activity), "%s", aid);
        np_watch_set_activity(&g_watch, running, disabled);
        np_hold_clear(&g_hold);
        np_wait_key_cancel(&g_wait_key);
    }
    int prev_active = g_watch.active;
    send_watch = np_watch_tick(&g_watch, now, &watch_active);
    if (watch_active != prev_active) {
        np_hold_on_watch_change(&g_hold, watch_active, now);
    }
    (void)np_hold_tick(&g_hold, now);
    pthread_mutex_unlock(&g_media_lock);

    /* Update held session state from the active media_source plugin (Section 5). */
    if (running && !disabled) {
        ds_np_hold_t ov;
        pthread_mutex_lock(&g_media_lock);
        build_hold_overlay_locked(&ov);
        pthread_mutex_unlock(&g_media_lock);
        ds_np_sel_t sel;
        if (device_state_select_now_playing(mdev, dptrs, nd, &ov, &sel)) {
            ds_media_view_t mv;
            if (device_state_get_media_view(sel.device, &mv) &&
                mv.source == STATE_SRC_PLUGIN && mv.plugin[0] &&
                plugin_mgr_is_media_source(mv.plugin)) {
                pthread_mutex_lock(&g_media_lock);
                if (mv.playing == 1 || mv.playing == 2) {
                    np_hold_save(&g_hold, sel.device, mv.playing,
                                 mv.title, mv.artist, mv.album, mv.app,
                                 mv.has_elapsed, mv.elapsed, mv.elapsed_mono_ms,
                                 mv.has_duration, mv.duration,
                                 mv.has_shuffle, mv.shuffle,
                                 mv.has_repeat, mv.repeat,
                                 mv.controls_known, mv.controls_mask,
                                 mv.cover_hash);
                } else {
                    (void)np_hold_on_report(&g_hold, sel.device, mv.available, mv.playing,
                                            watch_active, now);
                }
                pthread_mutex_unlock(&g_media_lock);
            }
        } else {
            pthread_mutex_lock(&g_media_lock);
            if (g_hold.active) {
                char hdev[64];
                snprintf(hdev, sizeof(hdev), "%s", g_hold.device);
                pthread_mutex_unlock(&g_media_lock);
                ds_media_view_t mv;
                int ok = device_state_get_media_view(hdev, &mv);
                pthread_mutex_lock(&g_media_lock);
                (void)np_hold_on_report(&g_hold, hdev, ok ? mv.available : 0,
                                        ok ? mv.playing : 0, watch_active, now);
            }
            pthread_mutex_unlock(&g_media_lock);
        }
    }

    pthread_mutex_lock(&g_media_lock);
    if (g_wait_key.pending) {
        char wdev[64];
        snprintf(wdev, sizeof(wdev), "%s", g_wait_key.device);
        pthread_mutex_unlock(&g_media_lock);

        ds_media_view_t mv;
        int got = device_state_get_media_view(wdev, &mv) && mv.playing != 0;

        pthread_mutex_lock(&g_media_lock);
        int out_c = -1;
        np_key_status_t st = np_wait_key_check(&g_wait_key, got, mv.controls_known, mv.controls_mask, now, &out_c);
        if (st == NP_KEY_SEND && out_c >= 0) {
            fire_ctl = out_c;
            snprintf(fire_dev, sizeof(fire_dev), "%s", wdev);
        }
    }
    pthread_mutex_unlock(&g_media_lock);

    if (send_watch) {
        char ws_devs[NP_MAX_WS_WATCHERS][64];
        int nws = 0;
        pthread_mutex_lock(&g_media_lock);
        for (int i = 0; i < NP_MAX_WS_WATCHERS && nws < NP_MAX_WS_WATCHERS; i++) {
            if (g_watch.ws[i].fd >= 0 && g_watch.ws[i].device[0]) {
                snprintf(ws_devs[nws++], 64, "%s", g_watch.ws[i].device);
            }
        }
        pthread_mutex_unlock(&g_media_lock);

        const char *watch_devs[32 + NP_MAX_WS_WATCHERS];
        int nw = 0;
        if (running && !disabled) {
            if (mdev[0]) {
                watch_devs[nw++] = mdev;
            } else {
                for (int i = 0; i < nd && nw < 32; i++) watch_devs[nw++] = dptrs[i];
            }
        }
        for (int i = 0; i < nws && nw < 32 + NP_MAX_WS_WATCHERS; i++) {
            int dup = 0;
            for (int j = 0; j < nw; j++) {
                if (strcmp(watch_devs[j], ws_devs[i]) == 0) { dup = 1; break; }
            }
            if (!dup) watch_devs[nw++] = ws_devs[i];
        }
        send_watch_datagrams(watch_active, watch_devs, nw);
    }

    if (fire_ctl >= 0 && fire_dev[0]) {
        cJSON *p = cJSON_CreateObject();
        if (p) {
            cJSON_AddStringToObject(p, "device", fire_dev);
            cJSON_AddStringToObject(p, "control", media_control_name(fire_ctl));
            cJSON *resp = NULL;
            (void)http_api_media_control_exec(p, &resp);
            cJSON_Delete(resp);
            cJSON_Delete(p);
        }
    }
}

#endif /* HARMONY_NOW_PLAYING_V2 */
