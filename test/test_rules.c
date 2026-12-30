/*
 * test_rules.c — dispatch rules as text, as bytes, and as a set
 */

#include "unity.h"
#include "dali_rules.h"

#include <stdio.h>
#include <string.h>

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static char              s_capture[8192];
static DaliCliBufferSink s_sink;

static DaliCliOut capture_begin(void)
{
    dali_cli_buffer_sink_init(&s_sink, s_capture, sizeof(s_capture));
    return dali_cli_buffer_out(&s_sink);
}

static bool parse(const char *text, DaliDispatchEntry *out, const char **why, uint8_t *bad)
{
    DaliCliTokens t;
    TEST_ASSERT_EQUAL_MESSAGE(DALI_CLI_TOKENIZE_OK, dali_cli_tokenize(text, &t), text);
    return dali_rule_parse(&t, 0u, out, why, bad);
}

static DaliDispatchEntry rule(const char *text)
{
    DaliDispatchEntry e;
    const char *why = NULL;
    TEST_ASSERT_TRUE_MESSAGE(parse(text, &e, &why, NULL), text);
    TEST_ASSERT_NULL(why);
    return e;
}

static DaliRule packed(const char *text)
{
    DaliDispatchEntry e = rule(text);
    DaliRule r;
    TEST_ASSERT_TRUE(dali_rule_pack(&e, &r));
    return r;
}

static void add(DaliRuleSet *set, const char *text)
{
    DaliRule r = packed(text);
    TEST_ASSERT_TRUE(dali_rules_insert(set, set->count, &r));
}

static const char *text_at(const DaliRuleSet *set, uint8_t at)
{
    static char buf[DALI_RULE_TEXT_MAX];
    DaliDispatchEntry e;
    TEST_ASSERT_TRUE(at < set->count);
    TEST_ASSERT_TRUE(dali_rule_unpack(&set->rule[at], &e));
    TEST_ASSERT_TRUE(dali_rule_format(&e, buf, sizeof(buf)) > 0u);
    return buf;
}

/* One of every shape a rule can take, as it is printed. */
static const char *const k_rules[] = {
    "bus:g0 observe g0", "bus:g15 observe g15", "bus:a0 mirror g3", "bus:a63 mirror a5",
    "bus:b observe b", "bus:b event=0x05 mirror b", "bus:g3 event=0xFF off g3",
    "bus:g3 toggle g4", "d0 recall_max b", "d63 off a63", "d3:1 event=0x02A recall_max g2",
    "d3:0 toggle g2", "d3:31 toggle g2", "d3 type=3 recall_max g2",
    "d3 type=0 event=0x000 recall_min g2", "d3 type=31 event=0x3FF go_to_last g15",
    "dg0 dim_up a0", "dg31 off g1", "ig3 type=3 recall_max g1", "ig31 dim_down g0",
    "g20 toggle g5", "g3 type=1 event=0x002 toggle g5", "none scene=4 a7", "none scene=0 b",
    "none:31 type=31 event=0x3FF scene=15 a63", "none type=3 recall_max b", "none:0 off g0",
};
#define RULE_COUNT (sizeof(k_rules) / sizeof(k_rules[0]))

/* ── Text ────────────────────────────────────────────────────────────────── */

static void test_every_shape_reads_back_as_it_prints(void)
{
    size_t longest = 0u;
    for (size_t i = 0u; i < RULE_COUNT; i++) {
        DaliDispatchEntry e = rule(k_rules[i]);
        char buf[DALI_RULE_TEXT_MAX];
        size_t len = dali_rule_format(&e, buf, sizeof(buf));
        TEST_ASSERT_EQUAL_STRING(k_rules[i], buf);
        TEST_ASSERT_EQUAL_size_t(strlen(buf), len);
        longest = len > longest ? len : longest;

        /* One byte short is nothing, not a rule cut to a different one. */
        TEST_ASSERT_EQUAL_size_t(0u, dali_rule_format(&e, buf, len));
        TEST_ASSERT_EQUAL_STRING("", buf);
        TEST_ASSERT_EQUAL_size_t(len, dali_rule_format(&e, buf, len + 1u));
    }
    /* `rule set 32 ` and the longest rule fit a shell line, 79 characters. */
    TEST_ASSERT_TRUE(strlen("rule set 32 ") + longest <= 79u);
}

