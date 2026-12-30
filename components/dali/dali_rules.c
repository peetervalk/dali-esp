#include "dali_rules.h"

#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------------------
 * Names
 * --------------------------------------------------------------------------*/

static const char *const s_action_names[] = {
    [DALI_DISPATCH_ACTION_OBSERVE]    = "observe",
    [DALI_DISPATCH_ACTION_MIRROR]     = "mirror",
    [DALI_DISPATCH_ACTION_RECALL_MAX] = "recall_max",
    [DALI_DISPATCH_ACTION_RECALL_MIN] = "recall_min",
    [DALI_DISPATCH_ACTION_OFF]        = "off",
    [DALI_DISPATCH_ACTION_GO_TO_LAST] = "go_to_last",
    [DALI_DISPATCH_ACTION_DIM_UP]     = "dim_up",
    [DALI_DISPATCH_ACTION_DIM_DOWN]   = "dim_down",
    [DALI_DISPATCH_ACTION_SCENE]      = "scene",
    [DALI_DISPATCH_ACTION_TOGGLE]     = "toggle",
};

#define RULE_ACTION_COUNT ((uint8_t)(sizeof(s_action_names) / sizeof(s_action_names[0])))

uint8_t dali_rule_action_count(void)
{
    return RULE_ACTION_COUNT;
}

const char *dali_rule_action_name(DaliDispatchAction action)
{
    return (unsigned)action < RULE_ACTION_COUNT ? s_action_names[action] : NULL;
}

/* For printing a rule already known to be valid. */
static const char *action_text(DaliDispatchAction action)
{
    const char *name = dali_rule_action_name(action);
    return name != NULL ? name : "?";
}

/* ---------------------------------------------------------------------------
 * Validity
 * --------------------------------------------------------------------------*/

#define RULE_LEGACY_EVENT_MAX  0xFFu
#define RULE_INPUT_EVENT_MAX   0x3FFu
#define RULE_INPUT_GROUP_MAX   31u
#define RULE_INSTANCE_MAX      31u
#define RULE_SCENE_MAX         15u

/* NULL when the key can match a real frame, or why it cannot. */
static const char *key_fault(const DaliDispatchKey *k)
{
    bool any_event = k->event_information == DALI_DISPATCH_EVENT_ANY;
    bool any_instance = k->instance == DALI_DISPATCH_INSTANCE_ANY;

    if (k->address_kind != DALI_EVENT_ADDRESS_GROUP &&
        k->group_kind != DALI_DISPATCH_GROUP_EITHER) {
        return "only a group source has a kind of group";
    }

    if (k->frame_kind == DALI_EVENT_FRAME_LEGACY_16BIT) {
        switch (k->address_kind) {
            case DALI_EVENT_ADDRESS_SHORT:
                if (k->address > DALI_MAX_SHORT_ADDRESS) return "a short address is 0-63";
                break;
            case DALI_EVENT_ADDRESS_GROUP:
                if (k->group_kind != DALI_DISPATCH_GROUP_EITHER) {
                    return "a bus: frame goes to a gear group, not a device or instance group";
                }
                if (k->address > DALI_MAX_GROUP) return "a gear group is 0-15";
                break;
            case DALI_EVENT_ADDRESS_BROADCAST:
                if (k->address != 0u) return "broadcast has no address";
                break;
            default:
                return "a bus: frame goes to aN, gN or b";
        }
        if (!any_event && k->event_information > RULE_LEGACY_EVENT_MAX) {
            return "a bus: frame carries one byte: event is 0-0xFF";
        }
        if (!any_instance) return "a bus: frame carries no instance";
        if (k->match_instance_type) return "a bus: frame carries no instance type";
        return NULL;
    }

    if (k->frame_kind != DALI_EVENT_FRAME_INPUT_24BIT) return "no such kind of frame";

    switch (k->address_kind) {
        case DALI_EVENT_ADDRESS_SHORT:
            if (k->address > DALI_MAX_SHORT_ADDRESS) return "a device address is 0-63";
            /* Device/Instance carries the address and instance but no type, and
             * Device carries the address and type but no instance. */
            if (!any_instance && k->match_instance_type) {
                return "no event carries a device, an instance and a type together";
            }
            break;
        case DALI_EVENT_ADDRESS_GROUP:
            if (k->address > RULE_INPUT_GROUP_MAX) return "a device or instance group is 0-31";
            if (!any_instance) return "a group source carries no instance number";
            break;
        case DALI_EVENT_ADDRESS_INVALID:
            if (k->address != 0u) return "a source without an address has none";
            break;
        default:
            return "an input event has no broadcast source";
    }
    if (!any_event && k->event_information > RULE_INPUT_EVENT_MAX) {
        return "event is 0-0x3FF";
    }
    if (!any_instance && k->instance > RULE_INSTANCE_MAX) return "an instance is 0-31";
    if (k->match_instance_type && k->instance_type > RULE_INSTANCE_MAX) {
        return "an instance type is 0-31";
    }
    return NULL;
}

