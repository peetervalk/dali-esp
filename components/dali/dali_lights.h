#pragma once

/*
 * dali_lights.h - lights set up on the device: one light, and a list of them
 *
 * ESPHome makes its entities when it builds the firmware and refuses to make
 * one later. So the YAML compiles in some spare lights, hidden, and this is what
 * the operator writes to put one to use: a name, what it drives, and the options
 * a `light:` entry has. The integration gives it to a spare at the next start;
 * see dali_spare_lights.h.
 *
 * All pure functions over caller-owned state, as in dali_rules.h: the text the
 * shell's `light` verb takes and prints, the checks, the list, and the blob the
 * integration keeps in flash.
 */

#include "dali_cli.h"
#include "dali_control.h"

/* The most spares a build can have, and so the most lights a list can hold. */
#define DALI_LIGHTS_MAX        32u

/* Longest name. `light add g15 ` and this fit a shell line with room to spare.
 * ESPHome allows more; Home Assistant can show any name it likes. */
#define DALI_LIGHT_NAME_MAX    31u

#define DALI_LIGHT_NO_QUERY    0xFFu   /* no pinned query address */
#define DALI_LIGHT_CURVE_AUTO  0xFFu   /* the curve the gear reports */

/* ---------------------------------------------------------------------------
 * One light
 * --------------------------------------------------------------------------*/

/* 40 bytes with no padding: this is also the record the blob holds. A name's
 * unused bytes are zero, so equal lights are equal bytes. */
typedef struct {
    char     name[DALI_LIGHT_NAME_MAX + 1u];
    uint8_t  target_type;      /* DaliAddressType */
    uint8_t  target_address;
    uint8_t  query_address;    /* or DALI_LIGHT_NO_QUERY */
    uint8_t  min_level;        /* 0: the gear's own */
    uint8_t  max_level;        /* 0: the gear's own */
    uint8_t  curve;            /* DaliDimCurve, or DALI_LIGHT_CURVE_AUTO */
    uint16_t member_groups;    /* bit N: this gear is in group N */
} DaliLightDef;

/* A light with every option left to the gear. The name is empty. */
DaliLightDef dali_light_def_for(DaliTarget target);

/* The YAML schema's checks, in light/__init__.py, and the name's. On false, *why
 * is one sentence for the operator. `why` may be NULL. */
bool dali_light_def_valid(const DaliLightDef *def, const char **why);

/*
 * A name is 1-31 printable ASCII characters. Not '/', which ESPHome reserves,
 * nor '"' or '\\', which would need escaping everywhere it is printed.
 */
bool dali_light_name_valid(const char *name, const char **why);

/* The words of a line from token `first` on, joined by single spaces. */
bool dali_light_name_from(const DaliCliTokens *t, uint8_t first,
                          char out[DALI_LIGHT_NAME_MAX + 1u], const char **why);

/*
 * True when ESPHome could give both names one entity key. It hashes the name,
 * and before 2026.12 a simplified one, in which "Hall lamp", "hall-lamp" and
 * "HALL_LAMP" are not all told apart. So this errs towards yes: letter case
 * does not count, and every character but a letter or digit is the same.
 */
bool dali_light_names_clash(const char *a, const char *b);

bool dali_light_same_target(const DaliLightDef *a, const DaliLightDef *b);

/*
 * Set one option from its text:
 *   to=<aN|gN|b>  min=<1-254|auto>  max=<1-254|auto>
 *   curve=<auto|standard|linear>  query=<aN|none>  groups=<0,2,5|none>
 * On false, *why says what is wrong and the light is unchanged. Whether the
 * whole still makes sense is dali_light_def_valid()'s to say.
 */
bool dali_light_set_option(DaliLightDef *def, const char *text, const char **why);

/* The options that are not left to the gear, each with a space before it, as
 * dali_light_set_option() reads them. `to` is not among them. Returns the
 * length; DALI_LIGHT_OPTIONS_MAX holds the longest. */