/* The fields, not only that the text survives a round trip. */
static void test_fields(void)
{
    DaliDispatchEntry e = rule("d3:1 event=0x02A recall_max g2");
    TEST_ASSERT_EQUAL(DALI_EVENT_FRAME_INPUT_24BIT, e.key.frame_kind);
    TEST_ASSERT_EQUAL(DALI_EVENT_ADDRESS_SHORT, e.key.address_kind);
    TEST_ASSERT_EQUAL_UINT8(3u, e.key.address);
    TEST_ASSERT_EQUAL_UINT8(1u, e.key.instance);
    TEST_ASSERT_EQUAL_HEX16(0x02Au, e.key.event_information);
    TEST_ASSERT_FALSE(e.key.match_instance_type);
    TEST_ASSERT_EQUAL(DALI_DISPATCH_ACTION_RECALL_MAX, e.action);
    TEST_ASSERT_EQUAL(DALI_ADDR_GROUP, e.output.type);
    TEST_ASSERT_EQUAL_UINT8(2u, e.output.address);

    e = rule("bus:g0 observe g0");
    TEST_ASSERT_EQUAL(DALI_EVENT_FRAME_LEGACY_16BIT, e.key.frame_kind);
    TEST_ASSERT_EQUAL(DALI_EVENT_ADDRESS_GROUP, e.key.address_kind);
    TEST_ASSERT_EQUAL_HEX16(DALI_DISPATCH_EVENT_ANY, e.key.event_information);
    TEST_ASSERT_EQUAL_UINT8(DALI_DISPATCH_INSTANCE_ANY, e.key.instance);
    TEST_ASSERT_EQUAL(DALI_DISPATCH_GROUP_EITHER, e.key.group_kind);

    e = rule("ig3 type=3 recall_max g1");
    TEST_ASSERT_EQUAL(DALI_EVENT_ADDRESS_GROUP, e.key.address_kind);
    TEST_ASSERT_EQUAL(DALI_DISPATCH_GROUP_INSTANCE, e.key.group_kind);
    TEST_ASSERT_TRUE(e.key.match_instance_type);
    TEST_ASSERT_EQUAL_UINT8(3u, e.key.instance_type);
    TEST_ASSERT_EQUAL(DALI_DISPATCH_GROUP_DEVICE, rule("dg3 off g1").key.group_kind);
    TEST_ASSERT_EQUAL(DALI_DISPATCH_GROUP_EITHER, rule("g3 off g1").key.group_kind);

    e = rule("none scene=4 a7");
    TEST_ASSERT_EQUAL(DALI_EVENT_ADDRESS_INVALID, e.key.address_kind);
    TEST_ASSERT_EQUAL(DALI_DISPATCH_ACTION_SCENE, e.action);
    TEST_ASSERT_EQUAL_UINT8(4u, e.scene);
    TEST_ASSERT_EQUAL(DALI_ADDR_SHORT, e.output.type);
}

static void test_other_spellings_of_the_same_rule(void)
{
    static const char *const pairs[][2] = {
        { "d3 event=42 type=3 off g2", "d3 type=3 event=0x02A off g2" },   /* any order, decimal */
        { "d3 event=any off g2", "d3 off g2" },
        { "bus:broadcast observe broadcast", "bus:b observe b" },
        { "d3 off 7", "d3 off a7" },                                       /* a bare short address */
        { "  d3   off\tg2 ", "d3 off g2" },
    };
    for (size_t i = 0u; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        DaliRule a = packed(pairs[i][0]), b = packed(pairs[i][1]);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(b.b, a.b, DALI_RULE_BYTES, pairs[i][0]);
    }
}