static const char *entry_fault(const DaliDispatchEntry *e)
{
    const char *fault = key_fault(&e->key);
    if (fault != NULL) return fault;

    if (dali_rule_action_name(e->action) == NULL) return "no such action";
    if (e->key.frame_kind != DALI_EVENT_FRAME_LEGACY_16BIT &&
        (e->action == DALI_DISPATCH_ACTION_OBSERVE ||
         e->action == DALI_DISPATCH_ACTION_MIRROR)) {
        return "observe and mirror need a bus: source";
    }
    if (e->action == DALI_DISPATCH_ACTION_SCENE && e->scene > RULE_SCENE_MAX) {
        return "a scene is 0-15";
    }

    switch (e->output.type) {
        case DALI_ADDR_SHORT:
            return e->output.address <= DALI_MAX_SHORT_ADDRESS ? NULL
                                                               : "a short address is 0-63";
        case DALI_ADDR_GROUP:
            return e->output.address <= DALI_MAX_GROUP ? NULL : "a gear group is 0-15";
        case DALI_ADDR_BROADCAST:
            return e->output.address == 0u ? NULL : "broadcast has no address";
        default:
            return "no such target";
    }
}

bool dali_rule_valid(const DaliDispatchEntry *entry, const char **why)
{
    const char *fault = entry != NULL ? entry_fault(entry) : "no rule";
    if (why != NULL) *why = fault;
    return fault == NULL;
}

/* ---------------------------------------------------------------------------
 * Bytes
 *
 *   0  frame_kind (bits 0-1), address_kind (2-3), group_kind (4-5),
 *      match_instance_type (6)
 *   1  address          2-3  event_information, little-endian
 *   4  instance         5    instance_type
 *   6  output type      7    output address
 *   8  action           9    scene
 * --------------------------------------------------------------------------*/

bool dali_rule_pack(const DaliDispatchEntry *e, DaliRule *out)
{
    if (out == NULL || !dali_rule_valid(e, NULL)) return false;
    const DaliDispatchKey *k = &e->key;
    out->b[0] = (uint8_t)((unsigned)k->frame_kind | ((unsigned)k->address_kind << 2) |
                          ((unsigned)k->group_kind << 4) |
                          (k->match_instance_type ? 0x40u : 0u));
    out->b[1] = k->address;
    out->b[2] = (uint8_t)k->event_information;
    out->b[3] = (uint8_t)(k->event_information >> 8);
    out->b[4] = k->instance;
    out->b[5] = k->match_instance_type ? k->instance_type : 0u;
    out->b[6] = (uint8_t)e->output.type;
    out->b[7] = e->output.address;
    out->b[8] = (uint8_t)e->action;
    out->b[9] = e->action == DALI_DISPATCH_ACTION_SCENE ? e->scene : 0u;
    return true;
}

