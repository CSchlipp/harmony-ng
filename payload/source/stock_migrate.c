#include "stock_migrate.h"
#include "config_sanitize.h"
#include "timezone_db.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Logitech transport bitmask values */
#define TRANSPORT_IR         1
#define TRANSPORT_RF_DONGLE  2
#define TRANSPORT_BT_CLASSIC 8
#define TRANSPORT_BT         32
#define TRANSPORT_IP         64

#define DEFAULT_INPUT_STEP_DELAY_MS 300
#define DEVICE_INPUTS_MAX           32
#define DEVICE_INPUT_NAME_MAX       63
#define RF_DEVICE_ID_MAX            4
#define STOCK_NUMPAD_GROUP          2
#define SCREEN_BUTTONS_PER_REMOTE   240
#define MAX_WARNINGS                64
#define STOCK_GESTURE_REMOVED       4

/* --- Small helpers --- */

static void set_err(char *err, size_t err_sz, const char *fmt, ...) {
    if (!err || err_sz == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_sz, fmt, ap);
    va_end(ap);
}

static void add_warning(cJSON *warnings, const char *fmt, ...) {
    if (!warnings || cJSON_GetArraySize(warnings) >= MAX_WARNINGS) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    cJSON_AddItemToArray(warnings, cJSON_CreateString(buf));
}

static const char *jstr(const cJSON *obj, const char *key) {
    if (!obj) return "";
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (v && cJSON_IsString(v) && v->valuestring) ? v->valuestring : "";
}

static const char *jstr2(const cJSON *obj, const char *k1, const char *k2) {
    const char *s = jstr(obj, k1);
    return s[0] ? s : jstr(obj, k2);
}

static int jint(const cJSON *v, int def, int keep_zero) {
    if (!v || cJSON_IsNull(v) || cJSON_IsBool(v)) return def;
    if (cJSON_IsNumber(v)) {
        int n = v->valueint;
        if (!keep_zero && n == 0) return def;
        return n;
    }
    if (cJSON_IsString(v) && v->valuestring) {
        const char *p = v->valuestring;
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) return def;
        char *end = NULL;
        long n = strtol(p, &end, 10);
        if (end == p) {
            double d = strtod(p, &end);
            if (end == p) return def;
            n = (long)d;
        }
        if (!keep_zero && n == 0) return def;
        if (n > INT_MAX) return INT_MAX;
        if (n < INT_MIN) return INT_MIN;
        return (int)n;
    }
    return def;
}

static int jint_key(const cJSON *obj, const char *key, int def, int keep_zero) {
    return obj ? jint(cJSON_GetObjectItemCaseSensitive(obj, key), def, keep_zero) : def;
}

static void jid_str(const cJSON *obj, const char *k1, const char *k2, char *out, size_t out_sz) {
    out[0] = '\0';
    if (!obj || out_sz == 0) return;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, k1);
    if (!v || cJSON_IsNull(v) || (cJSON_IsString(v) && (!v->valuestring || !v->valuestring[0])))
        v = cJSON_GetObjectItemCaseSensitive(obj, k2);
    if (!v || cJSON_IsNull(v)) return;
    if (cJSON_IsString(v) && v->valuestring) {
        const char *p = v->valuestring;
        while (*p && isspace((unsigned char)*p)) p++;
        size_t len = strlen(p);
        while (len > 0 && isspace((unsigned char)p[len - 1])) len--;
        if (len >= out_sz) len = out_sz - 1;
        memcpy(out, p, len);
        out[len] = '\0';
    } else if (cJSON_IsNumber(v)) {
        snprintf(out, out_sz, "%d", v->valueint);
    }
}

static int str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (; *hay; hay++) {
        if (strncasecmp(hay, needle, nlen) == 0) return 1;
    }
    return 0;
}

static void trim_copy(const char *in, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    if (!in) return;
    while (*in && isspace((unsigned char)*in)) in++;
    size_t len = strlen(in);
    while (len > 0 && isspace((unsigned char)in[len - 1])) len--;
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, in, len);
    out[len] = '\0';
}

static void fold_str(const char *in, char *out, size_t out_sz) {
    size_t j = 0;
    if (!in || out_sz == 0) return;
    for (size_t i = 0; in[i] && j + 1 < out_sz; i++) {
        unsigned char c = (unsigned char)in[i];
        if (isalnum(c)) out[j++] = (char)tolower(c);
    }
    out[j] = '\0';
}

/* --- ID remap table --- */

typedef struct {
    char old_id[48];
    char new_id[32];
} id_pair_t;

typedef struct {
    id_pair_t *items;
    size_t count;
    size_t cap;
} id_map_t;

static void id_map_free(id_map_t *m) {
    free(m->items);
    m->items = NULL;
    m->count = m->cap = 0;
}

static int id_map_put(id_map_t *m, const char *old_id, const char *new_id) {
    for (size_t i = 0; i < m->count; i++) {
        if (strcmp(m->items[i].old_id, old_id) == 0) {
            snprintf(m->items[i].new_id, sizeof(m->items[i].new_id), "%s", new_id);
            return 0;
        }
    }
    if (m->count == m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 16;
        id_pair_t *nitems = realloc(m->items, ncap * sizeof(*nitems));
        if (!nitems) return -1;
        m->items = nitems;
        m->cap = ncap;
    }
    snprintf(m->items[m->count].old_id, sizeof(m->items[m->count].old_id), "%s", old_id);
    snprintf(m->items[m->count].new_id, sizeof(m->items[m->count].new_id), "%s", new_id);
    m->count++;
    return 0;
}

static const char *id_map_get(const id_map_t *m, const char *old_id) {
    if (!m || !old_id) return NULL;
    for (size_t i = 0; i < m->count; i++) {
        if (strcmp(m->items[i].old_id, old_id) == 0) return m->items[i].new_id;
    }
    return NULL;
}

static long max_numeric_id(const cJSON *root, const char *arr_key) {
    long max_id = 0;
    if (!root || !cJSON_IsObject(root)) return 0;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, arr_key);
    if (!arr || !cJSON_IsArray(arr)) return 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        if (!cJSON_IsObject(item)) continue;
        const char *id = jstr(item, "id");
        if (!id[0]) continue;
        char *end = NULL;
        long n = strtol(id, &end, 10);
        if (end != id && *end == '\0' && n > max_id) max_id = n;
    }
    return max_id;
}

static const cJSON *find_item_by_name_ci(const cJSON *arr, const char *name) {
    if (!arr || !cJSON_IsArray(arr) || !name || !name[0]) return NULL;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        if (!cJSON_IsObject(item)) continue;
        const char *n = jstr(item, "name");
        if (n[0] && strcasecmp(n, name) == 0) return item;
    }
    return NULL;
}

static int id_used_in_array(const cJSON *arr, const char *id) {
    if (!arr || !cJSON_IsArray(arr) || !id || !id[0]) return 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        if (cJSON_IsObject(item) && strcmp(jstr(item, "id"), id) == 0) return 1;
    }
    return 0;
}

/* --- HID code conversion --- */