static void test_refusals_name_the_token_and_the_reason(void)
{
    static const struct { const char *text; uint8_t bad; const char *why; } k[] = {
        { "off", 0u, "a source is" },            { "x3 off g1", 0u, "a source is" },
        { "d64 off g1", 0u, "0-63" },            { "d3: off g1", 0u, "a source is" },
        { "d3:32 off g1", 0u, "a source is" },   { "d off g1", 0u, "a source is" },
        { "d-1 off g1", 0u, "a source is" },     { "d3x off g1", 0u, "a source is" },
        { "dg4:1 off g1", 0u, "a source is" },   { "g4:1 off g1", 0u, "a source is" },
        { "dg32 off g1", 0u, "0-31" },           { "none: off g1", 0u, "a source is" },
        { "bus: observe g1", 0u, "a source is" }, { "bus:5 observe g1", 0u, "a source is" },
        { "bus:d5 observe g1", 0u, "a source is" }, { "bus:g16 observe g1", 0u, "a source is" },
        { "bus:a64 observe g1", 0u, "a source is" },
        { "bus:g1 type=3 observe g1", 0u, "no instance type" },
        { "bus:g1 event=0x100 observe g1", 0u, "one byte" },
        { "d3:1 type=1 off g1", 0u, "together" },
        { "d3 observe g1", 0u, "need a bus: source" },
        { "g0 mirror g0", 0u, "need a bus: source" },
        { "d3", 1u, "an action follows" },       { "d3 type=3", 2u, "an action follows" },
        { "d3 type=32 off g1", 1u, "0-31" },     { "d3 type= off g1", 1u, "0-31" },
        { "d3 type=1 type=1 off g1", 2u, "once" }, { "d3 event=0x400 off g1", 1u, "0x3FF" },
        { "d3 event=1 event=1 off g1", 2u, "once" }, { "d3 event=ANY off g1", 1u, "0x3FF" },
        { "d3 dance g1", 1u, "an action is" },   { "d3 scene g1", 1u, "an action is" },
        { "d3 scene=16 g1", 1u, "an action is" }, { "d3 scene= g1", 1u, "an action is" },
        { "d3 recall-max g1", 1u, "an action is" }, { "d3 OFF g1", 1u, "an action is" },
        { "d3 off", 2u, "a target follows" },    { "d3 off g16", 2u, "a target is" },
        { "d3 off a64", 2u, "a target is" },     { "d3 off d3", 2u, "a target is" },
        { "d3 off g1 g2", 3u, "ends with its target" },
        { "d3 off g1 event=1", 3u, "ends with its target" },
    };
    for (size_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        DaliDispatchEntry e;
        memset(&e, 0xA5, sizeof(e));
        DaliDispatchEntry before = e;
        const char *why = NULL;
        uint8_t bad = 0xEEu;
        TEST_ASSERT_FALSE_MESSAGE(parse(k[i].text, &e, &why, &bad), k[i].text);
        TEST_ASSERT_NOT_NULL_MESSAGE(why, k[i].text);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, k[i].why), k[i].text);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(k[i].bad, bad, k[i].text);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(&before, &e, sizeof(e), k[i].text);
    }
}

static void test_parse_starts_where_it_is_told(void)
{
    DaliCliTokens t;
    DaliDispatchEntry e;
    uint8_t bad = 0u;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK,
                      dali_cli_tokenize("rule set 3 none:1 type=3 event=0x02A scene=4 g2", &t));
    TEST_ASSERT_TRUE(dali_rule_parse(&t, 3u, &e, NULL, NULL));
    TEST_ASSERT_EQUAL_UINT8(1u, e.key.instance);
    TEST_ASSERT_FALSE(dali_rule_parse(&t, 2u, &e, NULL, &bad));
    TEST_ASSERT_EQUAL_UINT8(2u, bad);
    TEST_ASSERT_FALSE(dali_rule_parse(&t, t.count, &e, NULL, &bad));
    TEST_ASSERT_EQUAL_UINT8(t.count, bad);
}

