#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "stock_migrate.h"

/* Minimal stub for config_sanitize.h helper when compiling standalone */
int press_min_repeats_value(const cJSON *j, int *out) {
    if (!j || !cJSON_IsNumber(j) || j->valueint < 0) return 0;
    if (out) *out = j->valueint > 20 ? 20 : j->valueint;
    return 1;
}

static int stub_test_ok = 0;

static void check_str(const cJSON *obj, const char *key, const char *expected) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!v || !cJSON_IsString(v) || strcmp(v->valuestring, expected) != 0) {
        fprintf(stderr, "FAIL: %s expected '%s', got '%s'\n",
                key, expected, (v && cJSON_IsString(v)) ? v->valuestring : "(null)");
        exit(1);
    }
}

static void check_int(const cJSON *obj, const char *key, int expected) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!v || !cJSON_IsNumber(v) || v->valueint != expected) {
        fprintf(stderr, "FAIL: %s expected %d, got %d\n",
                key, expected, (v && cJSON_IsNumber(v)) ? v->valueint : -999999);
        exit(1);
    }
}

static void test_replace_full(void) {
    const char *dev_json =
        "{"
        "  \"DevicesWithFeatures\": ["
        "    {"
        "      \"Device\": {"
        "        \"Id-\": \"12345678\","
        "        \"Name\": \"Living TV\","
        "        \"Manufacturer\": \"Sony\","
        "        \"Model\": \"XBR\","
        "        \"Transport\": 1,"
        "        \"ControlPort\": 0,"
        "        \"PressMinRepeats\": 2"
        "      },"
        "      \"Commands\": ["
        "        {\"Name\": \"PowerOn\", \"Id\": 1, \"KeyCode\": \"0x01\", \"TransportType\": 1},"
        "        {\"Name\": \"HDMI1\", \"Id\": 2, \"KeyCode\": \"0x02\", \"TransportType\": 1},"
        "        {\"Name\": \"VolumeUp\", \"Id\": 3, \"KeyCode\": \"0x03\", \"TransportType\": 1},"
        "        {\"Name\": \"1\", \"Id\": 4, \"KeyCode\": \"0x11\", \"TransportType\": 1}"
        "      ],"
        "      \"Features\": ["
        "        {\"__type\": \"PowerFeature\", \"PowerOnDelay\": 2000, \"IsPowerAlwaysOn\": false,"
        "         \"PowerOnActions\": [{\"CommandName\": \"PowerOn\"}]},"
        "        {\"__type\": \"InputFeature\", \"Inputs\": ["
        "          {\"Name\": \"HDMI 1\", \"Actions\": [{\"CommandName\": \"HDMI1\"}]}"
        "        ]}"
        "      ]"
        "    },"
        "    {"
        "      \"Device\": {"
        "        \"Id-\": \"87654321\","
        "        \"Name\": \"Shield\","
        "        \"Manufacturer\": \"NVIDIA\","
        "        \"Model\": \"Shield\","
        "        \"Transport\": 32,"
        "        \"BTAddress\": \"AA:BB:CC:DD:EE:FF\""
        "      },"
        "      \"Commands\": ["
        "        {\"Name\": \"OK\", \"Id\": 10, \"KeyCode\": \"G:HID 16 Bit:()(0708001E)():1\", \"TransportType\": 32},"
        "        {\"Name\": \"ClassicOnly\", \"Id\": 11, \"KeyCode\": \"0xFF\", \"TransportType\": 8}"
        "      ]"
        "    }"
        "  ]"
        "}";

    const char *act_json =
        "{"
        "  \"Activities\": ["
        "    {\"Activity\": {\"Id-\": \"-1\", \"Name\": \"PowerOff\", \"ActivityOrder\": 0}},"
        "    {\"Activity\": {"
        "      \"Id-\": \"555555\","
        "      \"Name\": \"Watch TV\","
        "      \"SuggestedDisplay\": \"WatchTV\","
        "      \"StartScreen\": \"Favorites\","
        "      \"Roles\": [{\"DeviceId-\": \"12345678\", \"SelectedInput\": \"HDMI 1\"}],"
        "      \"EnterActions\": [{\"__type\": \"DelayActivityAction\", \"Delay\": 500}],"
        "      \"LeaveActions\": []"
        "    }}"
        "  ]"
        "}";

    const char *map_json =
        "{"
        "  \"ButtonMaps\": ["
        "    {"
        "      \"ButtonMapIdentifier\": \"16417Activity555555\","
        "      \"Buttons\": ["
        "        {\"__type\": \"HardRemoteButton\", \"ButtonKey\": \"PrevChannel\","
        "         \"ButtonAction\": {\"DeviceId-\": \"12345678\", \"CommandName\": \"HDMI1\"}},"
        "        {\"__type\": \"SoftRemoteButton\", \"FunctionGroupType\": 2,"
        "         \"TextOnRemote\": \"1\","
        "         \"ButtonAction\": {\"DeviceId-\": \"12345678\", \"CommandName\": \"1\"}},"
        "        {\"__type\": \"SoftRemoteButton\", \"FunctionGroupType\": 1,"
        "         \"TextOnRemote\": \"VeryLongButtonLabel\","
        "         \"ButtonAction\": {\"DeviceId-\": \"12345678\", \"CommandName\": \"VolumeUp\"}}"
        "      ]"
        "    },"
        "    {"
        "      \"ButtonMapIdentifier\": \"16422Root\","
        "      \"Buttons\": ["
        "        {\"__type\": \"HardRemoteButton\", \"ButtonKey\": \"WatchTVActivity\","
        "         \"ButtonAction\": {\"__type\": \"StartActivityAction\", \"ActivityId-\": \"555555\"}},"
        "        {\"__type\": \"HardRemoteButton\", \"ButtonKey\": \"VolumeUp\","
        "         \"ButtonAction\": {\"DeviceId-\": \"12345678\", \"CommandName\": \"VolumeUp\"}}"
        "      ]"
        "    }"
        "  ]"
        "}";

    const char *ctx_json = "{\"Locale\": {\"UserTimeZone\": \"europe/kiev\", \"TimeZone\": \"utc\"}}";

    cJSON *dl = cJSON_Parse(dev_json);
    cJSON *al = cJSON_Parse(act_json);
    cJSON *ml = cJSON_Parse(map_json);
    cJSON *cx = cJSON_Parse(ctx_json);
    assert(dl && al && ml && cx);

    stock_migrate_result_t res;
    char err[128] = {0};
    int rc = stock_migrate_run(dl, al, ml, cx, NULL, NULL, NULL, &res, err, sizeof(err));
    assert(rc == 0);
    assert(res.device_count == 2);
    assert(res.added_devices == 2);
    assert(res.skipped_devices == 0);
    assert(res.dropped_commands == 1);
    assert(res.activity_count == 2);
    assert(res.remote_map_count == 2);
    assert(strcmp(res.timezone, "Europe/Kyiv") == 0);

    const cJSON *devs = cJSON_GetObjectItemCaseSensitive(res.devices, "devices");
    const cJSON *tv = cJSON_GetArrayItem(devs, 0);
    const cJSON *shield = cJSON_GetArrayItem(devs, 1);
    check_str(tv, "id", "1");
    check_str(tv, "type", "IR");
    check_int(tv, "controlPort", 0x80);
    check_int(tv, "pressMinRepeats", 2);
    check_str(shield, "id", "2");
    check_str(shield, "type", "BT");

    /* HID win+1 conversion + auto Connect/Disconnect */
    const cJSON *scmds = cJSON_GetObjectItemCaseSensitive(shield, "commands");
    assert(cJSON_GetArraySize(scmds) == 3);
    check_str(cJSON_GetArrayItem(scmds, 0), "keyCode", "win+1");
    check_str(cJSON_GetArrayItem(scmds, 1), "name", "Connect");
    check_str(cJSON_GetArrayItem(scmds, 2), "name", "Disconnect");

    /* Watch TV activity has prepended input step + delay step */
    const cJSON *acts = cJSON_GetObjectItemCaseSensitive(res.activities, "activities");
    const cJSON *wtv = cJSON_GetArrayItem(acts, 1);
    check_str(wtv, "id", "1");
    const cJSON *start = cJSON_GetObjectItemCaseSensitive(wtv, "startSequence");
    assert(cJSON_GetArraySize(start) == 2);
    check_str(cJSON_GetArrayItem(start, 0), "command", "HDMI1");
    check_str(cJSON_GetArrayItem(start, 0), "deviceId", "1");
    check_str(cJSON_GetArrayItem(start, 1), "type", "Delay");

    /* Touchscreen map sorted to slot 1 */
    const cJSON *m0_acts = cJSON_GetObjectItemCaseSensitive(res.remote_maps[0], "activities");
    const cJSON *m0_a1 = cJSON_GetObjectItemCaseSensitive(m0_acts, "1");
    assert(cJSON_GetObjectItemCaseSensitive(m0_a1, "Back") != NULL);
    assert(cJSON_GetObjectItemCaseSensitive(m0_a1, "Number1") != NULL);
    check_str(m0_a1, "startPage", "numpad");
    const cJSON *sbtns = cJSON_GetObjectItemCaseSensitive(m0_a1, "screen_buttons");
    assert(cJSON_GetArraySize(sbtns) == 1);
    check_str(cJSON_GetArrayItem(sbtns, 0), "label", "VeryLongButt");

    /* Root map keeps activity_start, drops device VolumeUp */
    const cJSON *m1_acts = cJSON_GetObjectItemCaseSensitive(res.remote_maps[1], "activities");
    const cJSON *m1_root = cJSON_GetObjectItemCaseSensitive(m1_acts, "-1");
    assert(cJSON_GetObjectItemCaseSensitive(m1_root, "WatchTVActivity") != NULL);
    assert(cJSON_GetObjectItemCaseSensitive(m1_root, "VolumeUp") == NULL);

    stock_migrate_result_free(&res);
    cJSON_Delete(dl);
    cJSON_Delete(al);
    cJSON_Delete(ml);
    cJSON_Delete(cx);
    stub_test_ok++;
    printf("PASS: test_replace_full\n");
}