static const char *hid_key_name(unsigned usage) {
    static char single[2];
    if (usage >= 0x04 && usage <= 0x1D) {
        single[0] = (char)('a' + (usage - 0x04));
        single[1] = '\0';
        return single;
    }
    if (usage >= 0x1E && usage <= 0x26) {
        single[0] = (char)('1' + (usage - 0x1E));
        single[1] = '\0';
        return single;
    }
    switch (usage) {
        case 0x27: return "0";
        case 0x28: return "enter";
        case 0x29: return "escape";
        case 0x2A: return "backspace";
        case 0x2B: return "tab";
        case 0x2C: return "space";
        case 0x2D: return "minus";
        case 0x2E: return "equal";
        case 0x2F: return "leftbracket";
        case 0x30: return "rightbracket";
        case 0x31: return "backslash";
        case 0x33: return "semicolon";
        case 0x34: return "apostrophe";
        case 0x35: return "grave";
        case 0x36: return "comma";
        case 0x37: return "period";
        case 0x38: return "slash";
        case 0x39: return "capslock";
        case 0x3A: return "f1";  case 0x3B: return "f2";  case 0x3C: return "f3";  case 0x3D: return "f4";
        case 0x3E: return "f5";  case 0x3F: return "f6";  case 0x40: return "f7";  case 0x41: return "f8";
        case 0x42: return "f9";  case 0x43: return "f10"; case 0x44: return "f11"; case 0x45: return "f12";
        case 0x49: return "insert";
        case 0x4A: return "keyboardhome";
        case 0x4B: return "pageup";
        case 0x4C: return "delete";
        case 0x4D: return "end";
        case 0x4E: return "pagedown";
        case 0x4F: return "right";
        case 0x50: return "left";
        case 0x51: return "down";
        case 0x52: return "up";
        case 0x58: return "enter";
        default: return NULL;
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex_bytes(const char *s, size_t n, unsigned long *out) {
    unsigned long v = 0;
    for (size_t i = 0; i < n; i++) {
        int h = hex_val(s[i]);
        if (h < 0) return -1;
        v = (v << 4) | (unsigned long)h;
    }
    *out = v;
    return 0;
}

static void convert_hid_code(const char *code, char *out, size_t out_sz, char *lost, size_t lost_sz) {
    if (lost && lost_sz) lost[0] = '\0';
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    if (!code) return;

    const char *p = code;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) return;

    if (strncmp(p, "HID:", 4) == 0) {
        snprintf(out, out_sz, "%s", p);
        return;
    }

    /* Check "0xPP, 0xUUUU" */
    const char *ox = strstr(p, "0x");
    if (ox && strlen(ox) >= 10) {
        unsigned long pg = 0, us = 0;
        if (parse_hex_bytes(ox + 2, 2, &pg) == 0) {
            const char *cm = strchr(ox + 4, ',');
            if (cm) {
                cm++;
                while (*cm && isspace((unsigned char)*cm)) cm++;
                if (cm[0] == '0' && (cm[1] == 'x' || cm[1] == 'X') &&
                    parse_hex_bytes(cm + 2, 4, &us) == 0) {
                    snprintf(out, out_sz, "HID:%02lX:%04lX", pg, us);
                    return;
                }
            }
        }
    }

    if (strncasecmp(p, "G:HID", 5) != 0) {
        snprintf(out, out_sz, "%s", p);
        return;
    }

    int has_key = 0;
    unsigned kpage = 0, kusage = 0;
    unsigned mods = 0, guessed = 0;
    int unread = 0;

    const char *s = p;
    while ((s = strchr(s, '(')) != NULL) {
        s++;
        const char *e = strchr(s, ')');
        if (!e) break;
        char digits[128];
        size_t dlen = 0;
        int bad = 0;
        for (const char *q = s; q < e; q++) {
            if (isspace((unsigned char)*q) || *q == ',') continue;
            if (hex_val(*q) < 0) { bad = 1; break; }
            if (dlen + 1 < sizeof(digits)) digits[dlen++] = *q;
            else { bad = 1; break; }
        }
        digits[dlen] = '\0';
        s = e + 1;
        if (dlen == 0) continue;
        if (bad) { unread = 1; continue; }
        if (dlen <= 2) {
            unsigned long mv = 0;
            parse_hex_bytes(digits, dlen, &mv);
            mods |= (unsigned)mv;
            guessed |= (unsigned)mv;
            continue;
        }
        size_t step = (dlen % 8 == 0) ? 8 : ((dlen % 6 == 0) ? 6 : 0);
        if (!step) { unread = 1; continue; }
        for (size_t i = 0; i < dlen; i += step) {
            unsigned long pg = 0, mv = 0, us = 0;
            parse_hex_bytes(digits + i, 2, &pg);
            if (step == 8) {
                parse_hex_bytes(digits + i + 2, 2, &mv);
                parse_hex_bytes(digits + i + 4, 4, &us);
                mods |= (unsigned)mv;
            } else {
                parse_hex_bytes(digits + i + 2, 4, &us);
            }
            if (us == 0) continue;
            if (pg == 0x07 && us >= 0xE0 && us <= 0xE7) {
                mods |= 1U << (us - 0xE0);
            } else if (!has_key) {
                has_key = 1;
                kpage = (unsigned)pg;
                kusage = (unsigned)us;
            } else {
                unread = 1;
            }
        }
    }

    if (!has_key) {
        if (mods && !(mods & (mods - 1)) && !unread) {
            unsigned bit = 0;
            unsigned tmp = mods;
            while (tmp > 1) { tmp >>= 1; bit++; }
            snprintf(out, out_sz, "HID:07:%04X", 0xE0U + bit);
            return;
        }
        snprintf(out, out_sz, "%s", p);
        if (mods && lost && lost_sz) snprintf(lost, lost_sz, "its modifier (no key found)");
        return;
    }

    if (!mods) {
        snprintf(out, out_sz, "HID:%02X:%04X", kpage, kusage);
        if (unread && lost && lost_sz) snprintf(lost, lost_sz, "part of the code could not be read");
        return;
    }

    static const struct { const char *name; unsigned mask; } mod_tbl[] = {
        { "ctrl",  0x11 },
        { "shift", 0x22 },
        { "alt",   0x44 },
        { "win",   0x88 },
    };
    char pref[64];
    pref[0] = '\0';
    size_t plen = 0;
    for (size_t i = 0; i < 4; i++) {
        if (mods & mod_tbl[i].mask) {
            int w = snprintf(pref + plen, sizeof(pref) - plen, "%s+", mod_tbl[i].name);
            if (w > 0 && plen + (size_t)w < sizeof(pref)) plen += (size_t)w;
        }
    }
    const char *kname = (kpage == 0x07) ? hid_key_name(kusage) : NULL;
    if (!kname) {
        snprintf(out, out_sz, "HID:%02X:%04X", kpage, kusage);
        if (lost && lost_sz) snprintf(lost, lost_sz, "its modifier %s (no key name)", pref);
        return;
    }
    snprintf(out, out_sz, "%s%s", pref, kname);
    if (unread && lost && lost_sz) snprintf(lost, lost_sz, "part of the code could not be read");
    else if (guessed && lost && lost_sz) snprintf(lost, lost_sz, "modifier from short bracket, check it");
}

/* --- Transport helpers --- */

static const char *stock_ip_plugin(const char *mfg, const char *mdl) {
    if (str_contains_ci(mfg, "roku") || str_contains_ci(mdl, "roku")) return "roku-ecp";
    return NULL;
}

static const char *stock_cmd_transport(int bits, const char *plugin_id) {
    if (bits & TRANSPORT_IR) return "ir";
    if (bits & TRANSPORT_BT) return "bt";
    if ((bits & TRANSPORT_IP) && plugin_id) return "plugin";
    return NULL;
}

/* --- Stock feature/action helpers --- */

static const cJSON *stock_feature(const cJSON *item, const char *ftype) {
    const cJSON *feats = cJSON_GetObjectItemCaseSensitive(item, "DeviceFeatures");
    if (!feats || !cJSON_IsArray(feats))
        feats = cJSON_GetObjectItemCaseSensitive(item, "Features");
    if (!feats || !cJSON_IsArray(feats)) return NULL;
    const cJSON *f = NULL;
    cJSON_ArrayForEach(f, feats) {
        if (!cJSON_IsObject(f)) continue;
        if (strcmp(jstr(f, "__type"), ftype) == 0) return f;
    }
    return NULL;
}

static cJSON *stock_action_steps(const cJSON *actions, int input_delays) {
    cJSON *out = cJSON_CreateArray();
    if (!actions || !cJSON_IsArray(actions)) return out;
    const cJSON *a = NULL;
    int order = 0;
    cJSON_ArrayForEach(a, actions) {
        if (!cJSON_IsObject(a)) continue;
        const char *atype = jstr(a, "__type");
        if (strcmp(atype, "DelayAction") == 0 || strcmp(atype, "DelayActivityAction") == 0) {
            int ms = jint_key(a, "Delay", 0, 1);
            if (ms <= 0) ms = jint_key(a, "Duration", 0, 1);
            if (ms > 0) {
                cJSON *st = cJSON_CreateObject();
                cJSON_AddStringToObject(st, "type", "Delay");
                cJSON_AddNumberToObject(st, "delay", ms > STEP_DELAY_MAX_MS ? STEP_DELAY_MAX_MS : ms);
                cJSON_AddNumberToObject(st, "order", order++);
                cJSON_AddItemToArray(out, st);
            }
            continue;
        }
        const char *cmd = jstr(a, "IRCommandName");
        if (!cmd[0]) cmd = jstr2(a, "CommandName", "Command");
        if (!cmd[0]) continue;
        int pre_delay = input_delays ? jint_key(a, "Delay", 0, 1) : 0;
        if (pre_delay > 0) {
            cJSON *d = cJSON_CreateObject();
            cJSON_AddStringToObject(d, "type", "Delay");
            cJSON_AddNumberToObject(d, "delay", pre_delay > STEP_DELAY_MAX_MS ? STEP_DELAY_MAX_MS : pre_delay);
            cJSON_AddNumberToObject(d, "order", order++);
            cJSON_AddItemToArray(out, d);
        }
        cJSON *st = cJSON_CreateObject();
        cJSON_AddStringToObject(st, "type", "Command");
        cJSON_AddStringToObject(st, "command", cmd);
        cJSON_AddNumberToObject(st, "delay", 0);
        cJSON_AddNumberToObject(st, "order", order++);
        cJSON_AddItemToArray(out, st);
    }
    return out;
}

static int is_input_nav_cmd(const char *name) {
    static const char *const nav[] = {
        "directionup", "directiondown", "directionleft", "directionright",
        "select", "ok", "enter", "back", "return", "exit", "menu", NULL
    };
    for (int i = 0; nav[i]; i++) {
        if (strcasecmp(name, nav[i]) == 0) return 1;
    }
    return 0;
}

static int is_input_menu_key(const char *name) {
    static const char *const mk[] = {
        "inputselect", "inputnext", "inputprev", "inputprevious",
        "inputtoggle", "inputcycle", "inputmenu", NULL
    };
    for (int i = 0; mk[i]; i++) {
        if (strcasecmp(name, mk[i]) == 0) return 1;
    }
    return 0;
}

static const char *find_cmd_name_ci(const cJSON *cmds, const char *name) {
    if (!cmds || !cJSON_IsArray(cmds) || !name || !name[0]) return NULL;
    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, cmds) {
        const char *cn = jstr(c, "Name");
        if (!cn[0]) cn = jstr(c, "name");
        if (cn[0] && strcasecmp(cn, name) == 0) return cn;
    }
    return NULL;
}

static int next_cmd_id(const cJSON *cmds) {
    int max_id = 0;
    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, cmds) {
        int id = jint_key(c, "id", 0, 1);
        if (id > max_id) max_id = id;
    }
    return max_id + 1;
}