static void test_action_names(void)
{
    TEST_ASSERT_EQUAL_UINT8(10u, dali_rule_action_count());
    TEST_ASSERT_EQUAL_STRING("observe", dali_rule_action_name(DALI_DISPATCH_ACTION_OBSERVE));
    TEST_ASSERT_EQUAL_STRING("toggle", dali_rule_action_name(DALI_DISPATCH_ACTION_TOGGLE));
    for (uint8_t i = 0u; i < dali_rule_action_count(); i++) {
        TEST_ASSERT_NOT_NULL(dali_rule_action_name((DaliDispatchAction)i));
    }
    TEST_ASSERT_NULL(dali_rule_action_name((DaliDispatchAction)10));
}

/* ── Bytes ───────────────────────────────────────────────────────────────── */

static void test_pack_and_unpack(void)
{
    for (size_t i = 0u; i < RULE_COUNT; i++) {
        DaliRule r = packed(k_rules[i]), again;
        DaliDispatchEntry e;
        TEST_ASSERT_TRUE(dali_rule_unpack(&r, &e));
        TEST_ASSERT_TRUE(dali_rule_pack(&e, &again));
        TEST_ASSERT_EQUAL_MEMORY(r.b, again.b, DALI_RULE_BYTES);
        for (size_t j = 0u; j < i; j++) {
            DaliRule other = packed(k_rules[j]);
            TEST_ASSERT_TRUE_MESSAGE(memcmp(r.b, other.b, DALI_RULE_BYTES) != 0, k_rules[i]);
        }
    }

    /* A scene left over from another action is not part of the rule. */
    DaliDispatchEntry e = rule("d3 off g1");
    DaliRule plain = packed("d3 off g1"), r;
    e.scene = 9u;
    TEST_ASSERT_TRUE(dali_rule_pack(&e, &r));
    TEST_ASSERT_EQUAL_MEMORY(plain.b, r.b, DALI_RULE_BYTES);

    /* The layout is what flash holds, so it is fixed here byte by byte. */
    static const uint8_t expected[DALI_RULE_BYTES] = {
        0x02u | (0x02u << 2) | (0x02u << 4) | 0x40u, 3u, 0x2Au, 0x01u, 0xFFu, 7u, 1u, 12u, 8u, 5u
    };
    r = packed("ig3 type=7 event=0x12A scene=5 g12");
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, r.b, DALI_RULE_BYTES);
}

/* Any single byte changed gives either a different good rule, that packs back to
 * the same bytes, or nothing. Never a rule that says something else. */
static void test_unpack_takes_only_what_pack_makes(void)
{
    unsigned refused = 0u, taken = 0u;
    for (size_t i = 0u; i < RULE_COUNT; i++) {
        for (unsigned at = 0u; at < DALI_RULE_BYTES; at++) {
            for (unsigned value = 0u; value <= 0xFFu; value++) {
                DaliRule r = packed(k_rules[i]), again;
                DaliDispatchEntry e;
                r.b[at] = (uint8_t)value;
                if (!dali_rule_unpack(&r, &e)) {
                    refused++;
                    continue;
                }
                taken++;
                char buf[DALI_RULE_TEXT_MAX];
                TEST_ASSERT_TRUE(dali_rule_valid(&e, NULL));
                TEST_ASSERT_TRUE(dali_rule_format(&e, buf, sizeof(buf)) > 0u);
                again = packed(buf);
                TEST_ASSERT_EQUAL_MEMORY_MESSAGE(r.b, again.b, DALI_RULE_BYTES, buf);
            }
        }
    }
    TEST_ASSERT_TRUE(refused > 1000u && taken > 1000u);
}

/* ── Coverage ────────────────────────────────────────────────────────────── */

/* Does the engine itself match this event with this rule? A frame it cannot
 * queue is still a match, so no scheduler is needed. */
