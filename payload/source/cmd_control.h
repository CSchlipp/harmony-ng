#ifndef CMD_CONTROL_H
#define CMD_CONTROL_H

/* Sliders and selects of a plugin device (docs/PLUGINS.md "Sliders and selects"): the "kind" of a
 * default_commands or optional_commands entry with its stateField, range, step, unit and options.
 * The manifest is the only source of these fields, so what is read here points into it. */

#include "cJSON.h"
#include "ha_catalog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { CMD_CONTROL_NONE = 0, CMD_CONTROL_SLIDER, CMD_CONTROL_SELECT } cmd_control_kind_t;

typedef struct {
    cmd_control_kind_t kind;
    const char *state_field;  /* "none": drawn without a state */
    double min, max, step;    /* slider, in its own unit; a percentage is 0, 100, 1 */
    const char *unit;         /* NULL for a percentage and for a select */
    const cJSON *options;     /* select: the array of the manifest */
} cmd_control_t;

/* A field that is there and not null */
static inline const cJSON *cmd_control_field(const cJSON *entry, const char *name) {
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(entry, name);
    return field && !cJSON_IsNull(field) ? field : NULL;
}

/* 1 for a text of 1 to max bytes without '<', '>' or control characters */
static inline int cmd_control_text_ok(const cJSON *text, size_t max) {
    if (!cJSON_IsString(text) || !text->valuestring) return 0;
    size_t len = strlen(text->valuestring);
    if (len < 1 || len > max) return 0;
    for (const unsigned char *p = (const unsigned char *)text->valuestring; *p; p++) {
        if (*p < 0x20 || *p == 0x7f || *p == '<' || *p == '>') return 0;
    }
    return 1;
}

/* Reads stateField, or takes the default of the kind. NULL, or what is wrong */
static inline const char *cmd_control_read_state_field(const cJSON *entry, cmd_control_t *out) {
    int slider = out->kind == CMD_CONTROL_SLIDER;
    const char *first = slider ? "level" : "mode", *second = slider ? "volume" : "fan_mode";
    const cJSON *field = cmd_control_field(entry, "stateField");
    out->state_field = slider ? "level" : "none";
    if (!field) return NULL;
    if (!cJSON_IsString(field) || (strcmp(field->valuestring, first) != 0 &&
                                   strcmp(field->valuestring, second) != 0 &&
                                   strcmp(field->valuestring, "none") != 0))
        return slider ? "stateField of a slider must be level, volume or none"
                      : "stateField of a select must be mode, fan_mode or none";
    out->state_field = field->valuestring;
    return NULL;
}

/* Reads range, step and unit of a slider: all three, or a percentage. NULL, or what is wrong */
static inline const char *cmd_control_read_slider(const cJSON *entry, cmd_control_t *out) {
    const cJSON *range = cmd_control_field(entry, "range");
    const cJSON *step = cmd_control_field(entry, "step");
    const cJSON *unit = cmd_control_field(entry, "unit");
    if (cmd_control_field(entry, "options")) return "options are only for a select";

    out->min = 0;
    out->max = 100;
    out->step = 1;
    if (!range && !step && !unit) return NULL;

    const cJSON *low = cJSON_IsArray(range) ? cJSON_GetArrayItem(range, 0) : NULL;
    const cJSON *high = cJSON_IsArray(range) ? cJSON_GetArrayItem(range, 1) : NULL;
    if (range && (cJSON_GetArraySize(range) != 2 || !cJSON_IsNumber(low) || !cJSON_IsNumber(high) ||
                  !(low->valuedouble >= HA_RANGE_MIN) || !(high->valuedouble <= HA_RANGE_MAX) ||
                  !(low->valuedouble < high->valuedouble)))
        return "range must be two numbers from -999 to 9999, the lower one first";

    /* a percentage may say so, for a Hub that knows only the range of a plain command */
    int is_percentage = range && !step && !unit && low->valuedouble == 0 && high->valuedouble == 100;
    if (is_percentage) return NULL;
    if (strcmp(out->state_field, "volume") == 0)
        return "a slider with stateField volume is a percentage: only range [0, 100], no step or unit";
    if (!range || !step || !unit) return "a slider needs range, step and unit together, or none of them";

    /* a remote sends thousandths of the range: a smaller step would get lost */
    double width = high->valuedouble - low->valuedouble;
    if (!cJSON_IsNumber(step) || !(step->valuedouble * 1000 >= width * 0.999999) ||
        !(step->valuedouble <= width * 1.000001))
        return "step must be from a thousandth of the range to all of it";
    if (!cmd_control_text_ok(unit, HA_UNIT_MAX)) return "unit must be 1 to 15 bytes without <, > or control characters";
    out->min = low->valuedouble;
    out->max = high->valuedouble;
    out->step = step->valuedouble;
    out->unit = unit->valuestring;
    return NULL;
}

/* 1 when text is one of the select's options */
static inline int cmd_control_has_option(const cmd_control_t *control, const char *text) {
    const cJSON *option;
    cJSON_ArrayForEach(option, control->options) {
        if (cJSON_IsString(option) && strcmp(option->valuestring, text) == 0) return 1;
    }
    return 0;
}