static cJSON *stock_device_inputs(const cJSON *item, cJSON *clean_cmds, const char *dev_name,
                                  cJSON *warnings) {
    const cJSON *feat = stock_feature(item, "InputFeature");
    if (!feat) return NULL;
    const cJSON *inputs = cJSON_GetObjectItemCaseSensitive(feat, "Inputs");
    if (!inputs || !cJSON_IsArray(inputs)) return NULL;

    cJSON *out = cJSON_CreateArray();
    int delay_ms = jint_key(feat, "InputDelay", DEFAULT_INPUT_STEP_DELAY_MS, 0);
    if (delay_ms > STEP_DELAY_MAX_MS) delay_ms = STEP_DELAY_MAX_MS;

    const cJSON *inp = NULL;
    cJSON_ArrayForEach(inp, inputs) {
        if (cJSON_GetArraySize(out) >= DEVICE_INPUTS_MAX) break;
        if (!cJSON_IsObject(inp)) continue;
        char iname[DEVICE_INPUT_NAME_MAX + 1];
        trim_copy(jstr2(inp, "InputName", "Name"), iname, sizeof(iname));
        if (!iname[0]) continue;
        /* Reject duplicate input names (case-insensitive) */
        int dup = 0;
        const cJSON *ex = NULL;
        cJSON_ArrayForEach(ex, out) {
            if (strcasecmp(jstr(ex, "name"), iname) == 0) { dup = 1; break; }
        }
        if (dup) continue;

        const cJSON *actions = cJSON_GetObjectItemCaseSensitive(inp, "Actions");
        if (!actions || !cJSON_IsArray(actions)) {
            /* Single discrete command name fallback */
            const char *cmd = jstr(inp, "CommandName");
            if (cmd[0]) {
                const char *stored = find_cmd_name_ci(clean_cmds, cmd);
                if (stored) {
                    cJSON *e = cJSON_CreateObject();
                    cJSON_AddStringToObject(e, "name", iname);
                    cJSON_AddStringToObject(e, "command", stored);
                    cJSON_AddItemToArray(out, e);
                }
            }
            continue;
        }

        cJSON *steps = stock_action_steps(actions, 1);
        /* Strip leading "Exit" menu-closer commands (e.g. Samsung Exit, Exit, InputTv) */
        int lead_start = 0;
        while (lead_start < cJSON_GetArraySize(steps)) {
            const cJSON *ls = cJSON_GetArrayItem(steps, lead_start);
            if (strcmp(jstr(ls, "type"), "Command") == 0 &&
                strcasecmp(jstr(ls, "command"), "exit") == 0) {
                lead_start++;
            } else if (strcmp(jstr(ls, "type"), "Delay") == 0 && lead_start > 0) {
                lead_start++;
            } else {
                break;
            }
        }
        for (int k = 0; k < lead_start; k++) cJSON_DeleteItemFromArray(steps, 0);

        int cmd_count = 0;
        int unique_cmd_count = 0;
        const char *prev_cmd = NULL;
        int first_cmd_idx = -1;
        int last_cmd_idx = -1;
        int walk = 0;
        int idx = 0;
        const cJSON *st = NULL;
        cJSON_ArrayForEach(st, steps) {
            if (strcmp(jstr(st, "type"), "Command") == 0) {
                const char *cn = jstr(st, "command");
                if (first_cmd_idx < 0) first_cmd_idx = idx;
                last_cmd_idx = idx;
                if (is_input_menu_key(cn)) walk = 1;
                if (cmd_count == 0 && is_input_nav_cmd(cn)) walk = 1;
                if (!prev_cmd || strcasecmp(prev_cmd, cn) != 0) unique_cmd_count++;
                prev_cmd = cn;
                cmd_count++;
            }
            idx++;
        }

        if ((cmd_count == 1 || (unique_cmd_count == 1 && !walk)) && last_cmd_idx >= 0) {
            const cJSON *lst = cJSON_GetArrayItem(steps, last_cmd_idx);
            const char *cn = jstr(lst, "command");
            const char *stored = find_cmd_name_ci(clean_cmds, cn);
            if (stored && !is_input_nav_cmd(stored)) {
                cJSON *e = cJSON_CreateObject();
                cJSON_AddStringToObject(e, "name", iname);
                cJSON_AddStringToObject(e, "command", stored);
                cJSON_AddItemToArray(out, e);
            }
        } else if (cmd_count > 1 && !walk && cmd_count <= MACRO_STEPS_MAX) {
            /* Fixed sequence -> create a device macro command */
            cJSON *msteps = cJSON_CreateArray();
            int all_ok = 1;
            int step_i = 0;
            cJSON_ArrayForEach(st, steps) {
                if (cJSON_GetArraySize(msteps) >= MACRO_STEPS_MAX) break;
                if (strcmp(jstr(st, "type"), "Delay") == 0) {
                    cJSON *ms = cJSON_CreateObject();
                    cJSON_AddStringToObject(ms, "type", "Delay");
                    cJSON_AddNumberToObject(ms, "delay", jint_key(st, "delay", 0, 1));
                    cJSON_AddItemToArray(msteps, ms);
                } else {
                    const char *stored = find_cmd_name_ci(clean_cmds, jstr(st, "command"));
                    if (!stored) { all_ok = 0; break; }
                    if (step_i > 0 && delay_ms > 0) {
                        const cJSON *prev = cJSON_GetArrayItem(msteps, cJSON_GetArraySize(msteps) - 1);
                        if (!prev || strcmp(jstr(prev, "type"), "Delay") != 0) {
                            if (cJSON_GetArraySize(msteps) + 1 < MACRO_STEPS_MAX) {
                                cJSON *ds = cJSON_CreateObject();
                                cJSON_AddStringToObject(ds, "type", "Delay");
                                cJSON_AddNumberToObject(ds, "delay", delay_ms);
                                cJSON_AddItemToArray(msteps, ds);
                            }
                        }
                    }
                    cJSON *ms = cJSON_CreateObject();
                    cJSON_AddStringToObject(ms, "type", "Command");
                    cJSON_AddStringToObject(ms, "command", stored);
                    cJSON_AddItemToArray(msteps, ms);
                    step_i++;
                }
            }
            if (all_ok && cJSON_GetArraySize(msteps) > 0) {
                char mname[128];
                snprintf(mname, sizeof(mname), "Input %s", iname);
                if (find_cmd_name_ci(clean_cmds, mname)) {
                    for (int n = 2; n < 20; n++) {
                        snprintf(mname, sizeof(mname), "Input %s %d", iname, n);
                        if (!find_cmd_name_ci(clean_cmds, mname)) break;
                    }
                }
                cJSON *mc = cJSON_CreateObject();
                cJSON_AddStringToObject(mc, "name", mname);
                cJSON_AddNumberToObject(mc, "id", next_cmd_id(clean_cmds));
                cJSON_AddStringToObject(mc, "transport", "macro");
                cJSON_AddItemToObject(mc, "steps", msteps);
                cJSON_AddItemToArray(clean_cmds, mc);

                cJSON *e = cJSON_CreateObject();
                cJSON_AddStringToObject(e, "name", iname);
                cJSON_AddStringToObject(e, "command", mname);
                cJSON_AddItemToArray(out, e);
            } else {
                cJSON_Delete(msteps);
            }
        } else if (cmd_count > 1 && walk) {
            add_warning(warnings, "device '%s': input '%s' uses menu navigation, skipped", dev_name, iname);
        }
        cJSON_Delete(steps);
    }

    if (cJSON_GetArraySize(out) == 0) {
        cJSON_Delete(out);
        return NULL;
    }
    return out;
}

/* --- Activity icon helper --- */

static const char *resolve_activity_icon(const char *name, const char *type_str) {
    char comb[256];
    snprintf(comb, sizeof(comb), "%s %s", name ? name : "", type_str ? type_str : "");
    if (str_contains_ci(comb, "tv") || str_contains_ci(comb, "watch") || str_contains_ci(comb, "cable"))
        return "tv";
    if (str_contains_ci(comb, "movie") || str_contains_ci(comb, "film") || str_contains_ci(comb, "bluray"))
        return "movie";
    if (str_contains_ci(comb, "game") || str_contains_ci(comb, "playstation") || str_contains_ci(comb, "xbox") || str_contains_ci(comb, "switch"))
        return "game";
    if (str_contains_ci(comb, "music") || str_contains_ci(comb, "listen") || str_contains_ci(comb, "radio") || str_contains_ci(comb, "sonos"))
        return "music";
    if (str_contains_ci(comb, "poweroff") || str_contains_ci(comb, "power off"))
        return "power";
    return "activity";
}

/* --- Time zone helper --- */

static void resolve_stock_timezone(const cJSON *ctx, char *out, size_t out_sz, cJSON *warnings) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    if (!ctx || !cJSON_IsObject(ctx)) return;
    const cJSON *locale = cJSON_GetObjectItemCaseSensitive(ctx, "Locale");
    if (!locale || !cJSON_IsObject(locale)) return;

    static const struct { const char *alias; const char *canon; } aliases[] = {
        { "asia/calcutta", "Asia/Kolkata" },
        { "asia/katmandu", "Asia/Kathmandu" },
        { "asia/rangoon",  "Asia/Yangon" },
        { "asia/saigon",   "Asia/Ho_Chi_Minh" },
        { "europe/kiev",   "Europe/Kyiv" },
        { "etc/utc",       "UTC" },
        { "etc/gmt",       "UTC" },
        { "gmt",           "UTC" },
    };

    const char *keys[2] = { "UserTimeZone", "TimeZone" };
    const char *first_seen = NULL;
    for (int i = 0; i < 2; i++) {
        char raw[64];
        trim_copy(jstr(locale, keys[i]), raw, sizeof(raw));
        if (!raw[0]) continue;
        if (!first_seen) first_seen = jstr(locale, keys[i]);
        for (size_t a = 0; a < sizeof(aliases) / sizeof(aliases[0]); a++) {
            if (strcasecmp(raw, aliases[a].alias) == 0) {
                snprintf(out, out_sz, "%s", aliases[a].canon);
                return;
            }
        }
        if (timezone_is_known(raw)) {
            if (strcasecmp(raw, "utc") == 0) {
                snprintf(out, out_sz, "UTC");
            } else if (strcasecmp(raw, "gmt") == 0) {
                snprintf(out, out_sz, "GMT");
            } else {
                size_t len = strlen(raw);
                if (len >= out_sz) len = out_sz - 1;
                int cap = 1;
                for (size_t k = 0; k < len; k++) {
                    unsigned char c = (unsigned char)raw[k];
                    out[k] = (char)(cap ? toupper(c) : c);
                    cap = (c == '/' || c == '_' || c == '-');
                }
                out[len] = '\0';
            }
            return;
        }
    }
    if (first_seen && first_seen[0]) {
        add_warning(warnings, "Time zone '%s' not recognized by Hub; set it in Hub settings", first_seen);
    }
}