bool dali_rule_unpack(const DaliRule *rule, DaliDispatchEntry *out)
{
    if (rule == NULL || out == NULL) return false;
    const uint8_t *b = rule->b;
    DaliDispatchEntry e;
    memset(&e, 0, sizeof(e));
    e.key.frame_kind = (DaliEventFrameKind)(b[0] & 0x03u);
    e.key.address_kind = (DaliEventAddressKind)((b[0] >> 2) & 0x03u);
    e.key.group_kind = (DaliDispatchGroupKind)((b[0] >> 4) & 0x03u);
    e.key.match_instance_type = (b[0] & 0x40u) != 0u;
    e.key.address = b[1];
    e.key.event_information = (uint16_t)(b[2] | ((uint16_t)b[3] << 8));
    e.key.instance = b[4];
    e.key.instance_type = b[5];
    e.output.type = (DaliAddressType)b[6];
    e.output.address = b[7];
    e.action = (DaliDispatchAction)b[8];
    e.scene = b[9];

    /* group_kind 3 is no kind. The rest is dali_rule_valid()'s to judge, and
     * packing it again must give these bytes: anything else was not written by
     * dali_rule_pack(). */
    DaliRule again;
    if (((b[0] >> 4) & 0x03u) == 0x03u || !dali_rule_pack(&e, &again) ||
        memcmp(again.b, b, DALI_RULE_BYTES) != 0) {
        return false;
    }
    *out = e;
    return true;
}

/* ---------------------------------------------------------------------------
 * Text
 * --------------------------------------------------------------------------*/

/* `N` or `N:I`; without the second, *instance is ANY. */
static bool parse_numbered(const char *text, bool may_have_instance, uint8_t *number,
                           uint8_t *instance)
{
    char head[8];
    const char *colon = strchr(text, ':');
    size_t len = colon != NULL ? (size_t)(colon - text) : strlen(text);
    if (len == 0u || len >= sizeof(head)) return false;
    memcpy(head, text, len);
    head[len] = '\0';
    if (!dali_cli_parse_u8(head, 0xFFu, number)) return false;

    *instance = DALI_DISPATCH_INSTANCE_ANY;
    if (colon == NULL) return true;
    return may_have_instance && dali_cli_parse_u8(colon + 1, RULE_INSTANCE_MAX, instance);
}

static bool parse_from(const char *text, DaliDispatchKey *k)
{
    uint8_t unused;

    if (strncmp(text, "bus:", 4) == 0) {
        DaliTarget target;
        /* `bus:12` would do for aN, as elsewhere, but it reads like d3:1. */
        if ((text[4] != 'a' && text[4] != 'g' && text[4] != 'b') ||
            !dali_cli_parse_target(text + 4, &target)) {
            return false;
        }
        k->frame_kind = DALI_EVENT_FRAME_LEGACY_16BIT;
        k->address = target.address;
        k->address_kind = target.type == DALI_ADDR_SHORT ? DALI_EVENT_ADDRESS_SHORT
                        : target.type == DALI_ADDR_GROUP ? DALI_EVENT_ADDRESS_GROUP
                                                         : DALI_EVENT_ADDRESS_BROADCAST;
        return true;
    }

    k->frame_kind = DALI_EVENT_FRAME_INPUT_24BIT;
    if (strcmp(text, "none") == 0) {
        k->address_kind = DALI_EVENT_ADDRESS_INVALID;
        return true;
    }
    if (strncmp(text, "none:", 5) == 0) {
        k->address_kind = DALI_EVENT_ADDRESS_INVALID;
        return dali_cli_parse_u8(text + 5, RULE_INSTANCE_MAX, &k->instance);
    }

    k->address_kind = DALI_EVENT_ADDRESS_GROUP;
    if (strncmp(text, "dg", 2) == 0) {
        k->group_kind = DALI_DISPATCH_GROUP_DEVICE;
        return parse_numbered(text + 2, false, &k->address, &unused);
    }
    if (strncmp(text, "ig", 2) == 0) {
        k->group_kind = DALI_DISPATCH_GROUP_INSTANCE;
        return parse_numbered(text + 2, false, &k->address, &unused);
    }
    if (text[0] == 'g') {
        return parse_numbered(text + 1, false, &k->address, &unused);
    }
    if (text[0] == 'd') {
        k->address_kind = DALI_EVENT_ADDRESS_SHORT;
        return parse_numbered(text + 1, true, &k->address, &k->instance);
    }
    return false;
}