static bool engine_matches(const DaliDispatchEntry *entry, const DaliInputEvent *event)
{
    DaliDispatchEntry e = *entry;
    DaliDispatchResult result;
    memset(&result, 0, sizeof(result));
    e.action = DALI_DISPATCH_ACTION_OFF;
    return dali_dispatch(&e, 1u, event, NULL, &result) != DALI_OK || result.matched;
}

static void test_covers_agrees_with_the_engine(void)
{
    static const char *const k_more[] = {
        "d3 off g1", "d3:1 off g1", "d3:2 off g1", "d3 type=1 off g1", "d3 event=0x002 off g1",
        "d3:1 event=0x002 off g1", "d3 type=1 event=0x002 off g1", "d4 off g1", "g3 off g1",
        "dg3 off g1", "ig3 off g1", "ig3 type=1 off g1", "g3 event=0x002 off g1", "none off g1",
        "none:1 off g1", "none:1 type=1 off g1", "none type=1 off g1", "bus:g3 off g1",
        "bus:a3 off g1", "bus:b off g1", "bus:g3 event=0x02 off g1", "bus:g3 event=0x05 off g1",
    };
    enum { MORE = sizeof(k_more) / sizeof(k_more[0]) };

    /* Every event the five source schemes and a coupler can make of a few small
     * numbers, so that each rule above matches some and misses others. */
    static DaliInputEvent events[512];
    unsigned count = 0u;
    static const uint32_t infos[] = { 0x002u, 0x005u };
    for (unsigned info = 0u; info < 2u; info++) {
        for (uint32_t n = 1u; n <= 4u; n++) {
            for (uint32_t m = 1u; m <= 3u; m++) {
                const uint32_t frames[] = {
                    0x800000u | (n << 17) | (m << 10) | infos[info] | 0x8000u, /* instance      */
                    (n << 17) | (m << 10) | infos[info],                       /* device        */
                    (n << 17) | 0x8000u | (m << 10) | infos[info],             /* device/inst   */
                    0x800000u | (n << 17) | (m << 10) | infos[info],           /* device group  */
                    0xC00000u | (n << 17) | (m << 10) | infos[info],           /* instance grp  */
                };
                for (unsigned f = 0u; f < sizeof(frames) / sizeof(frames[0]); f++) {
                    DaliFrame frame = { .data = frames[f], .bit_length = 24u };
                    if (dali_event_parse_frame(&frame, &events[count]) == DALI_OK) count++;
                }
            }
            const uint32_t legacy[] = {
                (0x81u | (n << 1)) << 8, (0x01u | (n << 1)) << 8, 0xFF00u,
            };
            for (unsigned f = 0u; f < 3u; f++) {
                DaliFrame frame = { .data = legacy[f] | infos[info], .bit_length = 16u };
                if (dali_event_parse_frame(&frame, &events[count]) == DALI_OK) count++;
            }
        }
    }
    TEST_ASSERT_TRUE(count > 60u);

    unsigned covered = 0u, exact = 0u;
    for (unsigned a = 0u; a < MORE; a++) {
        for (unsigned b = 0u; b < MORE; b++) {
            DaliDispatchEntry ea = rule(k_more[a]), eb = rule(k_more[b]);
            bool all = true;
            unsigned hits = 0u;
            for (unsigned i = 0u; i < count; i++) {
                if (!engine_matches(&eb, &events[i])) continue;
                hits++;
                all = all && engine_matches(&ea, &events[i]);
            }
            char pair[96];
            snprintf(pair, sizeof(pair), "'%s' over '%s'", k_more[a], k_more[b]);
            TEST_ASSERT_TRUE_MESSAGE(hits > 0u, pair);
            if (dali_rule_covers(&ea.key, &eb.key)) {
                covered++;
                TEST_ASSERT_TRUE_MESSAGE(all, pair);
            } else if (!all) {
                exact++;
            }
        }
    }
    /* It says yes often enough to be useful, and no wherever that is right. */
    TEST_ASSERT_TRUE(covered > MORE && exact > 200u);
}

/* ── Sets ────────────────────────────────────────────────────────────────── */