/* --- Remote map helpers --- */

static const char *map_hub_button(const char *key) {
    static const char *const hub_buttons[] = {
        "Back", "Blue", "ChannelDown", "ChannelUp", "DirectionDown", "DirectionLeft", "DirectionRight",
        "DirectionUp", "DownArrow", "Dvr", "Exit", "FastForward", "Green", "Guide", "Ha1", "Ha2", "Ha3", "Ha4",
        "Info", "Live", "Menu", "MovieActivity", "MusicActivity", "Number0", "Number1", "Number2", "Number3",
        "Number4", "Number5", "Number6", "Number7", "Number8", "Number9", "NumberEnter", "NumberPlus", "Pause",
        "Play", "PowerOffActivity", "Record", "Red", "Rewind", "RockerDown", "RockerUp", "Select", "Stop",
        "UpArrow", "VolumeDown", "VolumeMute", "VolumeUp", "WatchTVActivity", "Yellow", NULL
    };
    static const struct { const char *alias; const char *hub; } aliases[] = {
        { "prevchannel",      "Back" },
        { "homecontrol1",     "Ha1" },
        { "homecontrol2",     "Ha2" },
        { "homecontrol3",     "Ha3" },
        { "homecontrol4",     "Ha4" },
        { "homecontrolplus",  "RockerUp" },
        { "homecontrolminus", "RockerDown" },
    };
    if (!key || !key[0]) return NULL;
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
        if (strcasecmp(key, aliases[i].alias) == 0) return aliases[i].hub;
    }
    for (int i = 0; hub_buttons[i]; i++) {
        if (strcasecmp(key, hub_buttons[i]) == 0) return hub_buttons[i];
    }
    return NULL;
}

static int is_gesture_key(const char *key) {
    return key && (strcasecmp(key, "SwipeUp") == 0 ||
                   strcasecmp(key, "SwipeDown") == 0 ||
                   strcasecmp(key, "SwipeLeft") == 0 ||
                   strcasecmp(key, "SwipeRight") == 0 ||
                   strcasecmp(key, "Tap") == 0);
}

static const char *numpad_key_for_cmd(const char *cmd) {
    if (!cmd || !cmd[0]) return NULL;
    if (strlen(cmd) == 1 && cmd[0] >= '0' && cmd[0] <= '9') {
        static const char *const digits[10] = {
            "Number0", "Number1", "Number2", "Number3", "Number4",
            "Number5", "Number6", "Number7", "Number8", "Number9"
        };
        return digits[cmd[0] - '0'];
    }
    if (strcmp(cmd, "-") == 0 || strcmp(cmd, ".") == 0 || strcmp(cmd, "*") == 0 ||
        strcasecmp(cmd, "numberplus") == 0) return "NumberPlus";
    if (strcmp(cmd, "#") == 0 || strcasecmp(cmd, "enter") == 0 ||
        strcasecmp(cmd, "numberenter") == 0 || strcasecmp(cmd, "ent") == 0) return "NumberEnter";
    return NULL;
}

static int parse_button_map_ident(const char *ident, char *rid, size_t rid_sz,
                                  int *kind, char *raw_ctx, size_t raw_ctx_sz) {
    /* kind: 0 = Root, 1 = Activity, 2 = Device */
    rid[0] = '\0';
    raw_ctx[0] = '\0';
    if (!ident || !ident[0]) return -1;
    size_t len = strlen(ident);
    if (len >= 4 && strcmp(ident + len - 4, "Root") == 0) {
        size_t p = len - 4;
        while (p > 0 && isdigit((unsigned char)ident[p - 1])) p--;
        size_t rlen = (len - 4) - p;
        if (rlen >= rid_sz) rlen = rid_sz - 1;
        memcpy(rid, ident + p, rlen);
        rid[rlen] = '\0';
        *kind = 0;
        snprintf(raw_ctx, raw_ctx_sz, "-1");
        return 0;
    }
    const char *act = strstr(ident, "Activity");
    const char *dev = strstr(ident, "Device");
    const char *pos = NULL;
    size_t klen = 0;
    if (act && (!dev || act > dev)) { pos = act; klen = 8; *kind = 1; }
    else if (dev) { pos = dev; klen = 6; *kind = 2; }
    if (!pos) return -1;
    const char *id_start = pos + klen;
    const char *q = id_start;
    if (*q == '-') q++;
    if (!isdigit((unsigned char)*q)) return -1;
    while (isdigit((unsigned char)*q)) q++;
    if (*q != '\0') return -1;
    size_t ilen = (size_t)(q - id_start);
    if (ilen >= raw_ctx_sz) return -1;
    memcpy(raw_ctx, id_start, ilen);
    raw_ctx[ilen] = '\0';

    const char *r_end = pos;
    const char *r_start = r_end;
    while (r_start > ident && isdigit((unsigned char)r_start[-1])) r_start--;
    size_t rlen = (size_t)(r_end - r_start);
    if (rlen >= rid_sz) rlen = rid_sz - 1;
    memcpy(rid, r_start, rlen);
    rid[rlen] = '\0';
    return 0;
}

static cJSON *convert_stock_action(const cJSON *act, int kind, const id_map_t *dev_map,
                                   const id_map_t *act_map) {
    if (!act || !cJSON_IsObject(act)) return NULL;
    const char *atype = jstr(act, "__type");
    /* Activity launch key */
    if (strstr(atype, "Activity") != NULL && !strstr(atype, "Device")) {
        char old_aid[48];
        jid_str(act, "ActivityId-", "ActivityId", old_aid, sizeof(old_aid));
        if (old_aid[0]) {
            const char *naid = id_map_get(act_map, old_aid);
            if (naid) {
                cJSON *e = cJSON_CreateObject();
                cJSON_AddStringToObject(e, "type", "activity_start");
                cJSON_AddStringToObject(e, "activityId", naid);
                return e;
            }
        }
        return NULL;
    }
    /* Root map keeps only activity_start keys */
    if (kind == 0) return NULL;
    char old_did[48];
    jid_str(act, "DeviceId-", "DeviceId", old_did, sizeof(old_did));
    const char *cmd = jstr2(act, "CommandName", "Command");
    if (!old_did[0] || !cmd[0]) return NULL;
    const char *ndid = id_map_get(dev_map, old_did);
    if (!ndid) return NULL;
    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "deviceId", ndid);
    cJSON_AddStringToObject(e, "command", cmd);
    return e;
}

typedef struct {
    char rid[32];
    cJSON *map;         /* {"remote": "...", "activities": {}, "devices": {}} */
    cJSON *screen;      /* ctx -> array of soft buttons */
    int screen_count;
} remote_entry_t;

static remote_entry_t *find_or_add_remote(remote_entry_t **arr, size_t *count, size_t *cap, const char *rid) {
    for (size_t i = 0; i < *count; i++) {
        if (strcmp((*arr)[i].rid, rid) == 0) return &(*arr)[i];
    }
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 4;
        remote_entry_t *narr = realloc(*arr, ncap * sizeof(*narr));
        if (!narr) return NULL;
        *arr = narr;
        *cap = ncap;
    }
    remote_entry_t *r = &(*arr)[(*count)++];
    memset(r, 0, sizeof(*r));
    snprintf(r->rid, sizeof(r->rid), "%s", rid);
    r->map = cJSON_CreateObject();
    char rname[64];
    snprintf(rname, sizeof(rname), "Stock remote %s", rid[0] ? rid : "0");
    cJSON_AddStringToObject(r->map, "remote", rname);
    cJSON_AddObjectToObject(r->map, "activities");
    cJSON_AddObjectToObject(r->map, "devices");
    r->screen = cJSON_CreateObject();
    return r;
}

static int cmp_remote_desc(const void *a, const void *b) {
    const remote_entry_t *ra = (const remote_entry_t *)a;
    const remote_entry_t *rb = (const remote_entry_t *)b;
    return rb->screen_count - ra->screen_count;
}