static void test_merge_mode(void) {
    const char *existing_devs_json =
        "{\"devices\": [{\"id\": \"5\", \"name\": \"Living TV\", \"type\": \"IR\"}]}";
    const char *existing_acts_json =
        "{\"activities\": [{\"id\": \"-1\", \"name\": \"PowerOff\"}, {\"id\": \"3\", \"name\": \"Movies\"}]}";
    const char *dev_json =
        "{\"DevicesWithFeatures\": ["
        "  {\"Device\": {\"Id-\": \"1001\", \"Name\": \"living tv\", \"Transport\": 1}, \"Commands\": []},"
        "  {\"Device\": {\"Id-\": \"1002\", \"Name\": \"Roku\", \"Manufacturer\": \"Roku\", \"Model\": \"Ultra\", \"Transport\": 64},"
        "   \"Commands\": [{\"Name\": \"Home\", \"TransportType\": 64}]}"
        "]}";
    const char *act_json =
        "{\"Activities\": ["
        "  {\"Activity\": {\"Id-\": \"-1\", \"Name\": \"PowerOff\"}},"
        "  {\"Activity\": {\"Id-\": \"200\", \"Name\": \"Stream\", \"Roles\": [{\"DeviceId-\": \"1001\"}, {\"DeviceId-\": \"1002\"}]}}"
        "]}";

    cJSON *ed = cJSON_Parse(existing_devs_json);
    cJSON *ea = cJSON_Parse(existing_acts_json);
    cJSON *dl = cJSON_Parse(dev_json);
    cJSON *al = cJSON_Parse(act_json);
    assert(ed && ea && dl && al);

    stock_migrate_opts_t opts = { .merge = 1 };
    stock_migrate_result_t res;
    int rc = stock_migrate_run(dl, al, NULL, NULL, ed, ea, &opts, &res, NULL, 0);
    assert(rc == 0);
    assert(res.device_count == 2);
    assert(res.added_devices == 1);
    assert(res.skipped_devices == 1);
    assert(res.activity_count == 3);
    assert(res.added_activities == 1);
    assert(res.skipped_activities == 1);

    const cJSON *devs = cJSON_GetObjectItemCaseSensitive(res.devices, "devices");
    check_str(cJSON_GetArrayItem(devs, 0), "id", "5");
    check_str(cJSON_GetArrayItem(devs, 1), "id", "6");
    check_str(cJSON_GetArrayItem(devs, 1), "type", "plugin:roku-ecp");

    const cJSON *acts = cJSON_GetObjectItemCaseSensitive(res.activities, "activities");
    const cJSON *stream = cJSON_GetArrayItem(acts, 2);
    check_str(stream, "id", "4");
    const cJSON *dids = cJSON_GetObjectItemCaseSensitive(stream, "deviceIds");
    assert(strcmp(cJSON_GetArrayItem(dids, 0)->valuestring, "5") == 0);
    assert(strcmp(cJSON_GetArrayItem(dids, 1)->valuestring, "6") == 0);

    /* Remote map merge keeps existing entries and adds new ones */
    cJSON *emap = cJSON_Parse("{\"activities\": {\"3\": {\"Play\": {\"deviceId\": \"5\", \"command\": \"Play\"}}}, \"devices\": {}}");
    cJSON *smap = cJSON_Parse("{\"activities\": {\"3\": {\"Stop\": {}}, \"4\": {\"Home\": {}}}, \"devices\": {\"6\": {}}}");
    cJSON *merged = stock_migrate_merge_remote_map(emap, smap);
    const cJSON *ma = cJSON_GetObjectItemCaseSensitive(merged, "activities");
    assert(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(ma, "3"), "Play") != NULL);
    assert(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(ma, "3"), "Stop") == NULL);
    assert(cJSON_GetObjectItemCaseSensitive(ma, "4") != NULL);
    assert(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(merged, "devices"), "6") != NULL);
    cJSON_Delete(merged);
    cJSON_Delete(emap);
    cJSON_Delete(smap);

    stock_migrate_result_free(&res);
    cJSON_Delete(ed);
    cJSON_Delete(ea);
    cJSON_Delete(dl);
    cJSON_Delete(al);
    stub_test_ok++;
    printf("PASS: test_merge_mode\n");
}

static void test_invalid_input(void) {
    stock_migrate_result_t res;
    char err[128] = {0};
    cJSON *bad = cJSON_Parse("{\"foo\": 1}");
    assert(stock_migrate_run(bad, NULL, NULL, NULL, NULL, NULL, NULL, &res, err, sizeof(err)) == -1);
    assert(strlen(err) > 0);
    cJSON_Delete(bad);
    stub_test_ok++;
    printf("PASS: test_invalid_input\n");
}

int main(void) {
    test_replace_full();
    test_merge_mode();
    test_invalid_input();
    printf("ALL %d stock_migrate tests passed.\n", stub_test_ok);
    return 0;
}
