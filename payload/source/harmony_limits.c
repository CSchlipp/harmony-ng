#include "harmony_limits.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>

#ifndef HARMONY_LIMITS_NO_CJSON
#include "cJSON.h"
#endif

static unsigned detect_ram_mb(void) {
    struct sysinfo si;
    if (sysinfo(&si) != 0 || !si.mem_unit) return 0;
    uint64_t kib = (uint64_t)si.totalram * (uint64_t)si.mem_unit / 1024ULL;
    if (kib >= 24576 && kib <= 32768) return 32;
    if (kib >= 57344 && kib <= 65536) return 64;
    if (kib > 65536) return (unsigned)(kib / 1024ULL);
    return 0;
}

uint64_t platform_storage_total_bytes(void) {
#ifdef TEST_HARNESS
    const char *env = getenv("HARMONY_STORAGE_TOTAL_BYTES");
    if (env && env[0]) {
        char *end = NULL;
        unsigned long long v = strtoull(env, &end, 10);
        if (end && end != env && *end == '\0') return (uint64_t)v;
    }
#endif
    struct statvfs st;
    if (statvfs("/data", &st) != 0) {
        if (statvfs("/", &st) != 0) return 0;
    }
    uint64_t bsz = st.f_frsize ? (uint64_t)st.f_frsize : (uint64_t)st.f_bsize;
    if (!bsz || !st.f_blocks) return 0;
    return (uint64_t)st.f_blocks * bsz;
}

int platform_storage_large(void) {
    return platform_storage_total_bytes() > STORAGE_LARGE_THRESHOLD_BYTES;
}

static size_t clamp_size(int val, size_t lo, size_t hi, size_t fallback) {
    if (val <= 0) return fallback;
    size_t s = (size_t)val;
    if (s < lo) return lo;
    if (s > hi) return hi;
    return s;
}