static void test_set_operations(void)
{
    DaliRuleSet set;
    memset(&set, 0, sizeof(set));
    add(&set, "d1 off g1");
    add(&set, "d2 off g1");
    add(&set, "d3 off g1");

    DaliRule r = packed("d9 off g1");
    TEST_ASSERT_TRUE(dali_rules_insert(&set, 0u, &r));
    TEST_ASSERT_EQUAL_STRING("d9 off g1", text_at(&set, 0u));
    TEST_ASSERT_EQUAL_STRING("d3 off g1", text_at(&set, 3u));

    TEST_ASSERT_TRUE(dali_rules_move(&set, 0u, 2u));      /* 1 2 9 3 */
    TEST_ASSERT_EQUAL_STRING("d1 off g1", text_at(&set, 0u));
    TEST_ASSERT_EQUAL_STRING("d9 off g1", text_at(&set, 2u));
    TEST_ASSERT_TRUE(dali_rules_move(&set, 3u, 0u));      /* 3 1 2 9 */
    TEST_ASSERT_EQUAL_STRING("d3 off g1", text_at(&set, 0u));
    TEST_ASSERT_EQUAL_STRING("d9 off g1", text_at(&set, 3u));
    TEST_ASSERT_TRUE(dali_rules_move(&set, 1u, 1u));
    TEST_ASSERT_EQUAL_STRING("d1 off g1", text_at(&set, 1u));

    TEST_ASSERT_TRUE(dali_rules_replace(&set, 1u, &r));
    TEST_ASSERT_TRUE(dali_rules_remove(&set, 0u));        /* 9 2 9 */
    TEST_ASSERT_EQUAL_UINT8(3u, set.count);
    TEST_ASSERT_EQUAL_STRING("d9 off g1", text_at(&set, 0u));
    TEST_ASSERT_EQUAL_STRING("d2 off g1", text_at(&set, 1u));

    DaliRuleSet before = set;
    TEST_ASSERT_FALSE(dali_rules_insert(&set, 4u, &r));
    TEST_ASSERT_FALSE(dali_rules_replace(&set, 3u, &r));
    TEST_ASSERT_FALSE(dali_rules_remove(&set, 3u));
    TEST_ASSERT_FALSE(dali_rules_move(&set, 3u, 0u));
    TEST_ASSERT_FALSE(dali_rules_move(&set, 0u, 3u));
    TEST_ASSERT_TRUE(dali_rules_equal(&before, &set));

    /* Bytes past the count are not part of a set. */
    before.rule[5].b[0] ^= 0xFFu;
    TEST_ASSERT_TRUE(dali_rules_equal(&before, &set));
    TEST_ASSERT_TRUE(dali_rules_remove(&before, 2u));
    TEST_ASSERT_FALSE(dali_rules_equal(&before, &set));
}

static void test_a_full_set(void)
{
    DaliRuleSet set;
    memset(&set, 0, sizeof(set));
    char text[24];
    for (unsigned i = 0u; i < DALI_RULES_MAX; i++) {
        snprintf(text, sizeof(text), "d%u off g1", i);
        add(&set, text);
    }
    DaliRule r = packed("none off g1");
    TEST_ASSERT_FALSE(dali_rules_insert(&set, 0u, &r));
    TEST_ASSERT_EQUAL_UINT8(DALI_RULES_MAX, set.count);
    TEST_ASSERT_TRUE(dali_rules_move(&set, 0u, DALI_RULES_MAX - 1u));
    TEST_ASSERT_EQUAL_STRING("d0 off g1", text_at(&set, DALI_RULES_MAX - 1u));
    TEST_ASSERT_TRUE(dali_rules_remove(&set, DALI_RULES_MAX - 1u));
    TEST_ASSERT_TRUE(dali_rules_insert(&set, 31u, &r));
    TEST_ASSERT_EQUAL_STRING("none off g1", text_at(&set, 31u));
}