static void generate_remote_maps(const cJSON *map_list, const cJSON *start_screens,
                                 const id_map_t *dev_map, const id_map_t *act_map,
                                 stock_migrate_result_t *out) {
    if (!map_list || !cJSON_IsObject(map_list)) return;
    const cJSON *bmaps = cJSON_GetObjectItemCaseSensitive(map_list, "ButtonMaps");
    if (!bmaps || !cJSON_IsArray(bmaps)) return;

    remote_entry_t *remotes = NULL;
    size_t rcount = 0, rcap = 0;

    const cJSON *bm = NULL;
    cJSON_ArrayForEach(bm, bmaps) {
        if (!cJSON_IsObject(bm)) continue;
        const char *ident = jstr(bm, "ButtonMapIdentifier");
        char rid[32], raw_ctx[48];
        int kind = 0;
        if (parse_button_map_ident(ident, rid, sizeof(rid), &kind, raw_ctx, sizeof(raw_ctx)) != 0)
            continue;
        if (!rid[0]) jid_str(bm, "RemoteId-", "RemoteId", rid, sizeof(rid));

        const char *ctx = NULL;
        if (kind == 0) {
            ctx = "-1";
        } else {
            ctx = id_map_get(kind == 1 ? act_map : dev_map, raw_ctx);
            if (!ctx) continue;
        }

        remote_entry_t *r = find_or_add_remote(&remotes, &rcount, &rcap, rid);
        if (!r) continue;
        cJSON *section = cJSON_GetObjectItemCaseSensitive(r->map, kind == 2 ? "devices" : "activities");
        cJSON *target = cJSON_GetObjectItemCaseSensitive(section, ctx);
        int created_target = 0;
        if (!target) {
            target = cJSON_CreateObject();
            cJSON_AddItemToObject(section, ctx, target);
            created_target = 1;
        }

        cJSON *soft = cJSON_CreateArray();
        int pad_digits = 0;

        const cJSON *btns = cJSON_GetObjectItemCaseSensitive(bm, "Buttons");
        const cJSON *b = NULL;
        cJSON_ArrayForEach(b, btns) {
            if (!cJSON_IsObject(b)) continue;
            const char *btype = jstr(b, "__type");
            const char *bkey = jstr(b, "ButtonKey");
            if (strcmp(btype, "GestureRemoteButton") == 0) {
                if (jint_key(b, "ButtonState", 0, 1) == STOCK_GESTURE_REMOVED) continue;
                if (!is_gesture_key(bkey)) continue;
            }
            const cJSON *sraw = cJSON_GetObjectItemCaseSensitive(b, "ButtonAction");
            const cJSON *lraw = cJSON_GetObjectItemCaseSensitive(b, "ButtonLongPressAction");
            const cJSON *draw = cJSON_GetObjectItemCaseSensitive(b, "ButtonDoublePressAction");
            cJSON *se = convert_stock_action(sraw, kind, dev_map, act_map);
            cJSON *le = convert_stock_action(lraw, kind, dev_map, act_map);
            cJSON *de = convert_stock_action(draw, kind, dev_map, act_map);
            if (!se && !le && !de) continue;
            cJSON *entry = se ? se : cJSON_CreateObject();
            if (le) cJSON_AddItemToObject(entry, "longPress", le);
            if (de) cJSON_AddItemToObject(entry, "doublePress", de);

            if (strcmp(btype, "HardRemoteButton") == 0 || strcmp(btype, "GestureRemoteButton") == 0) {
                if (strcmp(btype, "HardRemoteButton") == 0 && is_gesture_key(bkey)) {
                    cJSON_Delete(entry);
                    continue;
                }
                const char *hub_key = (strcmp(btype, "GestureRemoteButton") == 0) ? bkey : map_hub_button(bkey);
                if (!hub_key) {
                    cJSON_Delete(entry);
                    continue;
                }
                cJSON_DeleteItemFromObjectCaseSensitive(target, hub_key);
                cJSON_AddItemToObject(target, hub_key, entry);
            } else if (strcmp(btype, "SoftRemoteButton") == 0 && kind == 1) {
                int group = jint_key(b, "FunctionGroupType", 0, 1);
                const char *scmd = jstr2(sraw, "CommandName", "Command");
                const char *pkey = (group == STOCK_NUMPAD_GROUP) ? numpad_key_for_cmd(scmd) : NULL;
                if (pkey && !cJSON_GetObjectItemCaseSensitive(target, pkey)) {
                    cJSON_AddItemToObject(target, pkey, entry);
                    r->screen_count++;
                    if (isdigit((unsigned char)pkey[strlen(pkey) - 1])) pad_digits = 1;
                } else {
                    const char *lbl = jstr(b, "TextOnRemote");
                    if (!lbl[0]) lbl = scmd;
                    char short_lbl[13];
                    snprintf(short_lbl, sizeof(short_lbl), "%s", lbl ? lbl : "");
                    cJSON_AddStringToObject(entry, "label", short_lbl);
                    cJSON_AddItemToArray(soft, entry);
                }
            } else {
                cJSON_Delete(entry);
            }
        }

        if (kind == 1 && start_screens && pad_digits) {
            const char *ss = jstr(start_screens, ctx);
            if (strcasecmp(ss, "favorites") == 0 || strcasecmp(ss, "numpad") == 0 || strcasecmp(ss, "numberpad") == 0) {
                cJSON_DeleteItemFromObjectCaseSensitive(target, "startPage");
                cJSON_AddStringToObject(target, "startPage", "numpad");
            }
        }

        if (cJSON_GetArraySize(soft) > 0) {
            cJSON_AddItemToObject(r->screen, ctx, soft);
            r->screen_count += cJSON_GetArraySize(soft);
        } else {
            cJSON_Delete(soft);
            if (created_target && cJSON_GetArraySize(target) == 0) {
                cJSON_DeleteItemFromObjectCaseSensitive(section, ctx);
            }
        }
    }

    if (rcount > 1) qsort(remotes, rcount, sizeof(*remotes), cmp_remote_desc);

    out->remote_map_count = 0;
    for (size_t i = 0; i < rcount; i++) {
        int nscreens = cJSON_GetArraySize(remotes[i].screen);
        if (nscreens > 0) {
            int per_act = SCREEN_BUTTONS_PER_REMOTE / nscreens;
            if (per_act < 1) per_act = 1;
            cJSON *acts = cJSON_GetObjectItemCaseSensitive(remotes[i].map, "activities");
            cJSON *sarr = NULL;
            cJSON_ArrayForEach(sarr, remotes[i].screen) {
                const char *act_id = sarr->string;
                if (!act_id) continue;
                cJSON *atgt = cJSON_GetObjectItemCaseSensitive(acts, act_id);
                if (!atgt) {
                    atgt = cJSON_CreateObject();
                    cJSON_AddItemToObject(acts, act_id, atgt);
                }
                cJSON *kept = cJSON_CreateArray();
                int cnt = 0;
                const cJSON *btn = NULL;
                cJSON_ArrayForEach(btn, sarr) {
                    if (cnt >= per_act) break;
                    cJSON_AddItemToArray(kept, cJSON_Duplicate(btn, 1));
                    cnt++;
                }
                if (cJSON_GetArraySize(sarr) > per_act) {
                    add_warning(out->warnings, "activity %s: kept first %d of %d screen buttons",
                                act_id, per_act, cJSON_GetArraySize(sarr));
                }
                cJSON_AddItemToObject(atgt, "screen_buttons", kept);
            }
        }
        cJSON_Delete(remotes[i].screen);
        if (out->remote_map_count < REMOTE_SLOT_MAX) {
            out->remote_maps[out->remote_map_count++] = remotes[i].map;
        } else {
            add_warning(out->warnings, "more than %d stock remote maps found; extra map skipped", REMOTE_SLOT_MAX);
            cJSON_Delete(remotes[i].map);
        }
    }
    free(remotes);
}

/* --- Recursive device id remapping --- */

static void remap_device_refs(cJSON *node, const id_map_t *dev_map) {
    if (!node) return;
    if (cJSON_IsObject(node)) {
        cJSON *child = NULL;
        cJSON_ArrayForEach(child, node) {
            if (child->string && cJSON_IsString(child) && child->valuestring &&
                (strcmp(child->string, "deviceId") == 0 ||
                 strcmp(child->string, "btTriggerDeviceId") == 0 ||
                 strcmp(child->string, "targetDevice") == 0)) {
                const char *nid = id_map_get(dev_map, child->valuestring);
                if (nid) cJSON_SetValuestring(child, nid);
            } else {
                remap_device_refs(child, dev_map);
            }
        }
    } else if (cJSON_IsArray(node)) {
        cJSON *child = NULL;
        cJSON_ArrayForEach(child, node) {
            remap_device_refs(child, dev_map);
        }
    }
}

/* --- Merge remote map helper --- */

cJSON *stock_migrate_merge_remote_map(const cJSON *existing, const cJSON *src) {
    if (!src || !cJSON_IsObject(src)) return existing ? cJSON_Duplicate(existing, 1) : NULL;
    if (!existing || !cJSON_IsObject(existing)) return cJSON_Duplicate(src, 1);
    cJSON *out = cJSON_Duplicate(existing, 1);
    if (!out) return NULL;
    const char *sections[2] = { "activities", "devices" };
    for (int s = 0; s < 2; s++) {
        const cJSON *ssec = cJSON_GetObjectItemCaseSensitive(src, sections[s]);
        if (!ssec || !cJSON_IsObject(ssec)) continue;
        cJSON *osec = cJSON_GetObjectItemCaseSensitive(out, sections[s]);
        if (!osec || !cJSON_IsObject(osec)) {
            cJSON_DeleteItemFromObjectCaseSensitive(out, sections[s]);
            cJSON_AddItemToObject(out, sections[s], cJSON_Duplicate(ssec, 1));
            continue;
        }
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, ssec) {
            if (!entry->string) continue;
            if (!cJSON_GetObjectItemCaseSensitive(osec, entry->string)) {
                cJSON_AddItemToObject(osec, entry->string, cJSON_Duplicate(entry, 1));
            }
        }
    }
    return out;
}

/* --- Main entry point --- */

void stock_migrate_result_free(stock_migrate_result_t *res) {
    if (!res) return;
    cJSON_Delete(res->devices);
    cJSON_Delete(res->activities);
    for (int i = 0; i < REMOTE_SLOT_MAX; i++) cJSON_Delete(res->remote_maps[i]);
    cJSON_Delete(res->warnings);
    memset(res, 0, sizeof(*res));
}