static bool parse_action(const char *text, DaliDispatchEntry *e)
{
    if (strncmp(text, "scene=", 6) == 0) {
        e->action = DALI_DISPATCH_ACTION_SCENE;
        return dali_cli_parse_u8(text + 6, RULE_SCENE_MAX, &e->scene);
    }
    for (uint8_t i = 0u; i < RULE_ACTION_COUNT; i++) {
        if (i != (uint8_t)DALI_DISPATCH_ACTION_SCENE && strcmp(text, s_action_names[i]) == 0) {
            e->action = (DaliDispatchAction)i;
            return true;
        }
    }
    return false;
}

bool dali_rule_parse(const DaliCliTokens *t, uint8_t first, DaliDispatchEntry *out,
                     const char **why, uint8_t *bad)
{
    const char *fault = NULL;
    uint8_t at = first;
    DaliDispatchEntry e;
    memset(&e, 0, sizeof(e));
    e.key.event_information = DALI_DISPATCH_EVENT_ANY;
    e.key.instance = DALI_DISPATCH_INSTANCE_ANY;

    if (at >= t->count) {
        fault = "a rule starts with its source";
    } else if (!parse_from(t->tok[at], &e.key)) {
        fault = "a source is bus:aN, bus:gN, bus:b, dN, dN:I, dgN, igN, gN, none or none:I";
    } else {
        bool has_type = false, has_event = false;
        for (at++; at < t->count && fault == NULL; at++) {
            const char *tok = t->tok[at];
            if (strncmp(tok, "type=", 5) == 0) {
                if (has_type || !dali_cli_parse_u8(tok + 5, RULE_INSTANCE_MAX,
                                                   &e.key.instance_type)) {
                    fault = "type=N is an instance type, 0-31, once";
                    break;
                }
                has_type = true;
                e.key.match_instance_type = true;
            } else if (strncmp(tok, "event=", 6) == 0) {
                uint32_t value = DALI_DISPATCH_EVENT_ANY;
                if (has_event || (strcmp(tok + 6, "any") != 0 &&
                                  !dali_cli_parse_u32(tok + 6, RULE_INPUT_EVENT_MAX, &value))) {
                    fault = "event=N is 0-0x3FF or any, once";
                    break;
                }
                has_event = true;
                e.key.event_information = (uint16_t)value;
            } else {
                break;
            }
        }
        if (fault == NULL) {
            if (at >= t->count) {
                fault = "an action follows the source";
            } else if (!parse_action(t->tok[at], &e)) {
                fault = "an action is observe, mirror, recall_max, recall_min, off, go_to_last, "
                        "dim_up, dim_down, toggle or scene=0-15";
            } else if (++at >= t->count) {
                fault = "a target follows the action";
            } else if (!dali_cli_parse_target(t->tok[at], &e.output)) {
                fault = "a target is aN, gN or b";
            } else if (++at < t->count) {
                fault = "a rule ends with its target";
            } else if (!dali_rule_valid(&e, &fault)) {
                /* Every part reads, and together they cannot be: the source is
                 * where to look first. */
                at = first;
            }
        }
    }

    if (why != NULL) *why = fault;
    if (bad != NULL) *bad = at;
    if (fault != NULL) return false;
    *out = e;
    return true;
}