static void test_covered_by_names_the_first(void)
{
    DaliRuleSet set;
    memset(&set, 0, sizeof(set));
    add(&set, "d3:1 event=0x002 off g1");
    add(&set, "d3:1 off g1");
    add(&set, "d3 off g1");
    add(&set, "d3:1 event=0x005 off g2");
    add(&set, "d3:1 event=0x002 toggle g2");
    TEST_ASSERT_EQUAL_UINT8(DALI_RULES_MAX, dali_rules_covered_by(&set, 0u));
    TEST_ASSERT_EQUAL_UINT8(DALI_RULES_MAX, dali_rules_covered_by(&set, 1u));
    TEST_ASSERT_EQUAL_UINT8(DALI_RULES_MAX, dali_rules_covered_by(&set, 2u));
    TEST_ASSERT_EQUAL_UINT8(1u, dali_rules_covered_by(&set, 3u));
    TEST_ASSERT_EQUAL_UINT8(0u, dali_rules_covered_by(&set, 4u));
    TEST_ASSERT_EQUAL_UINT8(DALI_RULES_MAX, dali_rules_covered_by(&set, 5u));
}

/* ── The stored form ─────────────────────────────────────────────────────── */

static void test_blob_round_trip(void)
{
    DaliRuleSet set, back;
    uint8_t blob[DALI_RULES_BLOB_MAX];
    memset(&set, 0, sizeof(set));
    for (size_t i = 0u; i < RULE_COUNT; i++) add(&set, k_rules[i]);

    uint32_t len = dali_rules_encode(&set, blob, sizeof(blob));
    TEST_ASSERT_EQUAL_UINT32(DALI_RULES_BLOB_HEAD + RULE_COUNT * DALI_RULE_BYTES, len);
    TEST_ASSERT_EQUAL_MEMORY("DRL\x01", blob, 4u);
    memset(&back, 0xA5, sizeof(back));
    TEST_ASSERT_EQUAL(DALI_OK, dali_rules_decode(blob, len, &back));
    TEST_ASSERT_TRUE(dali_rules_equal(&set, &back));
    TEST_ASSERT_EQUAL_UINT32(0u, dali_rules_encode(&set, blob, len - 1u));

    /* No rules is a set of its own, not the absence of one. */
    set.count = 0u;
    TEST_ASSERT_EQUAL_UINT32(DALI_RULES_BLOB_HEAD, dali_rules_encode(&set, blob, sizeof(blob)));
    TEST_ASSERT_EQUAL(DALI_OK, dali_rules_decode(blob, DALI_RULES_BLOB_HEAD, &back));
    TEST_ASSERT_EQUAL_UINT8(0u, back.count);
}

static void test_blob_refuses_what_is_not_whole(void)
{
    DaliRuleSet set, out, before;
    uint8_t blob[DALI_RULES_BLOB_MAX + 1u];
    memset(&set, 0, sizeof(set));
    add(&set, "d3 off g1");
    add(&set, "bus:g0 observe g0");
    memset(blob, 0, sizeof(blob));
    uint32_t len = dali_rules_encode(&set, blob, sizeof(blob));
    memset(&out, 0x5A, sizeof(out));
    before = out;

    for (uint32_t cut = 0u; cut < len; cut++) {
        TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_rules_decode(blob, cut, &out));
    }
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_rules_decode(blob, len + 1u, &out));
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_rules_decode(NULL, len, &out));

    static const struct { uint32_t at; uint8_t value; } k[] = {
        { 0u, 'X' }, { 3u, 2u }, { 4u, 1u }, { 4u, 3u }, { 4u, 33u },
        { 5u, 0xFFu }, { 5u + 6u, 9u }, { 5u + 8u, 10u }, { 5u + DALI_RULE_BYTES + 1u, 16u },
    };
    for (size_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        uint8_t keep = blob[k[i].at];
        blob[k[i].at] = k[i].value;
        TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_rules_decode(blob, len, &out));
        blob[k[i].at] = keep;
    }
    TEST_ASSERT_EQUAL_MEMORY(&before, &out, sizeof(out));
    TEST_ASSERT_EQUAL(DALI_OK, dali_rules_decode(blob, len, &out));
}