/* Reads the options of a select. NULL, or what is wrong */
static inline const char *cmd_control_read_select(const cJSON *entry, cmd_control_t *out) {
    const cJSON *options = cmd_control_field(entry, "options");
    if (cmd_control_field(entry, "range") || cmd_control_field(entry, "step") || cmd_control_field(entry, "unit"))
        return "range, step and unit are only for a slider";
    int count = cJSON_IsArray(options) ? cJSON_GetArraySize(options) : 0;
    if (count < 1 || count > HA_MAX_OPTIONS) return "a select needs 1 to 16 options";

    const cJSON *option, *other;
    cJSON_ArrayForEach(option, options) {
        if (!cmd_control_text_ok(option, HA_OPTION_MAX))
            return "options must be 1 to 31 bytes without <, > or control characters";
        for (other = option->next; other; other = other->next) {
            if (cJSON_IsString(other) && strcmp(other->valuestring, option->valuestring) == 0)
                return "options must be distinct";
        }
    }
    out->options = options;
    return NULL;
}

/* Reads one entry of the manifest into out; kind is CMD_CONTROL_NONE for a plain command, whose
 * other fields are not looked at. NULL, or what is wrong with it */
static inline const char *cmd_control_read(const cJSON *entry, cmd_control_t *out) {
    memset(out, 0, sizeof(*out));
    const cJSON *kind = cmd_control_field(entry, "kind");
    if (!kind) return NULL;
    if (cJSON_IsString(kind) && strcmp(kind->valuestring, "slider") == 0) out->kind = CMD_CONTROL_SLIDER;
    else if (cJSON_IsString(kind) && strcmp(kind->valuestring, "select") == 0) out->kind = CMD_CONTROL_SELECT;
    else return "kind must be slider or select";

    const char *why = cmd_control_read_state_field(entry, out);
    if (why) return why;
    return out->kind == CMD_CONTROL_SLIDER ? cmd_control_read_slider(entry, out) : cmd_control_read_select(entry, out);
}

/* Moves value to the slider's nearest step, counted from the start of the range and never past its
 * end. 0 when value is outside the range */
static inline int cmd_control_slider_value(const cmd_control_t *control, double value, double *out) {
    if (!(value >= control->min && value <= control->max)) return 0;
    /* the small addition: half way between two steps goes up, whatever the rounding error */
    long steps = (long)((value - control->min) / control->step + 0.5 + 1e-9);
    while (steps > 0 && control->min + steps * control->step > control->max + control->step * 1e-6) steps--;
    /* 16 + 53 * 0.1 is not quite 21.3: ten digits are more than any step needs */
    char text[40];
    snprintf(text, sizeof(text), "%.10g", control->min + steps * control->step);
    *out = strtod(text, NULL);
    return 1;
}

/* The code a manifest entry's command has on a device: its keyCode, or PLUGIN:<id>:<name> */
static inline void cmd_control_key_code(const cJSON *entry, const char *plugin_id, char *out, size_t out_size) {
    const char *code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "keyCode"));
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "name"));
    if (code && code[0]) snprintf(out, out_size, "%s", code);
    else snprintf(out, out_size, "PLUGIN:%s:%s", plugin_id, name ? name : "");
}

/* What is wrong between a control and the other entries of both lists, or NULL: the Hub finds a
 * control by its keyCode, and a state field can be shown by one control only */
static inline const char *cmd_control_check_unique(const cJSON *dev_def, const char *plugin_id, const cJSON *entry,
                                                   const cmd_control_t *control) {
    static const char *const lists[2] = { "default_commands", "optional_commands" };
    char code[256], other_code[256];
    cmd_control_key_code(entry, plugin_id, code, sizeof(code));
    for (int i = 0; i < 2; i++) {
        const cJSON *list = cJSON_GetObjectItemCaseSensitive(dev_def, lists[i]), *other;
        cJSON_ArrayForEach(other, (cJSON_IsArray(list) ? list : NULL)) {
            cmd_control_t other_control;
            if (other == entry) continue;
            cmd_control_key_code(other, plugin_id, other_code, sizeof(other_code));
            if (strcmp(code, other_code) == 0) return "its keyCode is used twice";
            if (cmd_control_read(other, &other_control) || other_control.kind == CMD_CONTROL_NONE) continue;
            if (strcmp(control->state_field, "none") != 0 &&
                strcmp(control->state_field, other_control.state_field) == 0)
                return "its stateField is used twice (use \"none\" for a control without a state)";
        }
    }
    return NULL;
}

/* All rules for one entry of a manifest at the install. NULL, or what is wrong with it */
static inline const char *cmd_control_check_entry(const cJSON *dev_def, const char *plugin_id, const cJSON *entry) {
    cmd_control_t control;
    const char *why = cmd_control_read(entry, &control);
    if (why || control.kind == CMD_CONTROL_NONE) return why;
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(entry, "name");
    const char *transport = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "transport"));
    if (!cJSON_IsString(name) || !name->valuestring[0]) return "a slider or select needs a name";
    if (cJSON_GetObjectItemCaseSensitive(entry, "macroSteps") || (transport && strcmp(transport, "macro") == 0))
        return "a command sequence cannot have a kind";
    if (cJSON_GetObjectItemCaseSensitive(entry, "irKeyCode"))
        return "irKeyCode cannot be used with a kind: an infrared code cannot carry the value";
    return cmd_control_check_unique(dev_def, plugin_id, entry, &control);
}

#endif
