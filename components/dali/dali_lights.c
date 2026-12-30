#include "dali_lights.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "dali_dim_curve.h"

_Static_assert(sizeof(DaliLightDef) == 40u, "DaliLightDef is a stored record");

/* ---------------------------------------------------------------------------
 * Names
 * --------------------------------------------------------------------------*/

bool dali_light_name_valid(const char *name, const char **why)
{
    const char *fault = NULL;
    size_t len = name != NULL ? strnlen(name, DALI_LIGHT_NAME_MAX + 1u) : 0u;
    if (len == 0u) {
        fault = "a light needs a name";
    } else if (len > DALI_LIGHT_NAME_MAX) {
        fault = "a name is at most 31 characters";
    } else if (name[0] == ' ' || name[len - 1u] == ' ') {
        fault = "a name does not start or end with a space";
    } else {
        for (size_t i = 0u; i < len && fault == NULL; i++) {
            unsigned char c = (unsigned char)name[i];
            if (c < 0x20u || c > 0x7Eu) {
                fault = "a name is plain ASCII; Home Assistant can show another";
            } else if (c == '/' || c == '"' || c == '\\') {
                fault = "a name cannot hold / \" or \\";
            }
        }
    }
    if (why != NULL) *why = fault;
    return fault == NULL;
}

bool dali_light_name_from(const DaliCliTokens *t, uint8_t first,
                          char out[DALI_LIGHT_NAME_MAX + 1u], const char **why)
{
    char name[DALI_LIGHT_NAME_MAX + 2u];   /* one more, to see it run over */
    size_t len = 0u;
    memset(name, 0, sizeof(name));
    for (uint8_t i = first; i < t->count; i++) {
        int n = snprintf(name + len, sizeof(name) - len, "%s%s", i > first ? " " : "",
                         t->tok[i]);
        if (n < 0 || (size_t)n >= sizeof(name) - len) {
            len = sizeof(name) - 1u;
            break;
        }
        len += (size_t)n;
    }
    if (len > DALI_LIGHT_NAME_MAX) {
        if (why != NULL) *why = "a name is at most 31 characters";
        return false;
    }
    if (!dali_light_name_valid(name, why)) return false;
    memset(out, 0, DALI_LIGHT_NAME_MAX + 1u);
    memcpy(out, name, len);
    return true;
}

static char simple(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ? c : '_';
}