#define DALI_LIGHT_OPTIONS_MAX 96u
size_t dali_light_format_options(const DaliLightDef *def, char *buf, size_t cap);

/* ---------------------------------------------------------------------------
 * A list of lights
 *
 * Over an array the caller owns, sized for the spares its build has. Positions
 * count from 0 here; the shell counts from 1.
 * --------------------------------------------------------------------------*/

typedef struct {
    DaliLightDef *def;
    uint8_t       count;
    uint8_t       max;
} DaliLightList;

/* What stops `def` from being light `at` of the list, or a new one when `at` is
 * its count: the reason, with the light it clashes with in *other, or NULL when
 * nothing does. `other` may be NULL. */
const char *dali_lights_refuse(const DaliLightList *list, uint8_t at, const DaliLightDef *def,
                               const DaliLightDef **other);

/* Neither checks anything but the position; ask dali_lights_refuse() first. */
bool dali_lights_put(DaliLightList *list, uint8_t at, const DaliLightDef *def);
bool dali_lights_remove(DaliLightList *list, uint8_t at);

/* A sum of what the list says, order included, for telling whether it is still
 * the one that was stored without keeping a second copy. FNV-1a, 32 bits. */
uint32_t dali_lights_sum(const DaliLightList *list);

/* ---------------------------------------------------------------------------
 * The stored form: "DLT", a version byte, the count, then the lights
 * --------------------------------------------------------------------------*/

#define DALI_LIGHTS_BLOB_VERSION 1u
#define DALI_LIGHTS_BLOB_HEAD    5u
#define DALI_LIGHTS_BLOB_MAX     (DALI_LIGHTS_BLOB_HEAD + DALI_LIGHTS_MAX * sizeof(DaliLightDef))

/* Returns the length, or 0 when `cap` is too small. */
uint32_t dali_lights_encode(const DaliLightList *list, uint8_t *out, uint32_t cap);

/*
 * Fill `list` from a blob, up to list->max. A build can have fewer spares than
 * the one that stored it: *left_over then counts the lights with no room, and
 * they are the last ones. DALI_ERR_INVALID, with the list untouched, unless the
 * blob is whole and every light in it is valid and clashes with no other.
 */
DaliError dali_lights_decode(const uint8_t *blob, uint32_t len, DaliLightList *list,
                             uint8_t *left_over);

/* ---------------------------------------------------------------------------
 * What an integration does with a list
 * --------------------------------------------------------------------------*/

typedef enum {
    DALI_LIGHTS_SAVE = 0,  /* store the edited list; the next start uses it */
    DALI_LIGHTS_REVERT,    /* edit from what is stored again                */
} DaliLightsKeep;

typedef struct {
    bool unsaved;         /* the edited list is not what is stored           */
    bool needs_restart;   /* what is stored is not what this start put to use */
} DaliLightsState;

/* ---------------------------------------------------------------------------
 * Printing
 *
 * `yaml` is the lights the YAML has, which cannot be edited here and are shown
 * so that the operator sees what is taken. Its names may be longer than ours
 * and hold any character, so they are printed with care.
 * --------------------------------------------------------------------------*/

typedef struct {
    const char *name;
    DaliTarget  target;
} DaliLightYaml;
typedef bool (*DaliLightYamlAt)(void *ctx, uint8_t index, DaliLightYaml *out);

/* Why the YAML's lights leave no place for this one, or NULL. A light can be in
 * the list and still not be announced: the YAML may have gained one like it
 * since. Each such light is printed with the reason. */
typedef const char *(*DaliLightTaken)(void *ctx, const DaliLightDef *def);

/* Either callback may be NULL. */
void dali_lights_print(const DaliCliOut *out, const DaliLightList *list,
                       const DaliLightsState *state, DaliLightYamlAt yaml,
                       DaliLightTaken taken, void *ctx);
void dali_lights_print_json(const DaliCliOut *out, const DaliLightList *list,
                            const DaliLightsState *state, DaliLightYamlAt yaml,
                            DaliLightTaken taken, void *ctx);