/* ── Printing ────────────────────────────────────────────────────────────── */

static void test_list(void)
{
    DaliRuleSet set;
    memset(&set, 0, sizeof(set));
    DaliRulesState state = { false, false, 2u };
    add(&set, "bus:g0 observe g0");
    add(&set, "d3 off g1");
    add(&set, "d3:1 toggle g1");

    DaliCliOut out = capture_begin();
    dali_rules_print(&out, &set, &state);
    TEST_ASSERT_EQUAL_STRING("rules: 3 of 32, from the YAML\r\n"
                             "   1  bus:g0 observe g0\r\n"
                             "   2  d3 off g1\r\n"
                             "   3  d3:1 toggle g1\r\n"
                             "      never runs: rule 2 matches everything it does\r\n",
                             s_capture);

    state.stored = true;
    set.count = 0u;
    out = capture_begin();
    dali_rules_print(&out, &set, &state);
    TEST_ASSERT_EQUAL_STRING("rules: 0 of 32, stored on this device\r\n"
                             "rules: the YAML's 2 are not in use; 'rule forget' goes back to "
                             "them\r\n", s_capture);

    state.unsaved = true;
    state.yaml_count = 0u;
    out = capture_begin();
    dali_rules_print(&out, &set, &state);
    TEST_ASSERT_EQUAL_STRING("rules: 0 of 32, changed and not saved\r\n", s_capture);
}

static void test_json(void)
{
    DaliRuleSet set;
    memset(&set, 0, sizeof(set));
    DaliRulesState state = { true, false, 4u };
    DaliCliOut out = capture_begin();
    dali_rules_print_json(&out, &set, &state);
    TEST_ASSERT_EQUAL_STRING("{\r\n  \"schema_version\": 1, \"max\": 32, \"stored\": true, "
                             "\"unsaved\": false, \"yaml_count\": 4,\r\n  \"rules\": []\r\n}\r\n",
                             s_capture);

    add(&set, "ig3 type=3 event=0x02A scene=4 g1");
    add(&set, "bus:b mirror a5");
    add(&set, "bus:b event=0x05 observe b");
    out = capture_begin();
    dali_rules_print_json(&out, &set, &state);
    TEST_ASSERT_NOT_NULL(strstr(s_capture,
        "    {\"position\": 1, \"text\": \"ig3 type=3 event=0x02A scene=4 g1\", \"from\": \"ig3\", "
        "\"type\": 3, \"event\": 42, \"action\": \"scene\", \"scene\": 4, \"to\": \"g1\"},\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(s_capture,
        "    {\"position\": 2, \"text\": \"bus:b mirror a5\", \"from\": \"bus:b\", "
        "\"action\": \"mirror\", \"to\": \"a5\"},\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(s_capture,
        "\"event\": 5, \"action\": \"observe\", \"to\": \"b\", \"covered_by\": 2}\r\n  ]\r\n}\r\n"));
}

void setUp(void) { dali_dispatch_init(); }
void tearDown(void) {}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_every_shape_reads_back_as_it_prints);
    RUN_TEST(test_fields);
    RUN_TEST(test_other_spellings_of_the_same_rule);
    RUN_TEST(test_refusals_name_the_token_and_the_reason);
    RUN_TEST(test_parse_starts_where_it_is_told);
    RUN_TEST(test_action_names);
    RUN_TEST(test_pack_and_unpack);
    RUN_TEST(test_unpack_takes_only_what_pack_makes);
    RUN_TEST(test_covers_agrees_with_the_engine);
    RUN_TEST(test_set_operations);
    RUN_TEST(test_a_full_set);
    RUN_TEST(test_covered_by_names_the_first);
    RUN_TEST(test_blob_round_trip);
    RUN_TEST(test_blob_refuses_what_is_not_whole);
    RUN_TEST(test_list);
    RUN_TEST(test_json);
    return UNITY_END();
}