bool dali_light_names_clash(const char *a, const char *b)
{
    while (*a != '\0' && simple(*a) == simple(*b) && *b != '\0') {
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* ---------------------------------------------------------------------------
 * One light
 * --------------------------------------------------------------------------*/

DaliLightDef dali_light_def_for(DaliTarget target)
{
    DaliLightDef def;
    memset(&def, 0, sizeof(def));
    def.target_type = (uint8_t)target.type;
    def.target_address = target.type == DALI_ADDR_BROADCAST ? 0u : target.address;
    def.query_address = DALI_LIGHT_NO_QUERY;
    def.curve = DALI_LIGHT_CURVE_AUTO;
    return def;
}

static const char *def_fault(const DaliLightDef *d)
{
    switch (d->target_type) {
        case DALI_ADDR_SHORT:
            if (d->target_address > DALI_MAX_SHORT_ADDRESS) return "a short address is 0-63";
            break;
        case DALI_ADDR_GROUP:
            if (d->target_address > DALI_MAX_GROUP) return "a group is 0-15";
            break;
        case DALI_ADDR_BROADCAST:
            if (d->target_address != 0u) return "broadcast has no address";
            break;
        default:
            return "no such target";
    }
    if (d->query_address != DALI_LIGHT_NO_QUERY && d->query_address > DALI_MAX_SHORT_ADDRESS) {
        return "a query address is 0-63";
    }
    if (d->min_level == DALI_DAPC_MASK_LEVEL || d->max_level == DALI_DAPC_MASK_LEVEL) {
        return "a level is 1-254";
    }
    if (d->min_level != 0u && d->max_level != 0u && d->min_level > d->max_level) {
        return "min is above max";
    }
    if (d->curve != DALI_LIGHT_CURVE_AUTO && d->curve != DALI_DIM_CURVE_STANDARD &&
        d->curve != DALI_DIM_CURVE_LINEAR) {
        return "no such dimming curve";
    }
    if (d->member_groups != 0u && d->target_type != DALI_ADDR_SHORT) {
        return "groups= is for a light on one address";
    }
    return NULL;
}

bool dali_light_def_valid(const DaliLightDef *def, const char **why)
{
    const char *fault = NULL;
    if (def == NULL) {
        fault = "no light";
    } else if (memchr(def->name, '\0', sizeof(def->name)) == NULL) {
        fault = "a name is at most 31 characters";
    } else if (dali_light_name_valid(def->name, &fault)) {
        fault = def_fault(def);
    }
    if (why != NULL) *why = fault;
    return fault == NULL;
}

bool dali_light_same_target(const DaliLightDef *a, const DaliLightDef *b)
{
    return a->target_type == b->target_type && a->target_address == b->target_address;
}

/* "auto" is 0, which no level is. */
static bool parse_level(const char *text, uint8_t *out)
{
    if (strcmp(text, "auto") == 0) {
        *out = 0u;
        return true;
    }
    uint8_t level;
    if (!dali_cli_parse_u8(text, DALI_DAPC_MAX_LEVEL, &level) || level == 0u) return false;
    *out = level;
    return true;
}

/* "0,2,5" or "none". */
static bool parse_groups(const char *text, uint16_t *out)
{
    uint16_t groups = 0u;
    if (strcmp(text, "none") == 0) {
        *out = 0u;
        return true;
    }
    for (;;) {
        char number[4];
        size_t len = strcspn(text, ",");
        uint8_t group;
        if (len == 0u || len >= sizeof(number)) return false;
        memcpy(number, text, len);
        number[len] = '\0';
        if (!dali_cli_parse_u8(number, DALI_MAX_GROUP, &group)) return false;
        groups |= (uint16_t)(1u << group);
        if (text[len] == '\0') break;
        text += len + 1u;
    }
    *out = groups;
    return true;
}

bool dali_light_set_option(DaliLightDef *def, const char *text, const char **why)
{
    const char *fault = NULL;
    const char *value = strchr(text, '=');
    const size_t key = value != NULL ? (size_t)(value - text) : 0u;
    if (value != NULL) value++;
#define IS(name) (key == sizeof(name) - 1u && memcmp(text, name, sizeof(name) - 1u) == 0)
    if (IS("to")) {
        DaliTarget target;
        if (dali_cli_parse_target(value, &target)) {
            def->target_type = (uint8_t)target.type;
            def->target_address = target.address;
        } else {
            fault = "to= is aN, gN or b";
        }
    } else if (IS("min")) {
        if (!parse_level(value, &def->min_level)) fault = "min= is 1-254 or auto";
    } else if (IS("max")) {
        if (!parse_level(value, &def->max_level)) fault = "max= is 1-254 or auto";
    } else if (IS("curve")) {
        if (strcmp(value, "auto") == 0) {
            def->curve = DALI_LIGHT_CURVE_AUTO;
        } else if (strcmp(value, "standard") == 0) {
            def->curve = (uint8_t)DALI_DIM_CURVE_STANDARD;
        } else if (strcmp(value, "linear") == 0) {
            def->curve = (uint8_t)DALI_DIM_CURVE_LINEAR;
        } else {
            fault = "curve= is auto, standard or linear";
        }
    } else if (IS("query")) {
        if (strcmp(value, "none") == 0) {
            def->query_address = DALI_LIGHT_NO_QUERY;
        } else if (!dali_cli_parse_short_addr(value, &def->query_address)) {
            fault = "query= is aN or none";
        }
    } else if (IS("groups")) {
        if (!parse_groups(value, &def->member_groups)) fault = "groups= is 0-15, as in 0,2,5, or none";
    } else {
        fault = "an option is to=, min=, max=, curve=, query= or groups=";
    }
#undef IS
    if (why != NULL) *why = fault;
    return fault == NULL;
}

size_t dali_light_format_options(const DaliLightDef *d, char *buf, size_t cap)
{
    DaliCliBufferSink sink;
    dali_cli_buffer_sink_init(&sink, buf, cap);
    DaliCliOut out = dali_cli_buffer_out(&sink);
    if (d->min_level != 0u) dali_cli_printf(&out, " min=%u", (unsigned)d->min_level);
    if (d->max_level != 0u) dali_cli_printf(&out, " max=%u", (unsigned)d->max_level);
    if (d->curve != DALI_LIGHT_CURVE_AUTO) {
        dali_cli_printf(&out, " curve=%s",
                        d->curve == DALI_DIM_CURVE_LINEAR ? "linear" : "standard");
    }
    if (d->query_address != DALI_LIGHT_NO_QUERY) {
        dali_cli_printf(&out, " query=a%u", (unsigned)d->query_address);
    }
    if (d->member_groups != 0u) {
        const char *lead = " groups=";
        for (unsigned g = 0u; g < DALI_GROUP_COUNT; g++) {
            if ((d->member_groups >> g) & 1u) {
                dali_cli_printf(&out, "%s%u", lead, g);
                lead = ",";
            }
        }
    }
    return strlen(buf);
}

/* ---------------------------------------------------------------------------
 * Lists
 * --------------------------------------------------------------------------*/

const char *dali_lights_refuse(const DaliLightList *list, uint8_t at, const DaliLightDef *def,
                               const DaliLightDef **other)
{
    const char *why = NULL;
    if (other != NULL) *other = NULL;
    if (!dali_light_def_valid(def, &why)) return why;
    if (at >= list->max) return "every spare light is in use";
    for (uint8_t i = 0u; i < list->count; i++) {
        if (i == at) continue;
        if (dali_light_names_clash(list->def[i].name, def->name)) {
            why = "another light has that name, or one too like it";
        } else if (dali_light_same_target(&list->def[i], def)) {
            why = "another light drives that already";
        }
        if (why != NULL) {
            if (other != NULL) *other = &list->def[i];
            return why;
        }
    }
    return NULL;
}

bool dali_lights_put(DaliLightList *list, uint8_t at, const DaliLightDef *def)
{
    if (at > list->count || at >= list->max) return false;
    list->def[at] = *def;
    if (at == list->count) list->count++;
    return true;
}

bool dali_lights_remove(DaliLightList *list, uint8_t at)
{
    if (at >= list->count) return false;
    list->count--;
    memmove(&list->def[at], &list->def[at + 1u],
            (size_t)(list->count - at) * sizeof(list->def[0]));
    return true;
}

uint32_t dali_lights_sum(const DaliLightList *list)
{
    uint32_t sum = 2166136261u;
    for (uint8_t i = 0u; i < list->count; i++) {
        const uint8_t *bytes = (const uint8_t *)&list->def[i];
        for (size_t k = 0u; k < sizeof(list->def[i]); k++) {
            sum = (sum ^ bytes[k]) * 16777619u;
        }
    }
    return sum;
}

/* ---------------------------------------------------------------------------
 * The stored form
 * --------------------------------------------------------------------------*/

static const uint8_t k_blob_magic[3] = { 'D', 'L', 'T' };

/* Field by field, so that the bytes do not depend on who compiled this. */
static void put_def(uint8_t *out, const DaliLightDef *d)
{
    memcpy(out, d->name, sizeof(d->name));
    out += sizeof(d->name);
    out[0] = d->target_type;
    out[1] = d->target_address;
    out[2] = d->query_address;
    out[3] = d->min_level;
    out[4] = d->max_level;
    out[5] = d->curve;
    out[6] = (uint8_t)d->member_groups;
    out[7] = (uint8_t)(d->member_groups >> 8);
}

static void get_def(const uint8_t *in, DaliLightDef *d)
{
    memcpy(d->name, in, sizeof(d->name));
    in += sizeof(d->name);
    d->target_type = in[0];
    d->target_address = in[1];
    d->query_address = in[2];
    d->min_level = in[3];
    d->max_level = in[4];
    d->curve = in[5];
    d->member_groups = (uint16_t)(in[6] | ((uint16_t)in[7] << 8));
}

uint32_t dali_lights_encode(const DaliLightList *list, uint8_t *out, uint32_t cap)
{
    uint32_t len = DALI_LIGHTS_BLOB_HEAD + (uint32_t)list->count * sizeof(DaliLightDef);
    if (out == NULL || list->count > DALI_LIGHTS_MAX || cap < len) return 0u;
    memcpy(out, k_blob_magic, sizeof(k_blob_magic));
    out[3] = DALI_LIGHTS_BLOB_VERSION;
    out[4] = list->count;
    for (uint8_t i = 0u; i < list->count; i++) {
        put_def(&out[DALI_LIGHTS_BLOB_HEAD + (uint32_t)i * sizeof(DaliLightDef)], &list->def[i]);
    }
    return len;
}

/* Valid, and as put_def() writes it: nothing after the name's end. */
static bool stored_def_good(const uint8_t *in, DaliLightDef *d)
{
    get_def(in, d);
    if (!dali_light_def_valid(d, NULL)) return false;
    for (size_t i = strlen(d->name); i < sizeof(d->name); i++) {
        if (d->name[i] != '\0') return false;
    }
    return true;
}

DaliError dali_lights_decode(const uint8_t *blob, uint32_t len, DaliLightList *list,
                             uint8_t *left_over)
{
    if (blob == NULL || list == NULL || len < DALI_LIGHTS_BLOB_HEAD ||
        memcmp(blob, k_blob_magic, sizeof(k_blob_magic)) != 0 ||
        blob[3] != DALI_LIGHTS_BLOB_VERSION || blob[4] > DALI_LIGHTS_MAX ||
        len != DALI_LIGHTS_BLOB_HEAD + (uint32_t)blob[4] * sizeof(DaliLightDef)) {
        return DALI_ERR_INVALID;
    }
    const uint8_t count = blob[4];
    const uint8_t *defs = blob + DALI_LIGHTS_BLOB_HEAD;
    DaliLightDef a, b;
    for (uint8_t i = 0u; i < count; i++) {
        if (!stored_def_good(&defs[(uint32_t)i * sizeof(a)], &a)) return DALI_ERR_INVALID;
        for (uint8_t j = 0u; j < i; j++) {
            get_def(&defs[(uint32_t)j * sizeof(b)], &b);
            if (dali_light_names_clash(a.name, b.name) || dali_light_same_target(&a, &b)) {
                return DALI_ERR_INVALID;
            }
        }
    }
    const uint8_t taken = count < list->max ? count : list->max;
    for (uint8_t i = 0u; i < taken; i++) {
        get_def(&defs[(uint32_t)i * sizeof(a)], &list->def[i]);
    }
    list->count = taken;
    if (left_over != NULL) *left_over = (uint8_t)(count - taken);
    return DALI_OK;
}

/* ---------------------------------------------------------------------------
 * Printing
 * --------------------------------------------------------------------------*/

void dali_lights_print(const DaliCliOut *out, const DaliLightList *list,
                       const DaliLightsState *state, DaliLightYamlAt yaml,
                       DaliLightTaken taken, void *ctx)
{
    dali_cli_printf(out, "lights: %u of %u spares in use%s\r\n", (unsigned)list->count,
                    (unsigned)list->max,
                    state->unsaved ? ", changed and not saved"
                    : state->needs_restart ? ", saved; a restart puts them to use"
                                           : "");
    for (uint8_t i = 0u; i < list->count; i++) {
        const DaliLightDef *d = &list->def[i];
        char to[DALI_CLI_TARGET_TEXT_MAX], options[DALI_LIGHT_OPTIONS_MAX];
        dali_cli_format_target((DaliTarget){ .type = (DaliAddressType)d->target_type,
                                             .address = d->target_address }, to, sizeof(to));
        dali_light_format_options(d, options, sizeof(options));
        dali_cli_printf(out, "  %2u  %-3s  %s%s%s\r\n", (unsigned)(i + 1u), to, d->name,
                        options[0] != '\0' ? "  " : "", options);
        const char *why = taken != NULL ? taken(ctx, d) : NULL;
        if (why != NULL) dali_cli_printf(out, "      not announced: %s\r\n", why);
    }
    DaliLightYaml y;
    for (uint8_t i = 0u; yaml != NULL && yaml(ctx, i, &y); i++) {
        char to[DALI_CLI_TARGET_TEXT_MAX];
        dali_cli_format_target(y.target, to, sizeof(to));
        dali_cli_printf(out, "yaml  %-3s  ", to);
        dali_cli_write(out, y.name);
        dali_cli_write(out, "\r\n");
    }
}

/* A YAML name can be 120 bytes of anything, so it is escaped and sent in
 * pieces. A byte outside ASCII becomes \u00XX of itself: not the character, but
 * valid JSON, over a link that carries ASCII only. */
static void print_json_text(const DaliCliOut *out, const char *text)
{
    char piece[8];
    dali_cli_write(out, "\"");
    for (; *text != '\0'; text++) {
        unsigned char c = (unsigned char)*text;
        if (c == '"' || c == '\\') {
            snprintf(piece, sizeof(piece), "\\%c", (char)c);
        } else if (c < 0x20u || c > 0x7Eu) {
            snprintf(piece, sizeof(piece), "\\u%04X", (unsigned)c);
        } else {
            snprintf(piece, sizeof(piece), "%c", (char)c);
        }
        dali_cli_write(out, piece);
    }
    dali_cli_write(out, "\"");
}

void dali_lights_print_json(const DaliCliOut *out, const DaliLightList *list,
                            const DaliLightsState *state, DaliLightYamlAt yaml,
                            DaliLightTaken taken, void *ctx)
{
    dali_cli_printf(out, "{\r\n  \"schema_version\": 1, \"max\": %u, \"unsaved\": %s, "
                         "\"needs_restart\": %s,\r\n  \"lights\": [",
                    (unsigned)list->max, state->unsaved ? "true" : "false",
                    state->needs_restart ? "true" : "false");
    for (uint8_t i = 0u; i < list->count; i++) {
        const DaliLightDef *d = &list->def[i];
        char to[DALI_CLI_TARGET_TEXT_MAX];
        dali_cli_format_target((DaliTarget){ .type = (DaliAddressType)d->target_type,
                                             .address = d->target_address }, to, sizeof(to));
        dali_cli_printf(out, "%s\r\n    {\"position\": %u, \"name\": \"%s\", \"to\": \"%s\"",
                        i == 0u ? "" : ",", (unsigned)(i + 1u), d->name, to);
        if (d->min_level != 0u) dali_cli_printf(out, ", \"min\": %u", (unsigned)d->min_level);
        if (d->max_level != 0u) dali_cli_printf(out, ", \"max\": %u", (unsigned)d->max_level);
        if (d->curve != DALI_LIGHT_CURVE_AUTO) {
            dali_cli_printf(out, ", \"curve\": \"%s\"",
                            d->curve == DALI_DIM_CURVE_LINEAR ? "linear" : "standard");
        }
        if (d->query_address != DALI_LIGHT_NO_QUERY) {
            dali_cli_printf(out, ", \"query\": \"a%u\"", (unsigned)d->query_address);
        }
        if (d->member_groups != 0u) {
            const char *lead = ", \"groups\": [";
            for (unsigned g = 0u; g < DALI_GROUP_COUNT; g++) {
                if ((d->member_groups >> g) & 1u) {
                    dali_cli_printf(out, "%s%u", lead, g);
                    lead = ", ";
                }
            }
            dali_cli_write(out, "]");
        }
        const char *why = taken != NULL ? taken(ctx, d) : NULL;
        if (why != NULL) dali_cli_printf(out, ", \"not_announced\": \"%s\"", why);
        dali_cli_write(out, "}");
    }
    dali_cli_printf(out, "%s],\r\n  \"yaml\": [", list->count > 0u ? "\r\n  " : "");
    DaliLightYaml y;
    uint8_t shown = 0u;
    for (; yaml != NULL && yaml(ctx, shown, &y); shown++) {
        char to[DALI_CLI_TARGET_TEXT_MAX];
        dali_cli_format_target(y.target, to, sizeof(to));
        dali_cli_printf(out, "%s\r\n    {\"to\": \"%s\", \"name\": ", shown == 0u ? "" : ",", to);
        print_json_text(out, y.name);
        dali_cli_write(out, "}");
    }
    dali_cli_printf(out, "%s]\r\n}\r\n", shown > 0u ? "\r\n  " : "");
}