static void format_target(char *buf, size_t cap, DaliTarget target)
{
    if (target.type == DALI_ADDR_BROADCAST) {
        snprintf(buf, cap, "b");
    } else {
        snprintf(buf, cap, "%c%u", target.type == DALI_ADDR_GROUP ? 'g' : 'a',
                 (unsigned)target.address);
    }
}

#define RULE_FROM_MAX 12u   /* "bus:a63", "none:31" */

static void format_from(char *buf, size_t cap, const DaliDispatchKey *k)
{
    if (k->frame_kind == DALI_EVENT_FRAME_LEGACY_16BIT) {
        DaliTarget target = {
            .type = k->address_kind == DALI_EVENT_ADDRESS_SHORT ? DALI_ADDR_SHORT
                  : k->address_kind == DALI_EVENT_ADDRESS_GROUP ? DALI_ADDR_GROUP
                                                                : DALI_ADDR_BROADCAST,
            .address = k->address,
        };
        char to[5];
        format_target(to, sizeof(to), target);
        snprintf(buf, cap, "bus:%s", to);
        return;
    }

    char inst[5] = "";
    if (k->instance != DALI_DISPATCH_INSTANCE_ANY) {
        snprintf(inst, sizeof(inst), ":%u", (unsigned)k->instance);
    }
    if (k->address_kind == DALI_EVENT_ADDRESS_INVALID) {
        snprintf(buf, cap, "none%s", inst);
    } else {
        const char *kind = k->address_kind == DALI_EVENT_ADDRESS_SHORT     ? "d"
                         : k->group_kind == DALI_DISPATCH_GROUP_DEVICE     ? "dg"
                         : k->group_kind == DALI_DISPATCH_GROUP_INSTANCE   ? "ig"
                                                                           : "g";
        snprintf(buf, cap, "%s%u%s", kind, (unsigned)k->address, inst);
    }
}

size_t dali_rule_format(const DaliDispatchEntry *e, char *buf, size_t cap)
{
    if (buf == NULL || cap == 0u) return 0u;
    buf[0] = '\0';
    if (!dali_rule_valid(e, NULL)) return 0u;

    char from[RULE_FROM_MAX], to[5], type[10] = "", event[14] = "", scene[5] = "";
    format_from(from, sizeof(from), &e->key);
    format_target(to, sizeof(to), e->output);
    if (e->key.match_instance_type) {
        snprintf(type, sizeof(type), " type=%u", (unsigned)e->key.instance_type);
    }
    if (e->key.event_information != DALI_DISPATCH_EVENT_ANY) {
        snprintf(event, sizeof(event), " event=0x%0*X",
                 e->key.frame_kind == DALI_EVENT_FRAME_LEGACY_16BIT ? 2 : 3,
                 (unsigned)e->key.event_information);
    }
    if (e->action == DALI_DISPATCH_ACTION_SCENE) {
        snprintf(scene, sizeof(scene), "=%u", (unsigned)e->scene);
    }
    int len = snprintf(buf, cap, "%s%s%s %s%s %s", from, type, event,
                       action_text(e->action), scene, to);
    if (len < 0 || (size_t)len >= cap) {
        buf[0] = '\0';
        return 0u;
    }
    return (size_t)len;
}

/* ---------------------------------------------------------------------------
 * Sets
 * --------------------------------------------------------------------------*/

bool dali_rule_covers(const DaliDispatchKey *a, const DaliDispatchKey *b)
{
    if (a->frame_kind != b->frame_kind || a->address_kind != b->address_kind ||
        a->address != b->address) {
        return false;
    }
    if (a->group_kind != DALI_DISPATCH_GROUP_EITHER && a->group_kind != b->group_kind) {
        return false;
    }
    if (a->event_information != DALI_DISPATCH_EVENT_ANY &&
        a->event_information != b->event_information) {
        return false;
    }
    if (a->instance != DALI_DISPATCH_INSTANCE_ANY && a->instance != b->instance) {
        return false;
    }
    return !a->match_instance_type ||
           (b->match_instance_type && a->instance_type == b->instance_type);
}