int stock_migrate_run(const cJSON *device_list,
                      const cJSON *activity_list,
                      const cJSON *map_list,
                      const cJSON *context_json,
                      const cJSON *existing_devices,
                      const cJSON *existing_activities,
                      const stock_migrate_opts_t *opts,
                      stock_migrate_result_t *out,
                      char *err, size_t err_sz) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->warnings = cJSON_CreateArray();
    if (!out->warnings) {
        set_err(err, err_sz, "out of memory");
        return -1;
    }

    if (!device_list || !cJSON_IsObject(device_list)) {
        set_err(err, err_sz, "device_list must be a JSON object");
        stock_migrate_result_free(out);
        return -1;
    }
    const cJSON *dwf = cJSON_GetObjectItemCaseSensitive(device_list, "DevicesWithFeatures");
    if (!dwf || !cJSON_IsArray(dwf)) {
        set_err(err, err_sz, "DeviceList.json is missing DevicesWithFeatures array");
        stock_migrate_result_free(out);
        return -1;
    }

    int merge = (opts && opts->merge) ? 1 : 0;
    out->merged = merge;

    id_map_t dev_map = {0};
    id_map_t act_map = {0};
    cJSON *out_devices_arr = cJSON_CreateArray();
    cJSON *existing_dev_arr = NULL;
    long next_dev_id = 1;
    if (merge && existing_devices && cJSON_IsObject(existing_devices)) {
        existing_dev_arr = cJSON_GetObjectItemCaseSensitive(existing_devices, "devices");
        if (existing_dev_arr && cJSON_IsArray(existing_dev_arr)) {
            const cJSON *ed = NULL;
            cJSON_ArrayForEach(ed, existing_dev_arr) {
                if (cJSON_IsObject(ed)) cJSON_AddItemToArray(out_devices_arr, cJSON_Duplicate(ed, 1));
            }
            next_dev_id = max_numeric_id(existing_devices, "devices") + 1;
        }
    }

    /* Stock input actions lookup (for activity role input steps) */
    cJSON *dev_inputs_by_old_id = cJSON_CreateObject();

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, dwf) {
        if (!cJSON_IsObject(item)) continue;
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(item, "Device");
        if (!d || !cJSON_IsObject(d)) continue;
        char raw_id[48];
        jid_str(d, "Id-", "Id", raw_id, sizeof(raw_id));
        if (!raw_id[0]) continue;

        /* Save InputFeature reference before checking merge duplicates */
        const cJSON *if_feat = stock_feature(item, "InputFeature");
        if (if_feat) {
            cJSON_AddItemToObject(dev_inputs_by_old_id, raw_id, cJSON_Duplicate(if_feat, 1));
        }

        const char *name = jstr2(d, "Name", "FriendlyName");
        if (!name[0]) name = "Device";

        if (merge && existing_dev_arr) {
            const cJSON *match = find_item_by_name_ci(out_devices_arr, name);
            if (match) {
                const char *existing_id = jstr(match, "id");
                if (existing_id[0]) id_map_put(&dev_map, raw_id, existing_id);
                out->skipped_devices++;
                continue;
            }
        }

        /* Assign short numeric ID if stock id is too long or collides */
        char new_id[32];
        if (merge || strlen(raw_id) > RF_DEVICE_ID_MAX || id_used_in_array(out_devices_arr, raw_id)) {
            snprintf(new_id, sizeof(new_id), "%ld", next_dev_id++);
        } else {
            snprintf(new_id, sizeof(new_id), "%.4s", raw_id);
        }
        id_map_put(&dev_map, raw_id, new_id);

        const char *mfg = jstr(d, "Manufacturer");
        const char *mdl = jstr(d, "Model");
        const char *disp_type = jstr2(d, "DeviceTypeDisplayName", "Type");
        int transport = jint_key(d, "Transport", TRANSPORT_IR, 0);
        int is_mqtt = str_contains_ci(disp_type, "mqtt");
        const char *plugin_id = stock_ip_plugin(mfg, mdl);
        const char *default_tr = stock_cmd_transport(transport, plugin_id);

        const cJSON *raw_cmds = cJSON_GetObjectItemCaseSensitive(item, "Commands");
        int has_ir = 0, has_bt = 0, has_plugin = 0;
        if (!is_mqtt && raw_cmds && cJSON_IsArray(raw_cmds)) {
            const cJSON *c = NULL;
            cJSON_ArrayForEach(c, raw_cmds) {
                if (!cJSON_IsObject(c) || !jstr(c, "Name")[0]) continue;
                int ctt = jint_key(c, "TransportType", 0, 1);
                const char *ctr = ctt ? stock_cmd_transport(ctt, plugin_id) : default_tr;
                if (!ctr) continue;
                if (strcmp(ctr, "ir") == 0) has_ir = 1;
                else if (strcmp(ctr, "bt") == 0) has_bt = 1;
                else if (strcmp(ctr, "plugin") == 0) has_plugin = 1;
            }
        }
        if (!is_mqtt && !has_ir && !has_bt && !has_plugin && default_tr) {
            if (strcmp(default_tr, "ir") == 0) has_ir = 1;
            else if (strcmp(default_tr, "bt") == 0) has_bt = 1;
            else if (strcmp(default_tr, "plugin") == 0) has_plugin = 1;
        }
        if (!is_mqtt && !has_ir && !has_bt && !has_plugin) {
            if (str_contains_ci(disp_type, "bluetooth")) has_bt = 1;
            else has_ir = 1;
            add_warning(out->warnings, "device '%s': unsupported stock transport %d, migrated as %s",
                        name, transport, has_bt ? "BT" : "IR");
        }

        int n_tr = has_ir + has_bt + has_plugin;
        int combined = (!is_mqtt && n_tr > 1);
        int pure_bt = (!is_mqtt && !combined && has_bt);
        char clean_type[64];
        if (combined) snprintf(clean_type, sizeof(clean_type), "Combined");
        else if (is_mqtt) snprintf(clean_type, sizeof(clean_type), "MQTT");
        else if (pure_bt) snprintf(clean_type, sizeof(clean_type), "BT");
        else if (has_plugin && plugin_id) snprintf(clean_type, sizeof(clean_type), "plugin:%s", plugin_id);
        else snprintf(clean_type, sizeof(clean_type), "IR");

        int control_port = jint_key(d, "ControlPort", 7, 1);
        if (strcmp(clean_type, "IR") == 0 && control_port == 0) control_port = 0x80;

        int inter_device = jint_key(d, "InterDeviceDelay", 500, 0);
        int inter_key = jint_key(d, "InterKeyDelay", 100, 0);
        int hold_inter_key = jint_key(d, "HoldInterKeyDelay", 200, 0);
        int default_inter = jint_key(d, "DefaultInterDeviceDelay", 500, 0);
        if (inter_device > DEVICE_DELAY_MAX_MS) inter_device = DEVICE_DELAY_MAX_MS;
        if (inter_key > DEVICE_DELAY_MAX_MS) inter_key = DEVICE_DELAY_MAX_MS;
        if (hold_inter_key > DEVICE_DELAY_MAX_MS) hold_inter_key = DEVICE_DELAY_MAX_MS;
        if (default_inter > DEVICE_DELAY_MAX_MS) default_inter = DEVICE_DELAY_MAX_MS;

        const cJSON *power = stock_feature(item, "PowerFeature");
        int power_on_delay = power ? jint_key(power, "PowerOnDelay", 0, 0) : 0;
        if (power_on_delay <= 0) power_on_delay = jint_key(d, "PowerOnDelay", 1500, 0);
        if (power_on_delay > POWER_ON_DELAY_MAX_MS) power_on_delay = POWER_ON_DELAY_MAX_MS;

        cJSON *p_on = stock_action_steps(power ? cJSON_GetObjectItemCaseSensitive(power, "PowerOnActions") : NULL, 0);
        cJSON *p_off = stock_action_steps(power ? cJSON_GetObjectItemCaseSensitive(power, "PowerOffActions") : NULL, 0);
        cJSON *toggle = stock_action_steps(power ? cJSON_GetObjectItemCaseSensitive(power, "PowerToggleActions") : NULL, 0);
        int ptype = power ? jint_key(power, "PowerTypeId", -1, 1) : -1;
        int manual = (ptype == 0 || ptype == 3) &&
                     !(strcmp(mdl, "PlayStation 4") == 0 && (cJSON_GetArraySize(p_on) > 0 || cJSON_GetArraySize(p_off) > 0));
        int is_always_on = (power && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(power, "IsPowerAlwaysOn"))) || manual;
        if (cJSON_GetArraySize(toggle) > 0 && cJSON_GetArraySize(p_on) == 0 && cJSON_GetArraySize(p_off) == 0) {
            const cJSON *t0 = cJSON_GetArrayItem(toggle, 0);
            const char *tcmd = jstr(t0, "command");
            if (strcasecmp(tcmd, "powertoggle") != 0 && strcasecmp(tcmd, "power") != 0) {
                cJSON_Delete(p_on);
                cJSON_Delete(p_off);
                p_on = cJSON_Duplicate(toggle, 1);
                p_off = cJSON_Duplicate(toggle, 1);
            }
        }
        cJSON_Delete(toggle);

        /* Commands */
        cJSON *clean_cmds = cJSON_CreateArray();
        int has_connect = 0, has_disconnect = 0;
        int skipped_cmds = 0;
        if (raw_cmds && cJSON_IsArray(raw_cmds)) {
            int idx = 0;
            const cJSON *c = NULL;
            cJSON_ArrayForEach(c, raw_cmds) {
                if (!cJSON_IsObject(c)) { idx++; continue; }
                const char *cname = jstr(c, "Name");
                if (!cname[0]) { idx++; continue; }
                int ctt = jint_key(c, "TransportType", 0, 1);
                const char *ctr = is_mqtt ? "mqtt" : (ctt ? stock_cmd_transport(ctt, plugin_id) : default_tr);
                if (!is_mqtt && (!ctr ||
                    (strcmp(ctr, "ir") == 0 && !has_ir) ||
                    (strcmp(ctr, "bt") == 0 && !has_bt) ||
                    (strcmp(ctr, "plugin") == 0 && !has_plugin))) {
                    out->dropped_commands++;
                    skipped_cmds++;
                    idx++;
                    continue;
                }
                if (strcasecmp(cname, "connect") == 0) has_connect = 1;
                if (strcasecmp(cname, "disconnect") == 0) has_disconnect = 1;

                cJSON *co = cJSON_CreateObject();
                cJSON_AddStringToObject(co, "name", cname);
                int cid = jint_key(c, "Id", -1, 1);
                if (cid < 0) cid = jint_key(c, "Id-", idx, 1);
                cJSON_AddNumberToObject(co, "id", cid);

                if (ctr && strcmp(ctr, "plugin") == 0 && plugin_id) {
                    char pbuf[256];
                    snprintf(pbuf, sizeof(pbuf), "PLUGIN:%s:%s", plugin_id, cname);
                    cJSON_AddStringToObject(co, "keyCode", pbuf);
                    cJSON_AddStringToObject(co, "raw", pbuf);
                } else {
                    char kc[2048], rw[2048], lost[128];
                    convert_hid_code(jstr(c, "KeyCode"), kc, sizeof(kc), lost, sizeof(lost));
                    if (lost[0]) add_warning(out->warnings, "device '%s' cmd '%s': %s", name, cname, lost);
                    convert_hid_code(jstr(c, "Raw"), rw, sizeof(rw), NULL, 0);
                    cJSON_AddStringToObject(co, "keyCode", kc);
                    cJSON_AddStringToObject(co, "raw", rw);
                }
                if (combined && ctr) {
                    cJSON_AddStringToObject(co, "transport", ctr);
                    if (strcmp(ctr, "plugin") == 0 && plugin_id)
                        cJSON_AddStringToObject(co, "plugin", plugin_id);
                }
                if (ctr && strcmp(ctr, "ir") == 0) {
                    cJSON_AddNumberToObject(co, "port", control_port);
                }
                cJSON_AddItemToArray(clean_cmds, co);
                idx++;
            }
        }
        if (skipped_cmds > 0) {
            add_warning(out->warnings, "device '%s': %d unsupported command(s) dropped", name, skipped_cmds);
        }
        if (pure_bt) {
            if (!has_connect) {
                cJSON *co = cJSON_CreateObject();
                cJSON_AddStringToObject(co, "name", "Connect");
                cJSON_AddNumberToObject(co, "id", 9001);
                cJSON_AddStringToObject(co, "keyCode", "CONNECT");
                cJSON_AddStringToObject(co, "raw", "CONNECT");
                cJSON_AddItemToArray(clean_cmds, co);
            }
            if (!has_disconnect) {
                cJSON *co = cJSON_CreateObject();
                cJSON_AddStringToObject(co, "name", "Disconnect");
                cJSON_AddNumberToObject(co, "id", 9002);
                cJSON_AddStringToObject(co, "keyCode", "DISCONNECT");
                cJSON_AddStringToObject(co, "raw", "DISCONNECT");
                cJSON_AddItemToArray(clean_cmds, co);
            }
        }

        const char *bdaddr = jstr(d, "BTAddress");
        cJSON *dev = cJSON_CreateObject();
        cJSON_AddStringToObject(dev, "id", new_id);
        cJSON_AddStringToObject(dev, "name", name);
        cJSON_AddStringToObject(dev, "manufacturer", mfg);
        cJSON_AddStringToObject(dev, "model", mdl);
        cJSON_AddStringToObject(dev, "type", clean_type);
        cJSON_AddNumberToObject(dev, "controlPort", control_port);
        cJSON_AddStringToObject(dev, "icon", "");
        cJSON_AddNumberToObject(dev, "interDeviceDelay", inter_device);
        cJSON_AddNumberToObject(dev, "interKeyDelay", inter_key);
        cJSON_AddNumberToObject(dev, "holdInterKeyDelay", hold_inter_key);
        cJSON_AddNumberToObject(dev, "defaultInterDeviceDelay", default_inter);
        cJSON_AddNumberToObject(dev, "powerOnDelay", power_on_delay);
        cJSON_AddBoolToObject(dev, "isPowerAlwaysOn", is_always_on);
        cJSON_AddStringToObject(dev, "bdaddr", bdaddr);
        cJSON_AddStringToObject(dev, "btHost", bdaddr);
        cJSON_AddNumberToObject(dev, "btAutoReconnect", pure_bt ? 1 : -1);
        cJSON_AddNumberToObject(dev, "btReconnectDurationSec", 0);
        cJSON_AddNumberToObject(dev, "btReconnectDelaySec", -1);
        cJSON_AddStringToObject(dev, "btTriggerDeviceId", "");
        cJSON_AddStringToObject(dev, "btTriggerCommandName", "");
        cJSON_AddItemToObject(dev, "powerOnSequence", p_on);
        cJSON_AddItemToObject(dev, "powerOffSequence", p_off);
        cJSON_AddItemToObject(dev, "commands", clean_cmds);

        if (combined) {
            cJSON *trs = cJSON_CreateArray();
            if (has_ir) cJSON_AddItemToArray(trs, cJSON_CreateString("ir"));
            if (has_bt) cJSON_AddItemToArray(trs, cJSON_CreateString("bt"));
            if (has_plugin) cJSON_AddItemToArray(trs, cJSON_CreateString("plugin"));
            cJSON_AddItemToObject(dev, "transports", trs);
        }
        if (has_plugin && plugin_id) {
            cJSON_AddStringToObject(dev, "plugin", plugin_id);
            cJSON_AddObjectToObject(dev, "config");
        }
        if (has_ir || is_mqtt) {
            int pmr = 0;
            if (press_min_repeats_value(cJSON_GetObjectItemCaseSensitive(d, "PressMinRepeats"), &pmr) == 1) {
                cJSON_AddNumberToObject(dev, "pressMinRepeats", pmr);
            }
        }
        if (is_mqtt) {
            cJSON_AddBoolToObject(dev, "mqttEnabled", 1);
            cJSON_AddStringToObject(dev, "mqttTopic", "{base_topic}/button/{device}/{command}");
            cJSON_AddNumberToObject(dev, "mqttPulseMs", 1000);
        }

        cJSON *inputs = stock_device_inputs(item, clean_cmds, name, out->warnings);
        if (inputs) cJSON_AddItemToObject(dev, "inputs", inputs);

        cJSON_AddItemToArray(out_devices_arr, dev);
        out->added_devices++;
    }

    out->devices = cJSON_CreateObject();
    cJSON_AddItemToObject(out->devices, "devices", out_devices_arr);
    out->device_count = cJSON_GetArraySize(out_devices_arr);

    /* --- Activities --- */
    cJSON *start_screens = cJSON_CreateObject();
    cJSON *out_acts_arr = cJSON_CreateArray();
    long next_act_id = 1;
    if (merge && existing_activities && cJSON_IsObject(existing_activities)) {
        const cJSON *ea_arr = cJSON_GetObjectItemCaseSensitive(existing_activities, "activities");
        if (ea_arr && cJSON_IsArray(ea_arr)) {
            const cJSON *ea = NULL;
            cJSON_ArrayForEach(ea, ea_arr) {
                if (cJSON_IsObject(ea)) cJSON_AddItemToArray(out_acts_arr, cJSON_Duplicate(ea, 1));
            }
            next_act_id = max_numeric_id(existing_activities, "activities") + 1;
        }
    }

    if (activity_list) {
        const cJSON *arr = cJSON_IsArray(activity_list)
                               ? activity_list
                               : cJSON_GetObjectItemCaseSensitive(activity_list, "Activities");
        if (arr && cJSON_IsArray(arr)) {
            const cJSON *entry = NULL;
            cJSON_ArrayForEach(entry, arr) {
                if (!cJSON_IsObject(entry)) continue;
                const cJSON *a = cJSON_GetObjectItemCaseSensitive(entry, "Activity");
                if (!a || !cJSON_IsObject(a)) a = entry;

                char old_id[48];
                jid_str(a, "Id-", "Id", old_id, sizeof(old_id));
                if (!old_id[0] || strcmp(old_id, "0") == 0) continue;

                const char *name = jstr(a, "Name");
                if (!name[0]) name = (strcmp(old_id, "-1") == 0) ? "PowerOff" : "Activity";

                if (merge) {
                    if (strcmp(old_id, "-1") == 0 && id_used_in_array(out_acts_arr, "-1")) {
                        id_map_put(&act_map, old_id, "-1");
                        out->skipped_activities++;
                        continue;
                    }
                    const cJSON *match = find_item_by_name_ci(out_acts_arr, name);
                    if (match) {
                        const char *eid = jstr(match, "id");
                        if (eid[0]) id_map_put(&act_map, old_id, eid);
                        out->skipped_activities++;
                        continue;
                    }
                }

                char new_id[32];
                if (strcmp(old_id, "-1") == 0) snprintf(new_id, sizeof(new_id), "-1");
                else snprintf(new_id, sizeof(new_id), "%ld", next_act_id++);
                id_map_put(&act_map, old_id, new_id);

                const char *ss = jstr(a, "StartScreen");
                if (ss[0]) cJSON_AddStringToObject(start_screens, new_id, ss);

                const char *disp_type = jstr2(a, "SuggestedDisplay", "Type");
                if (!disp_type[0]) disp_type = "Generic";
                int order = jint_key(a, "ActivityOrder", -1, 1);
                if (order < 0) order = jint_key(a, "Order", 0, 1);
                const char *icon = jstr(a, "Icon");
                if (!icon[0]) icon = resolve_activity_icon(name, disp_type);

                /* DeviceIds from Roles (simple order-preserving copy; remapped below) */
                cJSON *dev_ids = cJSON_CreateArray();
                cJSON *norm_start = cJSON_CreateArray();
                const cJSON *roles = cJSON_GetObjectItemCaseSensitive(a, "Roles");
                if (roles && cJSON_IsArray(roles)) {
                    const cJSON *r = NULL;
                    cJSON_ArrayForEach(r, roles) {
                        if (!cJSON_IsObject(r)) continue;
                        char did[48];
                        jid_str(r, "DeviceId-", "DeviceId", did, sizeof(did));
                        if (!did[0]) jid_str(r, "deviceId", "deviceId", did, sizeof(did));
                        if (!did[0]) continue;
                        const char *mapped = id_map_get(&dev_map, did);
                        const char *final_did = mapped ? mapped : did;

                        /* Dedup deviceIds */
                        int seen = 0;
                        const cJSON *di = NULL;
                        cJSON_ArrayForEach(di, dev_ids) {
                            if (cJSON_IsString(di) && strcmp(di->valuestring, final_did) == 0) {
                                seen = 1;
                                break;
                            }
                        }
                        if (!seen) cJSON_AddItemToArray(dev_ids, cJSON_CreateString(final_did));

                        /* Prepend input selection step if role specifies SelectedInput (string or {"Name": ...}) */
                        const cJSON *sel_j = cJSON_GetObjectItemCaseSensitive(r, "SelectedInput");
                        const char *sel_inp = "";
                        if (sel_j && cJSON_IsString(sel_j) && sel_j->valuestring)
                            sel_inp = sel_j->valuestring;
                        else if (sel_j && cJSON_IsObject(sel_j))
                            sel_inp = jstr(sel_j, "Name");
                        const cJSON *if_feat = cJSON_GetObjectItemCaseSensitive(dev_inputs_by_old_id, did);
                        if (sel_inp[0] && if_feat) {
                            char folded_sel[64];
                            fold_str(sel_inp, folded_sel, sizeof(folded_sel));
                            const cJSON *inps = cJSON_GetObjectItemCaseSensitive(if_feat, "Inputs");
                            const cJSON *inp = NULL;
                            cJSON_ArrayForEach(inp, inps) {
                                char folded_in[64];
                                fold_str(jstr2(inp, "InputName", "Name"), folded_in, sizeof(folded_in));
                                if (folded_sel[0] && strcmp(folded_sel, folded_in) == 0) {
                                    cJSON *isteps = stock_action_steps(cJSON_GetObjectItemCaseSensitive(inp, "Actions"), 1);
                                    const cJSON *ist = NULL;
                                    cJSON_ArrayForEach(ist, isteps) {
                                        cJSON *st = cJSON_Duplicate(ist, 1);
                                        cJSON_AddNumberToObject(st, "id", 9000 + cJSON_GetArraySize(norm_start));
                                        cJSON_AddStringToObject(st, "deviceId", final_did);
                                        cJSON_DeleteItemFromObjectCaseSensitive(st, "order");
                                        cJSON_AddNumberToObject(st, "order", cJSON_GetArraySize(norm_start));
                                        cJSON_AddItemToArray(norm_start, st);
                                    }
                                    cJSON_Delete(isteps);
                                    break;
                                }
                            }
                        }
                    }
                }

                /* EnterActions -> startSequence */
                const cJSON *enter = cJSON_GetObjectItemCaseSensitive(a, "EnterActions");
                if (!enter) enter = cJSON_GetObjectItemCaseSensitive(a, "startSequence");
                if (enter && cJSON_IsArray(enter)) {
                    const cJSON *s = NULL;
                    int sidx = 0;
                    cJSON_ArrayForEach(s, enter) {
                        if (!cJSON_IsObject(s)) continue;
                        const char *cname = jstr2(s, "CommandName", "Command");
                        if (!cname[0]) cname = jstr(s, "command");
                        const char *stype = jstr2(s, "Type", "type");
                        const char *ttype = jstr(s, "__type");
                        int is_sw = (strcasecmp(stype, "switched") == 0 ||
                                     strcasecmp(stype, "activityswitched") == 0 ||
                                     strcasecmp(cname, "switched") == 0);
                        int is_dl = (!is_sw && (strcasecmp(stype, "delay") == 0 ||
                                                strcmp(ttype, "DelayActivityAction") == 0 ||
                                                strcmp(ttype, "DelayAction") == 0));
                        int del = jint_key(s, "delay", 0, 1);
                        if (!del) del = jint_key(s, "Delay", 0, 1);
                        if (!del) del = jint_key(s, "Duration", 0, 1);
                        if (del > STEP_DELAY_MAX_MS) del = STEP_DELAY_MAX_MS;

                        char sdid[48];
                        jid_str(s, "DeviceId-", "DeviceId", sdid, sizeof(sdid));
                        if (!sdid[0]) jid_str(s, "deviceId", "deviceId", sdid, sizeof(sdid));
                        const char *final_sdid = sdid[0] ? (id_map_get(&dev_map, sdid) ? id_map_get(&dev_map, sdid) : sdid) : "0";

                        cJSON *st = cJSON_CreateObject();
                        cJSON_AddNumberToObject(st, "id", sidx++);
                        cJSON_AddStringToObject(st, "type", is_sw ? "Switched" : (is_dl ? "Delay" : "Command"));
                        cJSON_AddStringToObject(st, "deviceId", final_sdid);
                        cJSON_AddStringToObject(st, "command", is_sw ? "Switched" : cname);
                        cJSON_AddNumberToObject(st, "delay", del);
                        cJSON_AddNumberToObject(st, "order", cJSON_GetArraySize(norm_start));
                        cJSON_AddItemToArray(norm_start, st);
                    }
                }

                /* LeaveActions -> stopSequence */
                cJSON *norm_stop = cJSON_CreateArray();
                const cJSON *leave = cJSON_GetObjectItemCaseSensitive(a, "LeaveActions");
                if (!leave) leave = cJSON_GetObjectItemCaseSensitive(a, "stopSequence");
                if (leave && cJSON_IsArray(leave)) {
                    const cJSON *s = NULL;
                    int sidx = 0;
                    cJSON_ArrayForEach(s, leave) {
                        if (!cJSON_IsObject(s)) continue;
                        const char *cname = jstr2(s, "CommandName", "Command");
                        if (!cname[0]) cname = jstr(s, "command");
                        const char *stype = jstr2(s, "Type", "type");
                        const char *ttype = jstr(s, "__type");
                        int is_sw = (strcasecmp(stype, "switched") == 0 ||
                                     strcasecmp(stype, "activityswitched") == 0 ||
                                     strcasecmp(cname, "switched") == 0);
                        int is_dl = (!is_sw && (strcasecmp(stype, "delay") == 0 ||
                                                strcmp(ttype, "DelayActivityAction") == 0 ||
                                                strcmp(ttype, "DelayAction") == 0));
                        int del = jint_key(s, "delay", 0, 1);
                        if (!del) del = jint_key(s, "Delay", 0, 1);
                        if (!del) del = jint_key(s, "Duration", 0, 1);
                        if (del > STEP_DELAY_MAX_MS) del = STEP_DELAY_MAX_MS;

                        char sdid[48];
                        jid_str(s, "DeviceId-", "DeviceId", sdid, sizeof(sdid));
                        if (!sdid[0]) jid_str(s, "deviceId", "deviceId", sdid, sizeof(sdid));
                        const char *final_sdid = sdid[0] ? (id_map_get(&dev_map, sdid) ? id_map_get(&dev_map, sdid) : sdid) : "0";

                        cJSON *st = cJSON_CreateObject();
                        cJSON_AddNumberToObject(st, "id", sidx++);
                        cJSON_AddStringToObject(st, "type", is_sw ? "Switched" : (is_dl ? "Delay" : "Command"));
                        cJSON_AddStringToObject(st, "deviceId", final_sdid);
                        cJSON_AddStringToObject(st, "command", is_sw ? "Switched" : cname);
                        cJSON_AddNumberToObject(st, "delay", del);
                        cJSON_AddNumberToObject(st, "order", cJSON_GetArraySize(norm_stop));
                        cJSON_AddItemToArray(norm_stop, st);
                    }
                }

                cJSON *act = cJSON_CreateObject();
                cJSON_AddStringToObject(act, "id", new_id);
                cJSON_AddStringToObject(act, "name", name);
                cJSON_AddStringToObject(act, "type", disp_type);
                cJSON_AddStringToObject(act, "icon", icon);
                cJSON_AddNumberToObject(act, "order", order);
                cJSON_AddItemToObject(act, "deviceIds", dev_ids);
                cJSON_AddItemToObject(act, "startSequence", norm_start);
                cJSON_AddItemToObject(act, "stopSequence", norm_stop);
                cJSON_AddItemToArray(out_acts_arr, act);
                out->added_activities++;
            }
        }
    }

    /* Ensure any remaining device references inside devices/activities are remapped */
    remap_device_refs(out->devices, &dev_map);
    remap_device_refs(out_acts_arr, &dev_map);

    if (cJSON_GetArraySize(out_acts_arr) > 0 || activity_list) {
        out->activities = cJSON_CreateObject();
        cJSON_AddItemToObject(out->activities, "activities", out_acts_arr);
        out->activity_count = cJSON_GetArraySize(out_acts_arr);
    } else {
        cJSON_Delete(out_acts_arr);
    }

    /* --- Remote maps --- */
    if (map_list) {
        generate_remote_maps(map_list, start_screens, &dev_map, &act_map, out);
    }

    /* --- Time zone --- */
    if (context_json) {
        resolve_stock_timezone(context_json, out->timezone, sizeof(out->timezone), out->warnings);
    }

    cJSON_Delete(start_screens);
    cJSON_Delete(dev_inputs_by_old_id);
    id_map_free(&dev_map);
    id_map_free(&act_map);
    return 0;
}
