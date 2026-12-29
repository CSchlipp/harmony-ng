#ifndef STOCK_MIGRATE_H
#define STOCK_MIGRATE_H

#include <stddef.h>
#include "cJSON.h"
#include "remote_slots.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int merge; /* 0 = replace existing devices/activities/maps, 1 = merge with existing */
} stock_migrate_opts_t;

typedef struct {
    cJSON *devices;                       /* {"devices": [...]} */
    cJSON *activities;                    /* {"activities": [...]} (NULL if none produced) */
    cJSON *remote_maps[REMOTE_SLOT_MAX];  /* NULL if none for that slot (0-based index = slot-1) */
    int remote_map_count;
    char timezone[64];                    /* canonical Hub IANA name, or "" if none/unknown */
    cJSON *warnings;                      /* array of warning strings */
    int dropped_commands;
    int device_count;                     /* total devices in result */
    int activity_count;                   /* total activities in result */
    int added_devices;
    int added_activities;
    int skipped_devices;
    int skipped_activities;
    int merged;
} stock_migrate_result_t;

/*
 * Convert stock Logitech JSON files into canonical Harmony-NG JSON structures.
 *
 *   device_list        (required): parsed DeviceList.json
 *   activity_list      (optional): parsed ActivityList.json
 *   map_list           (optional): parsed MapList.json
 *   context_json       (optional): parsed Context.json (for Locale time zone)
 *   existing_devices   (optional): current devices.json (used when opts->merge == 1)
 *   existing_activities(optional): current activities.json (used when opts->merge == 1)
 *   opts               (optional): NULL defaults to replace mode (merge = 0)
 *
 * Returns 0 on success (caller must call stock_migrate_result_free(out)),
 * or -1 on invalid input / out of memory (reason written to err if non-NULL).
 */
int stock_migrate_run(const cJSON *device_list,
                      const cJSON *activity_list,
                      const cJSON *map_list,
                      const cJSON *context_json,
                      const cJSON *existing_devices,
                      const cJSON *existing_activities,
                      const stock_migrate_opts_t *opts,
                      stock_migrate_result_t *out,
                      char *err, size_t err_sz);

/*
 * Merge a migrated remote map (src) into an existing remote map (existing).
 * Existing activity/device entries are kept; only missing activity/device ids from src
 * are added. Returns a newly allocated cJSON object (caller frees), or NULL on error.
 */
cJSON *stock_migrate_merge_remote_map(const cJSON *existing, const cJSON *src);

void stock_migrate_result_free(stock_migrate_result_t *res);

#ifdef __cplusplus
}
#endif

#endif /* STOCK_MIGRATE_H */
