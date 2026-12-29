#define _GNU_SOURCE
#include "http_api_sequences.h"
#include "sequence_store.h"
#include "config_store.h"
#include "http_util.h"
#include "bt_route.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void send_seq_error(int client_fd, int code, const char *msg) {
    send_json_error(client_fd, code, msg);
    close(client_fd);
}

static int parse_delete_id(const char *query, const char *body, char *out, size_t out_sz) {
    out[0] = '\0';
    if (query && query[0]) {
        http_query_param(query, "id", out, out_sz);
        if (out[0]) return 1;
    }
    if (body && body[0]) {
        cJSON *p = cJSON_Parse(body);
        if (p) {
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
            if (id && id[0]) snprintf(out, out_sz, "%s", id);
            cJSON_Delete(p);
            if (out[0]) return 1;
        }
    }
    return 0;
}

int http_api_sequences_handle(int client_fd, const char *method, const char *clean_path,
                              const char *query, const char *body, const char *req) {
    (void)req;

    /* GET /api/sequences (optional ?id=<id>) */
    if (strcmp(clean_path, "/api/sequences") == 0 && strcmp(method, "GET") == 0) {
        char id[SEQUENCE_ID_MAX] = {0};
        if (query && query[0]) http_query_param(query, "id", id, sizeof(id));

        if (id[0]) {
            cJSON *seq = sequence_store_get_copy(id);
            if (!seq) {
                send_seq_error(client_fd, 404, "sequence not found");
                return 1;
            }
            cJSON *resp = cJSON_CreateObject();
            cJSON_AddBoolToObject(resp, "ok", 1);
            cJSON_AddItemToObject(resp, "sequence", seq);
            send_cjson_resp(client_fd, 200, resp);
            cJSON_Delete(resp);
            close(client_fd);
            return 1;
        }

        cJSON *doc = sequence_store_list_copy();
        if (!doc) {
            send_seq_error(client_fd, 500, "failed to read sequences");
            return 1;
        }
        cJSON_AddBoolToObject(doc, "ok", 1);
        send_cjson_resp(client_fd, 200, doc);
        cJSON_Delete(doc);
        close(client_fd);
        return 1;
    }

    /* POST /api/sequences (create or update) */
    if (strcmp(clean_path, "/api/sequences") == 0 && strcmp(method, "POST") == 0) {
        cJSON *in = (body && body[0]) ? cJSON_Parse(body) : NULL;
        if (!in || !cJSON_IsObject(in)) {
            cJSON_Delete(in);
            send_seq_error(client_fd, 400, "invalid JSON body");
            return 1;
        }

        cfg_snap_t *snap = NULL;
        const cJSON *devices_root = config_store_devices_acquire(&snap);
        char saved_id[SEQUENCE_ID_MAX] = {0};
        char err[192] = {0};
        cJSON *saved = NULL;
        int rc = sequence_store_save(in, devices_root, saved_id, sizeof(saved_id),
                                     &saved, err, sizeof(err));
        config_store_release(&snap);
        cJSON_Delete(in);

        if (rc != 0) {
            cJSON_Delete(saved);
            int code = (rc == -2) ? 409 : (rc == -1) ? 400 : 500;
            send_seq_error(client_fd, code, err[0] ? err : "failed to save sequence");
            return 1;
        }

        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "ok", 1);
        cJSON_AddStringToObject(resp, "id", saved_id);
        if (saved) cJSON_AddItemToObject(resp, "sequence", saved);
        send_cjson_resp(client_fd, 200, resp);
        cJSON_Delete(resp);
        close(client_fd);
        return 1;
    }

    /* DELETE /api/sequences?id=<id> or POST /api/sequences/delete */
    if ((strcmp(clean_path, "/api/sequences") == 0 && strcmp(method, "DELETE") == 0) ||
        (strcmp(clean_path, "/api/sequences/delete") == 0 && strcmp(method, "POST") == 0)) {
        char id[SEQUENCE_ID_MAX] = {0};
        if (!parse_delete_id(query, body, id, sizeof(id))) {
            send_seq_error(client_fd, 400, "missing sequence id");
            return 1;
        }
        int found = 0;
        if (sequence_store_delete(id, &found) != 0) {
            send_seq_error(client_fd, 500, "failed to delete sequence");
            return 1;
        }
        if (!found) {
            send_seq_error(client_fd, 404, "sequence not found");
            return 1;
        }
        int removed_refs = sequence_store_clean_map_refs(id, HARMONY_DIR);
        if (removed_refs > 0) {
            notify_rf_push_config();
            bt_route_send_all("reload_map");
        }
        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "ok", 1);
        cJSON_AddStringToObject(resp, "id", id);
        cJSON_AddNumberToObject(resp, "removedBindings", removed_refs);
        send_cjson_resp(client_fd, 200, resp);
        cJSON_Delete(resp);
        close(client_fd);
        return 1;
    }

    /* POST /api/sequences/run */
    if (strcmp(clean_path, "/api/sequences/run") == 0 && strcmp(method, "POST") == 0) {
        cJSON *in = (body && body[0]) ? cJSON_Parse(body) : NULL;
        const char *id = in ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(in, "id")) : NULL;
        char seq_id[SEQUENCE_ID_MAX] = {0};
        if (id && id[0]) snprintf(seq_id, sizeof(seq_id), "%s", id);
        cJSON_Delete(in);
        if (!seq_id[0]) {
            send_seq_error(client_fd, 400, "missing sequence id");
            return 1;
        }

        char err[160] = {0};
        int rc = sequence_store_run(seq_id, err, sizeof(err));
        if (rc != 0) {
            int code = (rc == -1) ? 404 : (rc == -2) ? 400 : 409;
            send_seq_error(client_fd, code, err[0] ? err : "failed to run sequence");
            return 1;
        }

        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "ok", 1);
        cJSON_AddStringToObject(resp, "id", seq_id);
        send_cjson_resp(client_fd, 200, resp);
        cJSON_Delete(resp);
        close(client_fd);
        return 1;
    }

    return 0;
}