bool dali_rules_insert(DaliRuleSet *set, uint8_t at, const DaliRule *rule)
{
    if (set->count >= DALI_RULES_MAX || at > set->count) return false;
    memmove(&set->rule[at + 1u], &set->rule[at],
            (size_t)(set->count - at) * sizeof(set->rule[0]));
    set->rule[at] = *rule;
    set->count++;
    return true;
}

bool dali_rules_replace(DaliRuleSet *set, uint8_t at, const DaliRule *rule)
{
    if (at >= set->count) return false;
    set->rule[at] = *rule;
    return true;
}

bool dali_rules_remove(DaliRuleSet *set, uint8_t at)
{
    if (at >= set->count) return false;
    set->count--;
    memmove(&set->rule[at], &set->rule[at + 1u],
            (size_t)(set->count - at) * sizeof(set->rule[0]));
    return true;
}

bool dali_rules_move(DaliRuleSet *set, uint8_t from, uint8_t to)
{
    if (from >= set->count || to >= set->count) return false;
    DaliRule rule = set->rule[from];
    return dali_rules_remove(set, from) && dali_rules_insert(set, to, &rule);
}

bool dali_rules_equal(const DaliRuleSet *a, const DaliRuleSet *b)
{
    return a->count == b->count &&
           memcmp(a->rule, b->rule, (size_t)a->count * sizeof(a->rule[0])) == 0;
}

uint8_t dali_rules_covered_by(const DaliRuleSet *set, uint8_t at)
{
    DaliDispatchEntry later, earlier;
    if (at >= set->count || !dali_rule_unpack(&set->rule[at], &later)) return DALI_RULES_MAX;
    for (uint8_t i = 0u; i < at; i++) {
        if (dali_rule_unpack(&set->rule[i], &earlier) &&
            dali_rule_covers(&earlier.key, &later.key)) {
            return i;
        }
    }
    return DALI_RULES_MAX;
}

/* ---------------------------------------------------------------------------
 * The stored form
 * --------------------------------------------------------------------------*/

static const uint8_t k_blob_magic[3] = { 'D', 'R', 'L' };

uint32_t dali_rules_encode(const DaliRuleSet *set, uint8_t *out, uint32_t cap)
{
    uint32_t len = DALI_RULES_BLOB_HEAD + (uint32_t)set->count * DALI_RULE_BYTES;
    if (out == NULL || set->count > DALI_RULES_MAX || cap < len) return 0u;
    memcpy(out, k_blob_magic, sizeof(k_blob_magic));
    out[3] = DALI_RULES_BLOB_VERSION;
    out[4] = set->count;
    for (uint8_t i = 0u; i < set->count; i++) {
        memcpy(&out[DALI_RULES_BLOB_HEAD + (uint32_t)i * DALI_RULE_BYTES], set->rule[i].b,
               DALI_RULE_BYTES);
    }
    return len;
}

DaliError dali_rules_decode(const uint8_t *blob, uint32_t len, DaliRuleSet *out)
{
    if (blob == NULL || out == NULL || len < DALI_RULES_BLOB_HEAD ||
        memcmp(blob, k_blob_magic, sizeof(k_blob_magic)) != 0 ||
        blob[3] != DALI_RULES_BLOB_VERSION || blob[4] > DALI_RULES_MAX ||
        len != DALI_RULES_BLOB_HEAD + (uint32_t)blob[4] * DALI_RULE_BYTES) {
        return DALI_ERR_INVALID;
    }
    const uint8_t *rules = blob + DALI_RULES_BLOB_HEAD;
    DaliDispatchEntry entry;
    DaliRule rule;
    for (uint8_t i = 0u; i < blob[4]; i++) {
        memcpy(rule.b, &rules[(uint32_t)i * DALI_RULE_BYTES], DALI_RULE_BYTES);
        if (!dali_rule_unpack(&rule, &entry)) return DALI_ERR_INVALID;
    }
    out->count = blob[4];
    for (uint8_t i = 0u; i < blob[4]; i++) {
        memcpy(out->rule[i].b, &rules[(uint32_t)i * DALI_RULE_BYTES], DALI_RULE_BYTES);
    }
    return DALI_OK;
}