void harmony_limits_compute(struct harmony_effective_limits *out,
                            int custom_icon_max_bytes_cfg,
                            int custom_icon_max_count_cfg,
                            int custom_icon_max_total_cfg,
                            unsigned ram_mb) {
    if (!out) return;
    if (ram_mb == 0) ram_mb = detect_ram_mb();
    uint64_t total = platform_storage_total_bytes();
    int large = total > STORAGE_LARGE_THRESHOLD_BYTES;
    int low_ram = (ram_mb > 0 && ram_mb <= 32);

    out->storage_large = large;
    out->storage_total_bytes = total;
    out->storage_threshold_bytes = STORAGE_LARGE_THRESHOLD_BYTES;
    out->ram_mb = ram_mb;

    if (large) {
        out->config_file_max_bytes = low_ram ? CONFIG_FILE_MAX_BYTES_LARGE_LOWRAM
                                             : CONFIG_FILE_MAX_BYTES_LARGE;
        out->config_devices_read_max = low_ram ? CONFIG_DEVICES_READ_MAX_BYTES
                                               : CONFIG_DEVICES_READ_MAX_BYTES_LARGE;
        out->config_activities_read_max = low_ram ? CONFIG_ACTIVITIES_READ_MAX_BYTES
                                                  : CONFIG_ACTIVITIES_READ_MAX_BYTES_LARGE;
        out->config_settings_read_max = CONFIG_SETTINGS_READ_MAX_BYTES_LARGE;
        out->config_mqtt_read_max = CONFIG_MQTT_READ_MAX_BYTES_LARGE;
        out->config_users_read_max = CONFIG_USERS_READ_MAX_BYTES_LARGE;
        out->remote_map_file_max = REMOTE_MAP_FILE_MAX_LARGE;
        out->custom_icon_max_count = CUSTOM_ICONS_MAX_COUNT_LARGE;
        out->custom_icon_max_total = CUSTOM_ICONS_MAX_TOTAL_LARGE;
        out->custom_icon_registry_max = CUSTOM_ICON_REGISTRY_MAX_BYTES_LARGE;
        out->plugin_upload_max_bytes = low_ram ? HTTP_BODY_MAX_LARGE
                                               : PLUGIN_UPLOAD_MAX_BYTES_LARGE;
        out->fetch_archive_max_bytes = low_ram ? FETCH_ARCHIVE_MAX_BYTES
                                               : FETCH_ARCHIVE_MAX_BYTES_LARGE;
        out->plugin_flash_reserve = PLUGIN_FLASH_RESERVE_LARGE;
        out->gw_storage_max = GW_STORAGE_MAX_LARGE;
        out->backup_file_read_max = low_ram ? BACKUP_FILE_READ_MAX
                                            : BACKUP_FILE_READ_MAX_LARGE;
        out->backup_export_devices_max = low_ram ? BACKUP_EXPORT_DEVICES_MAX
                                                 : BACKUP_EXPORT_DEVICES_MAX_LARGE;
        out->bt_keys_max = BT_KEYS_MAX_LARGE;
        out->gist_file_max = low_ram ? GIST_FILE_MAX : GIST_FILE_MAX_LARGE;
        out->http_body_max_large = low_ram ? HTTP_BODY_MAX_LARGE : HTTP_BODY_MAX_LARGE_BIG;
        out->http_body_max_sealed = low_ram ? HTTP_BODY_MAX_SEALED : HTTP_BODY_MAX_SEALED_BIG;
        out->ir_tables_max_bytes = IR_TABLES_MAX_BYTES_LARGE;
        out->catalog_max_bytes = CATALOG_MAX_BYTES_LARGE;
        out->http_tokens_file_max = HTTP_TOKENS_FILE_MAX_LARGE;
        out->ssh_keys_file_max = SSH_KEYS_FILE_MAX_LARGE;
    } else {
        out->config_file_max_bytes = CONFIG_FILE_MAX_BYTES;
        out->config_devices_read_max = CONFIG_DEVICES_READ_MAX_BYTES;
        out->config_activities_read_max = CONFIG_ACTIVITIES_READ_MAX_BYTES;
        out->config_settings_read_max = CONFIG_SETTINGS_READ_MAX_BYTES;
        out->config_mqtt_read_max = CONFIG_MQTT_READ_MAX_BYTES;
        out->config_users_read_max = CONFIG_USERS_READ_MAX_BYTES;
        out->remote_map_file_max = REMOTE_MAP_FILE_MAX;
        out->custom_icon_max_count = CUSTOM_ICONS_MAX_COUNT;
        out->custom_icon_max_total = CUSTOM_ICONS_MAX_TOTAL;
        out->custom_icon_registry_max = CUSTOM_ICON_REGISTRY_MAX_BYTES;
        out->plugin_upload_max_bytes = PLUGIN_UPLOAD_MAX_BYTES;
        out->fetch_archive_max_bytes = FETCH_ARCHIVE_MAX_BYTES;
        out->plugin_flash_reserve = PLUGIN_FLASH_RESERVE;
        out->gw_storage_max = GW_STORAGE_MAX;
        out->backup_file_read_max = BACKUP_FILE_READ_MAX;
        out->backup_export_devices_max = BACKUP_EXPORT_DEVICES_MAX;
        out->bt_keys_max = BT_KEYS_MAX;
        out->gist_file_max = GIST_FILE_MAX;
        out->http_body_max_large = HTTP_BODY_MAX_LARGE;
        out->http_body_max_sealed = HTTP_BODY_MAX_SEALED;
        out->ir_tables_max_bytes = IR_TABLES_MAX_BYTES;
        out->catalog_max_bytes = CATALOG_MAX_BYTES;
        out->http_tokens_file_max = HTTP_TOKENS_FILE_MAX;
        out->ssh_keys_file_max = SSH_KEYS_FILE_MAX;
    }

    /* Per-icon byte size is ALWAYS capped at 16 KB (HARMONY_HARD_RF_ICON_MAX_BYTES).
     * Users may lower it (4 KB..16 KB), never raise it above 16 KB. */
    out->custom_icon_max_bytes = clamp_size(custom_icon_max_bytes_cfg,
                                            CUSTOM_ICON_MIN_BYTES,
                                            CUSTOM_ICON_MAX_BYTES,
                                            CUSTOM_ICON_MAX_BYTES);

    /* Icon count and total bytes accept user overrides only on large (>1 GiB) storage. */
    if (large) {
        out->custom_icon_max_count = clamp_size(custom_icon_max_count_cfg,
                                                CUSTOM_ICONS_MIN_COUNT,
                                                CUSTOM_ICONS_MAX_COUNT_LARGE,
                                                CUSTOM_ICONS_MAX_COUNT_LARGE);
        out->custom_icon_max_total = clamp_size(custom_icon_max_total_cfg,
                                                CUSTOM_ICONS_MIN_TOTAL,
                                                CUSTOM_ICONS_MAX_TOTAL_HARD,
                                                CUSTOM_ICONS_MAX_TOTAL_LARGE);
    }

    /* If a user configured a smaller count/total on flash, still honor reductions. */
    if (!large) {
        if (custom_icon_max_count_cfg >= CUSTOM_ICONS_MIN_COUNT &&
            (size_t)custom_icon_max_count_cfg < out->custom_icon_max_count) {
            out->custom_icon_max_count = (size_t)custom_icon_max_count_cfg;
        }
        if (custom_icon_max_total_cfg >= CUSTOM_ICONS_MIN_TOTAL &&
            (size_t)custom_icon_max_total_cfg < out->custom_icon_max_total) {
            out->custom_icon_max_total = (size_t)custom_icon_max_total_cfg;
        }
    }

    out->max_ir_devices = MAX_IR_DEVICES;
    out->max_activities = MAX_ACTIVITIES;
    out->rf_max_activities = RF_MAX_ACTIVITIES;
    out->rf_max_devices = RF_MAX_DEVICES;
    out->rf_cmd_max = HARMONY_HARD_RF_CMD_MAX;
    out->rf_button_list_max = RF_BUTTON_LIST_MAX;
    out->rf_act_pages_max = RF_ACT_PAGES_MAX;
    out->rf_act_page_name_bytes = RF_ACT_PAGE_NAME_SIZE - 1;
    out->max_activity_steps = MAX_ACTIVITY_STEPS;
    out->max_input_targets = MAX_INPUT_TARGETS;
    out->ha_max_devices = HA_MAX_DEVICES;
    out->ha_max_commands = HA_MAX_COMMANDS;
    out->ha_max_options = HA_MAX_OPTIONS;
    out->max_http_users = MAX_HTTP_USERS;
    out->max_auth_sessions = MAX_AUTH_SESSIONS;
    out->macro_steps_max = MACRO_STEPS_MAX;
    out->device_delay_max_ms = DEVICE_DELAY_MAX_MS;
    out->step_delay_max_ms = STEP_DELAY_MAX_MS;
    out->hw_hold_max_ms = HW_HOLD_MAX_MS;
    out->sleep_timer_max_minutes = SLEEP_TIMER_MAX_MINUTES;
    out->step_cond_leaves = STEP_COND_LEAVES;
    out->step_cond_wait_max_ms = STEP_COND_WAIT_MAX_MS;
}

