#pragma once

/*
 * dali_rules.h - dispatch rules as text, as bytes, and as an ordered set
 *
 * dali_dispatch.h runs a table of rules. This is how an operator writes that
 * table on a running device: the text the shell's `rule` verb takes and prints,
 * the check that a rule can match a real frame, the set operations, and the
 * blob the integration keeps in flash. All pure functions over caller-owned
 * state; nothing here sends a frame or touches flash.
 *
 * A rule reads left to right, `<from> [type=N] [event=N] <action> <to>`:
 *
 *   bus:g0 observe g3                a coupler's frame to group 0, seen as g3's
 *   bus:a12 mirror g3                one to short address 12, sent on to group 3
 *   d3:1 event=0x002 toggle g2       input device 3, instance 1, short press
 *   dg4 off g1, ig4 off g1           device group 4, instance group 4
 *   g4 off g1                        either of the two
 *   none type=3 recall_max b         an event that names no device or group
 *
 *   <from>    `bus:` and a gear target is a 16-bit frame another master sent to
 *             that target. The rest are Part 103 events, by their source:
 *             dN or dN:I, dgN, igN, gN, none or none:I.
 *   event=N   the 10 event information bits; for `bus:`, the command or level
 *             byte. Absent, or `any`: every event.
 *   type=N    the instance type the event must carry.
 *   <action>  the YAML's own names, and scene=N.
 *   <to>      aN, gN or b.
 *
 * It says exactly what a `headless_dispatch:` entry can, and no more, so a rule
 * goes either way without loss. The checks are the YAML schema's, in
 * _validate_dispatch_entry() in esphome/components/dali/__init__.py; the two
 * must agree.
 *
 * The first rule that matches an event is the only one that runs, so order is
 * part of what a set says.
 */

#include "dali_cli.h"
#include "dali_dispatch.h"

/* How many rules a set, and the dispatch table, can hold. */
#define DALI_RULES_MAX         32u

/* Longest rule text, terminator included: "none:31 type=31 event=0x3FF
 * scene=15 a63" is 40 characters. */
#define DALI_RULE_TEXT_MAX     48u

/* ---------------------------------------------------------------------------
 * One rule
 * --------------------------------------------------------------------------*/

/* One rule in 10 bytes, the form a set and the blob hold. A field the rule does
 * not use is zero, so equal rules are equal bytes. */
#define DALI_RULE_BYTES        10u
typedef struct {
    uint8_t b[DALI_RULE_BYTES];
} DaliRule;

/*
 * Can this rule match a frame that exists, and send one that does? On false,
 * *why is one sentence for the operator. `why` may be NULL.
 */
bool dali_rule_valid(const DaliDispatchEntry *entry, const char **why);

/* False, writing nothing, for an entry dali_rule_valid() refuses. */
bool dali_rule_pack(const DaliDispatchEntry *entry, DaliRule *out);
/* False, writing nothing, for bytes no valid rule packs to. */
bool dali_rule_unpack(const DaliRule *rule, DaliDispatchEntry *out);

/*
 * Read a rule from tokens `first` onward. On false, *why says what is wrong and
 * *bad is the token at fault, or t->count when one is missing.
 */
bool dali_rule_parse(const DaliCliTokens *t, uint8_t first, DaliDispatchEntry *out,
                     const char **why, uint8_t *bad);

/* The text dali_rule_parse() reads back to the same rule. Returns its length,
 * or 0 when the rule is not valid or `cap` is too small. */
size_t dali_rule_format(const DaliDispatchEntry *entry, char *buf, size_t cap);

/*
 * True when every event `later` matches is matched by `earlier` too. Placed
 * after it, `later` then never runs.
 */
bool dali_rule_covers(const DaliDispatchKey *earlier, const DaliDispatchKey *later);

/* Action names, as the YAML and the rule text write them, in enum order. */
uint8_t     dali_rule_action_count(void);
const char *dali_rule_action_name(DaliDispatchAction action);  /* NULL if none */

/* ---------------------------------------------------------------------------
 * A set of rules, in order
 *
 * Positions count from 0 here. The shell counts from 1.
 * --------------------------------------------------------------------------*/

typedef struct {
    uint8_t  count;
    DaliRule rule[DALI_RULES_MAX];
} DaliRuleSet;

/* Each returns false, changing nothing, when the position does not exist or the
 * set is full. Inserting at `count` appends. */
bool dali_rules_insert(DaliRuleSet *set, uint8_t at, const DaliRule *rule);
bool dali_rules_replace(DaliRuleSet *set, uint8_t at, const DaliRule *rule);
bool dali_rules_remove(DaliRuleSet *set, uint8_t at);
/* Take the rule at `from` out and put it back so that it stands at `to`. */
bool dali_rules_move(DaliRuleSet *set, uint8_t from, uint8_t to);

bool dali_rules_equal(const DaliRuleSet *a, const DaliRuleSet *b);

/* The first rule before `at` that covers it, or DALI_RULES_MAX when none does. */
uint8_t dali_rules_covered_by(const DaliRuleSet *set, uint8_t at);

/* ---------------------------------------------------------------------------
 * The stored form
 *
 * "DRL", a version byte, the count, then the rules. An empty set is a set: a
 * device told to have no rules must not fall back on the YAML's.
 * --------------------------------------------------------------------------*/

#define DALI_RULES_BLOB_VERSION 1u
#define DALI_RULES_BLOB_HEAD    5u
#define DALI_RULES_BLOB_MAX     (DALI_RULES_BLOB_HEAD + DALI_RULES_MAX * DALI_RULE_BYTES)

/* Returns the length, or 0 when `cap` is too small. */
uint32_t dali_rules_encode(const DaliRuleSet *set, uint8_t *out, uint32_t cap);

/* Decodes into *out only when the whole blob is good: the length exact, and
 * every rule valid. DALI_ERR_INVALID otherwise, with *out untouched. */
DaliError dali_rules_decode(const uint8_t *blob, uint32_t len, DaliRuleSet *out);

/* ---------------------------------------------------------------------------
 * What an integration does with a set
 *
 * One set runs at a time. It starts as the one stored on the device or, with
 * none stored, the YAML's. Edits run at once and are kept over a restart only
 * when saved.
 * --------------------------------------------------------------------------*/

typedef enum {
    DALI_RULES_SAVE = 0,   /* store the running set; it replaces the YAML's       */
    DALI_RULES_REVERT,     /* run what was last stored, or the YAML's, again      */
    DALI_RULES_FORGET,     /* erase what is stored, and run the YAML's            */
} DaliRulesKeep;

/* ---------------------------------------------------------------------------
 * Printing
 * --------------------------------------------------------------------------*/

/* Where the running set came from, as the integration knows it. */
typedef struct {
    bool    stored;      /* set on this device and kept in flash, not the YAML's */
    bool    unsaved;     /* changed since it was last loaded or saved            */
    uint8_t yaml_count;  /* rules under `headless_dispatch:` in the YAML         */
} DaliRulesState;

/* `rule list`: a line on where the set stands, then one numbered line a rule. */
void dali_rules_print(const DaliCliOut *out, const DaliRuleSet *set,
                      const DaliRulesState *state);

/* `export rules`: the same as one JSON object, for a page to build a view from. */
void dali_rules_print_json(const DaliCliOut *out, const DaliRuleSet *set,
                           const DaliRulesState *state);