/* ---------------------------------------------------------------------------
 * Printing
 * --------------------------------------------------------------------------*/

void dali_rules_print(const DaliCliOut *out, const DaliRuleSet *set, const DaliRulesState *state)
{
    dali_cli_printf(out, "rules: %u of %u, %s\r\n", (unsigned)set->count,
                    (unsigned)DALI_RULES_MAX,
                    state->unsaved ? "changed and not saved"
                    : state->stored ? "stored on this device"
                                    : "from the YAML");
    if (state->stored && state->yaml_count > 0u) {
        dali_cli_printf(out, "rules: the YAML's %u are not in use; 'rule forget' goes back "
                             "to them\r\n", (unsigned)state->yaml_count);
    }
    for (uint8_t i = 0u; i < set->count; i++) {
        DaliDispatchEntry entry;
        char text[DALI_RULE_TEXT_MAX] = "?";
        if (dali_rule_unpack(&set->rule[i], &entry)) {
            dali_rule_format(&entry, text, sizeof(text));
        }
        dali_cli_printf(out, "  %2u  %s\r\n", (unsigned)(i + 1u), text);
        uint8_t by = dali_rules_covered_by(set, i);
        if (by < DALI_RULES_MAX) {
            dali_cli_printf(out, "      never runs: rule %u matches everything it does\r\n",
                            (unsigned)(by + 1u));
        }
    }
}

void dali_rules_print_json(const DaliCliOut *out, const DaliRuleSet *set,
                           const DaliRulesState *state)
{
    dali_cli_printf(out, "{\r\n  \"schema_version\": 1, \"max\": %u, \"stored\": %s, "
                         "\"unsaved\": %s, \"yaml_count\": %u,\r\n  \"rules\": [",
                    (unsigned)DALI_RULES_MAX, state->stored ? "true" : "false",
                    state->unsaved ? "true" : "false", (unsigned)state->yaml_count);
    bool first = true;
    for (uint8_t i = 0u; i < set->count; i++) {
        DaliDispatchEntry e;
        char text[DALI_RULE_TEXT_MAX], from[RULE_FROM_MAX], to[5];
        if (!dali_rule_unpack(&set->rule[i], &e) ||
            dali_rule_format(&e, text, sizeof(text)) == 0u) {
            continue;
        }
        format_from(from, sizeof(from), &e.key);
        format_target(to, sizeof(to), e.output);
        dali_cli_printf(out, "%s\r\n    {\"position\": %u, \"text\": \"%s\", \"from\": \"%s\"",
                        first ? "" : ",", (unsigned)(i + 1u), text, from);
        first = false;
        if (e.key.match_instance_type) {
            dali_cli_printf(out, ", \"type\": %u", (unsigned)e.key.instance_type);
        }
        if (e.key.event_information != DALI_DISPATCH_EVENT_ANY) {
            dali_cli_printf(out, ", \"event\": %u", (unsigned)e.key.event_information);
        }
        dali_cli_printf(out, ", \"action\": \"%s\"", action_text(e.action));
        if (e.action == DALI_DISPATCH_ACTION_SCENE) {
            dali_cli_printf(out, ", \"scene\": %u", (unsigned)e.scene);
        }
        dali_cli_printf(out, ", \"to\": \"%s\"", to);
        uint8_t by = dali_rules_covered_by(set, i);
        if (by < DALI_RULES_MAX) {
            dali_cli_printf(out, ", \"covered_by\": %u", (unsigned)(by + 1u));
        }
        dali_cli_write(out, "}");
    }
    dali_cli_printf(out, "%s]\r\n}\r\n", first ? "" : "\r\n  ");
}