size_t harmony_effective_config_max(void) {
    struct harmony_effective_limits lim;
    harmony_limits_compute(&lim, 0, 0, 0, detect_ram_mb());
    return lim.config_file_max_bytes;
}

size_t harmony_effective_map_max(void) {
    struct harmony_effective_limits lim;
    harmony_limits_compute(&lim, 0, 0, 0, detect_ram_mb());
    return lim.remote_map_file_max;
}

#ifndef HARMONY_LIMITS_NO_CJSON
struct cJSON *harmony_limits_to_json(const struct harmony_effective_limits *lim,
                                     int custom_icon_max_bytes_cfg,
                                     int custom_icon_max_count_cfg,
                                     int custom_icon_max_total_cfg) {
    cJSON *root = cJSON_CreateObject();
    if (!root || !lim) return root;

    cJSON_AddStringToObject(root, "platform", PLATFORM_NAME);
    cJSON_AddBoolToObject(root, "storage_large", lim->storage_large ? 1 : 0);
    cJSON_AddNumberToObject(root, "storage_total_bytes", (double)lim->storage_total_bytes);
    cJSON_AddNumberToObject(root, "storage_threshold_bytes", (double)lim->storage_threshold_bytes);
    if (lim->ram_mb) cJSON_AddNumberToObject(root, "ram_mb", (double)lim->ram_mb);

    cJSON *eff = cJSON_CreateObject();
    cJSON_AddNumberToObject(eff, "config_file_max_bytes", (double)lim->config_file_max_bytes);
    cJSON_AddNumberToObject(eff, "config_devices_read_max", (double)lim->config_devices_read_max);
    cJSON_AddNumberToObject(eff, "config_activities_read_max", (double)lim->config_activities_read_max);
    cJSON_AddNumberToObject(eff, "config_settings_read_max", (double)lim->config_settings_read_max);
    cJSON_AddNumberToObject(eff, "config_mqtt_read_max", (double)lim->config_mqtt_read_max);
    cJSON_AddNumberToObject(eff, "config_users_read_max", (double)lim->config_users_read_max);
    cJSON_AddNumberToObject(eff, "remote_map_file_max", (double)lim->remote_map_file_max);
    cJSON_AddNumberToObject(eff, "custom_icon_max_bytes", (double)lim->custom_icon_max_bytes);
    cJSON_AddNumberToObject(eff, "custom_icon_max_count", (double)lim->custom_icon_max_count);
    cJSON_AddNumberToObject(eff, "custom_icon_max_total_bytes", (double)lim->custom_icon_max_total);
    cJSON_AddNumberToObject(eff, "custom_icon_registry_max", (double)lim->custom_icon_registry_max);
    cJSON_AddNumberToObject(eff, "plugin_upload_max_bytes", (double)lim->plugin_upload_max_bytes);
    cJSON_AddNumberToObject(eff, "fetch_archive_max_bytes", (double)lim->fetch_archive_max_bytes);
    cJSON_AddNumberToObject(eff, "plugin_flash_reserve", (double)lim->plugin_flash_reserve);
    cJSON_AddNumberToObject(eff, "gw_storage_max", (double)lim->gw_storage_max);
    cJSON_AddNumberToObject(eff, "backup_file_read_max", (double)lim->backup_file_read_max);
    cJSON_AddNumberToObject(eff, "backup_export_devices_max", (double)lim->backup_export_devices_max);
    cJSON_AddNumberToObject(eff, "bt_keys_max", (double)lim->bt_keys_max);
    cJSON_AddNumberToObject(eff, "gist_file_max", (double)lim->gist_file_max);
    cJSON_AddNumberToObject(eff, "http_body_max_large", (double)lim->http_body_max_large);
    cJSON_AddNumberToObject(eff, "http_body_max_sealed", (double)lim->http_body_max_sealed);
    cJSON_AddNumberToObject(eff, "ir_tables_max_bytes", (double)lim->ir_tables_max_bytes);
    cJSON_AddNumberToObject(eff, "catalog_max_bytes", (double)lim->catalog_max_bytes);
    cJSON_AddNumberToObject(eff, "http_tokens_file_max", (double)lim->http_tokens_file_max);
    cJSON_AddNumberToObject(eff, "ssh_keys_file_max", (double)lim->ssh_keys_file_max);
    cJSON_AddNumberToObject(eff, "max_ir_devices", lim->max_ir_devices);
    cJSON_AddNumberToObject(eff, "max_activities", lim->max_activities);
    cJSON_AddNumberToObject(eff, "rf_max_activities", lim->rf_max_activities);
    cJSON_AddNumberToObject(eff, "rf_max_devices", lim->rf_max_devices);
    cJSON_AddNumberToObject(eff, "rf_cmd_max", lim->rf_cmd_max);
    cJSON_AddNumberToObject(eff, "rf_button_list_max", lim->rf_button_list_max);
    cJSON_AddNumberToObject(eff, "rf_act_pages_max", lim->rf_act_pages_max);
    cJSON_AddNumberToObject(eff, "rf_act_page_name_bytes", lim->rf_act_page_name_bytes);
    cJSON_AddNumberToObject(eff, "max_activity_steps", lim->max_activity_steps);
    cJSON_AddNumberToObject(eff, "max_input_targets", lim->max_input_targets);
    cJSON_AddNumberToObject(eff, "ha_max_devices", lim->ha_max_devices);
    cJSON_AddNumberToObject(eff, "ha_max_commands", lim->ha_max_commands);
    cJSON_AddNumberToObject(eff, "ha_max_options", lim->ha_max_options);
    cJSON_AddNumberToObject(eff, "max_http_users", lim->max_http_users);
    cJSON_AddNumberToObject(eff, "max_auth_sessions", lim->max_auth_sessions);
    cJSON_AddNumberToObject(eff, "macro_steps_max", lim->macro_steps_max);
    cJSON_AddNumberToObject(eff, "device_delay_max_ms", lim->device_delay_max_ms);
    cJSON_AddNumberToObject(eff, "step_delay_max_ms", lim->step_delay_max_ms);
    cJSON_AddNumberToObject(eff, "hw_hold_max_ms", lim->hw_hold_max_ms);
    cJSON_AddNumberToObject(eff, "sleep_timer_max_minutes", lim->sleep_timer_max_minutes);
    cJSON_AddNumberToObject(eff, "step_cond_leaves", lim->step_cond_leaves);
    cJSON_AddNumberToObject(eff, "step_cond_wait_max_ms", lim->step_cond_wait_max_ms);
    cJSON_AddItemToObject(root, "effective", eff);

    cJSON *hard = cJSON_CreateObject();
    cJSON_AddNumberToObject(hard, "rf_max_activities", HARMONY_HARD_RF_MAX_ACTIVITIES);
    cJSON_AddNumberToObject(hard, "rf_button_list_max", HARMONY_HARD_RF_BUTTON_LIST_MAX);
    cJSON_AddNumberToObject(hard, "rf_cmd_max", HARMONY_HARD_RF_CMD_MAX);
    cJSON_AddNumberToObject(hard, "rf_icon_max_bytes", HARMONY_HARD_RF_ICON_MAX_BYTES);
    cJSON_AddNumberToObject(hard, "rf_act_pages_max", HARMONY_HARD_RF_ACT_PAGES_MAX);
    cJSON_AddNumberToObject(hard, "rf_act_page_name_bytes", HARMONY_HARD_RF_ACT_PAGE_NAME - 1);
    cJSON_AddNumberToObject(hard, "max_activity_steps", HARMONY_HARD_MAX_ACTIVITY_STEPS);
    cJSON_AddNumberToObject(hard, "remote_slot_max", HARMONY_HARD_REMOTE_SLOT_MAX);
    cJSON_AddItemToObject(root, "hard_ceilings", hard);

    cJSON *cfg = cJSON_CreateObject();
    cJSON_AddNumberToObject(cfg, "custom_icon_max_bytes", custom_icon_max_bytes_cfg);
    cJSON_AddNumberToObject(cfg, "custom_icon_max_count", custom_icon_max_count_cfg);
    cJSON_AddNumberToObject(cfg, "custom_icon_max_total_bytes", custom_icon_max_total_cfg);
    cJSON_AddItemToObject(root, "configured", cfg);

    cJSON *warnings = cJSON_CreateArray();
    if (custom_icon_max_bytes_cfg > HARMONY_HARD_RF_ICON_MAX_BYTES) {
        cJSON_AddItemToArray(warnings, cJSON_CreateString(
            "custom_icon_max_bytes exceeds 16384; clamped to 16384 (remote screen limit)"));
    }
    if (!lim->storage_large && custom_icon_max_count_cfg > (int)CUSTOM_ICONS_MAX_COUNT) {
        cJSON_AddItemToArray(warnings, cJSON_CreateString(
            "custom_icon_max_count exceeds flash default on <= 1 GiB storage; clamped"));
    }
    if (!lim->storage_large && custom_icon_max_total_cfg > (int)CUSTOM_ICONS_MAX_TOTAL) {
        cJSON_AddItemToArray(warnings, cJSON_CreateString(
            "custom_icon_max_total_bytes exceeds flash default on <= 1 GiB storage; clamped"));
    }
    if (lim->max_activities > lim->rf_max_activities) {
        cJSON_AddItemToArray(warnings, cJSON_CreateString(
            "max_activities exceeds rf_max_activities; RF remotes sync only the first 32"));
    }
    cJSON_AddItemToObject(root, "warnings", warnings);

    return root;
}
#endif
