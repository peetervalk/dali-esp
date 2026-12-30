/*
 * test_lights.c — lights set up on the device: names, options, lists, storage
 */

#include "unity.h"
#include "dali_lights.h"

#include <stdio.h>
#include <string.h>

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static char              s_capture[4096];
static DaliCliBufferSink s_sink;

static DaliCliOut capture_begin(void)
{
    dali_cli_buffer_sink_init(&s_sink, s_capture, sizeof(s_capture));
    return dali_cli_buffer_out(&s_sink);
}

static DaliLightDef light(const char *to, const char *name)
{
    DaliTarget target;
    TEST_ASSERT_TRUE_MESSAGE(dali_cli_parse_target(to, &target), to);
    DaliLightDef d = dali_light_def_for(target);
    TEST_ASSERT_TRUE(strlen(name) <= DALI_LIGHT_NAME_MAX);
    memcpy(d.name, name, strlen(name));
    return d;
}

static DaliLightDef s_store[DALI_LIGHTS_MAX];
static DaliLightList list_of(uint8_t max)
{
    memset(s_store, 0xA5, sizeof(s_store));
    return (DaliLightList){ .def = s_store, .count = 0u, .max = max };
}

static void add(DaliLightList *list, const char *to, const char *name)
{
    DaliLightDef d = light(to, name);
    TEST_ASSERT_NULL(dali_lights_refuse(list, list->count, &d, NULL));
    TEST_ASSERT_TRUE(dali_lights_put(list, list->count, &d));
}

static bool option(DaliLightDef *d, const char *text)
{
    const char *why = "unset";
    bool ok = dali_light_set_option(d, text, &why);
    TEST_ASSERT_EQUAL(ok, why == NULL);
    return ok;
}

/* ── Names ───────────────────────────────────────────────────────────────── */

static void test_names(void)
{
    static const char *const good[] = {
        "K", "Kitchen", "Hall lamp", "Living Room (left) #2", "~!@$%^&*-_=+[]{};:',.<>?|`",
        "1234567890123456789012345678901",
    };
    static const char *const bad[] = {
        "", " Kitchen", "Kitchen ", " ", "a/b", "say \"hi\"", "back\\slash", "tab\there",
        "K\xC3\xB6\xC3\xB6k", "\x7F", "12345678901234567890123456789012",
    };
    for (size_t i = 0u; i < sizeof(good) / sizeof(good[0]); i++) {
        TEST_ASSERT_TRUE_MESSAGE(dali_light_name_valid(good[i], NULL), good[i]);
    }
    for (size_t i = 0u; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const char *why = NULL;
        TEST_ASSERT_FALSE_MESSAGE(dali_light_name_valid(bad[i], &why), bad[i]);
        TEST_ASSERT_NOT_NULL(why);
    }
    TEST_ASSERT_FALSE(dali_light_name_valid(NULL, NULL));
}

static void test_name_from_the_words_of_a_line(void)
{
    DaliCliTokens t;
    char name[DALI_LIGHT_NAME_MAX + 1u];
    const char *why = NULL;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK, dali_cli_tokenize("light add g3  Hall   lamp 2", &t));
    memset(name, 'x', sizeof(name));
    TEST_ASSERT_TRUE(dali_light_name_from(&t, 3u, name, &why));
    TEST_ASSERT_EQUAL_STRING("Hall lamp 2", name);
    for (size_t i = strlen(name); i < sizeof(name); i++) TEST_ASSERT_EQUAL_UINT8(0u, name[i]);

    TEST_ASSERT_FALSE(dali_light_name_from(&t, t.count, name, &why));
    TEST_ASSERT_EQUAL_STRING("a light needs a name", why);
    TEST_ASSERT_EQUAL_STRING("Hall lamp 2", name);   /* untouched */

    /* 31 characters over several words fit, and 32 do not. */
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK,
                      dali_cli_tokenize("aaaaaaaaaaaaaaa bbbbbbbbbbbbbbb", &t));
    TEST_ASSERT_TRUE(dali_light_name_from(&t, 0u, name, &why));
    TEST_ASSERT_EQUAL_size_t(31u, strlen(name));
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK,
                      dali_cli_tokenize("aaaaaaaaaaaaaaa bbbbbbbbbbbbbbbb", &t));
    TEST_ASSERT_FALSE(dali_light_name_from(&t, 0u, name, &why));
    TEST_ASSERT_NOT_NULL(strstr(why, "31"));
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK,
                      dali_cli_tokenize("aaaaaaaaaaaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbbbbb c d", &t));
    TEST_ASSERT_FALSE(dali_light_name_from(&t, 0u, name, &why));
}

static void test_names_that_clash(void)
{
    static const char *const same[][2] = {
        { "Kitchen", "Kitchen" }, { "Kitchen", "kitchen" }, { "Hall lamp", "hall_lamp" },
        { "Hall lamp", "HALL-LAMP" }, { "a.b", "a b" }, { "K", "k" },
    };
    static const char *const apart[][2] = {
        { "Kitchen", "Kitchen 2" }, { "Kitchen 2", "Kitchen" }, { "Hall", "Hal" },
        { "Hall ", "Hall" }, { "Hall", "Hall_" }, { "a1", "a2" }, { "", "a" }, { "", "_" },
    };
    for (size_t i = 0u; i < sizeof(same) / sizeof(same[0]); i++) {
        TEST_ASSERT_TRUE_MESSAGE(dali_light_names_clash(same[i][0], same[i][1]), same[i][0]);
        TEST_ASSERT_TRUE_MESSAGE(dali_light_names_clash(same[i][1], same[i][0]), same[i][0]);
    }
    for (size_t i = 0u; i < sizeof(apart) / sizeof(apart[0]); i++) {
        TEST_ASSERT_FALSE_MESSAGE(dali_light_names_clash(apart[i][0], apart[i][1]), apart[i][0]);
        TEST_ASSERT_FALSE_MESSAGE(dali_light_names_clash(apart[i][1], apart[i][0]), apart[i][0]);
    }
}

/* ── One light ───────────────────────────────────────────────────────────── */

static void test_options(void)
{
    DaliLightDef d = light("a3", "Desk");
    char buf[DALI_LIGHT_OPTIONS_MAX];
    TEST_ASSERT_EQUAL_size_t(0u, dali_light_format_options(&d, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("", buf);

    TEST_ASSERT_TRUE(option(&d, "min=10") && option(&d, "max=0xC8") && option(&d, "curve=linear") &&
                     option(&d, "query=a5") && option(&d, "groups=5,0,2"));
    TEST_ASSERT_EQUAL_UINT8(10u, d.min_level);
    TEST_ASSERT_EQUAL_UINT8(200u, d.max_level);
    TEST_ASSERT_EQUAL_UINT8(1u, d.curve);
    TEST_ASSERT_EQUAL_UINT8(5u, d.query_address);
    TEST_ASSERT_EQUAL_HEX16(0x0025u, d.member_groups);
    TEST_ASSERT_TRUE(dali_light_def_valid(&d, NULL));
    dali_light_format_options(&d, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING(" min=10 max=200 curve=linear query=a5 groups=0,2,5", buf);

    /* What is printed sets the same light again. */
    DaliLightDef again = light("a3", "Desk");
    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK, dali_cli_tokenize(buf, &t));
    for (uint8_t i = 0u; i < t.count; i++) TEST_ASSERT_TRUE(option(&again, t.tok[i]));
    TEST_ASSERT_EQUAL_MEMORY(&d, &again, sizeof(d));

    TEST_ASSERT_TRUE(option(&d, "min=auto") && option(&d, "max=auto") && option(&d, "curve=auto") &&
                     option(&d, "query=none") && option(&d, "groups=none"));
    again = light("a3", "Desk");
    TEST_ASSERT_EQUAL_MEMORY(&again, &d, sizeof(d));
    TEST_ASSERT_TRUE(option(&d, "to=g7"));
    TEST_ASSERT_EQUAL_UINT8(DALI_ADDR_GROUP, d.target_type);
    TEST_ASSERT_EQUAL_UINT8(7u, d.target_address);
    TEST_ASSERT_TRUE(option(&d, "curve=standard") && option(&d, "to=b"));
    TEST_ASSERT_EQUAL_UINT8(0u, d.curve);
    TEST_ASSERT_EQUAL_UINT8(0u, d.target_address);

    /* The longest there is fits its buffer. */
    d = light("a63", "x");
    TEST_ASSERT_TRUE(option(&d, "min=254") && option(&d, "max=254") && option(&d, "curve=standard") &&
                     option(&d, "query=a63"));
    d.member_groups = 0xFFFFu;
    TEST_ASSERT_TRUE(dali_light_format_options(&d, buf, sizeof(buf)) < sizeof(buf) - 1u);
    TEST_ASSERT_NOT_NULL(strstr(buf, ",14,15"));
}

static void test_options_refused(void)
{
    static const char *const bad[] = {
        "min", "min=", "min=0", "min=255", "min=x", "max=0", "max=256", "curve=", "curve=log",
        "query=", "query=a64", "query=g1", "query=any", "groups=", "groups=16", "groups=1,",
        "groups=,1", "groups=1,,2", "groups=1 2", "groups=0001", "to=", "to=a64", "to=g16",
        "to=d3", "to=none", "=3", "mini=3", "mi=3", "name=x", "", "MIN=3",
    };
    DaliLightDef d = light("a3", "Desk"), before = d;
    for (size_t i = 0u; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_FALSE_MESSAGE(option(&d, bad[i]), bad[i]);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(&before, &d, sizeof(d), bad[i]);
    }
}

static void test_a_whole_light_is_checked(void)
{
    const char *why = NULL;
    DaliLightDef d = light("a3", "Desk");
    TEST_ASSERT_TRUE(option(&d, "min=200") && option(&d, "max=10"));
    TEST_ASSERT_FALSE(dali_light_def_valid(&d, &why));
    TEST_ASSERT_EQUAL_STRING("min is above max", why);
    d = light("g3", "Desk");
    TEST_ASSERT_TRUE(option(&d, "groups=1"));
    TEST_ASSERT_FALSE(dali_light_def_valid(&d, &why));
    TEST_ASSERT_NOT_NULL(strstr(why, "one address"));

    static const struct { size_t at; uint8_t value; } k[] = {
        { offsetof(DaliLightDef, target_type), 3u }, { offsetof(DaliLightDef, target_address), 64u },
        { offsetof(DaliLightDef, query_address), 64u }, { offsetof(DaliLightDef, min_level), 255u },
        { offsetof(DaliLightDef, max_level), 255u }, { offsetof(DaliLightDef, curve), 2u },
        { offsetof(DaliLightDef, name), 0u },
    };
    for (size_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        d = light("a3", "Desk");
        ((uint8_t *)&d)[k[i].at] = k[i].value;
        TEST_ASSERT_FALSE(dali_light_def_valid(&d, NULL));
    }
    memset(d.name, 'x', sizeof(d.name));   /* no terminator */
    TEST_ASSERT_FALSE(dali_light_def_valid(&d, NULL));
    TEST_ASSERT_FALSE(dali_light_def_valid(NULL, NULL));
}

/* ── Lists ───────────────────────────────────────────────────────────────── */

static void test_a_list_refuses_doubles(void)
{
    DaliLightList list = list_of(3u);
    const DaliLightDef *other = NULL;
    add(&list, "g1", "Kitchen");
    add(&list, "a5", "Hall lamp");

    DaliLightDef d = light("g2", "kitchen");
    TEST_ASSERT_NOT_NULL(strstr(dali_lights_refuse(&list, 2u, &d, &other), "name"));
    TEST_ASSERT_EQUAL_PTR(&list.def[0], other);
    d = light("a5", "Porch");
    TEST_ASSERT_NOT_NULL(strstr(dali_lights_refuse(&list, 2u, &d, &other), "drives that"));
    TEST_ASSERT_EQUAL_PTR(&list.def[1], other);
    d = light("g5", "Porch");                       /* group 5 is not address 5 */
    TEST_ASSERT_NULL(dali_lights_refuse(&list, 2u, &d, &other));
    TEST_ASSERT_NULL(other);

    /* Changing a light does not clash with what it was. */
    d = light("g1", "KITCHEN");
    TEST_ASSERT_NULL(dali_lights_refuse(&list, 0u, &d, NULL));
    TEST_ASSERT_NOT_NULL(dali_lights_refuse(&list, 1u, &d, NULL));

    add(&list, "b", "All");
    d = light("g9", "One more");
    TEST_ASSERT_EQUAL_STRING("every spare light is in use", dali_lights_refuse(&list, 3u, &d, NULL));
    TEST_ASSERT_FALSE(dali_lights_put(&list, 3u, &d));
    d = light("g9", "");
    TEST_ASSERT_EQUAL_STRING("a light needs a name", dali_lights_refuse(&list, 0u, &d, NULL));
}

static void test_put_and_remove(void)
{
    DaliLightList list = list_of(4u);
    add(&list, "g1", "One");
    add(&list, "g2", "Two");
    add(&list, "g3", "Three");
    DaliLightDef d = light("g4", "Four");
    TEST_ASSERT_FALSE(dali_lights_put(&list, 4u, &d));
    TEST_ASSERT_TRUE(dali_lights_put(&list, 1u, &d));
    TEST_ASSERT_EQUAL_UINT8(3u, list.count);
    TEST_ASSERT_TRUE(dali_lights_remove(&list, 0u));
    TEST_ASSERT_EQUAL_STRING("Four", list.def[0].name);
    TEST_ASSERT_EQUAL_STRING("Three", list.def[1].name);
    TEST_ASSERT_FALSE(dali_lights_remove(&list, 2u));
    TEST_ASSERT_TRUE(dali_lights_remove(&list, 1u));
    TEST_ASSERT_TRUE(dali_lights_remove(&list, 0u));
    TEST_ASSERT_FALSE(dali_lights_remove(&list, 0u));
}

static void test_the_sum_follows_every_change(void)
{
    DaliLightList list = list_of(4u);
    uint32_t seen[8];
    unsigned n = 0u;
    seen[n++] = dali_lights_sum(&list);
    add(&list, "g1", "One");
    seen[n++] = dali_lights_sum(&list);
    add(&list, "g2", "Two");
    seen[n++] = dali_lights_sum(&list);
    TEST_ASSERT_TRUE(option(&list.def[0], "min=1"));
    seen[n++] = dali_lights_sum(&list);
    DaliLightDef swap = list.def[0];
    list.def[0] = list.def[1];
    list.def[1] = swap;
    seen[n++] = dali_lights_sum(&list);
    for (unsigned i = 0u; i < n; i++) {
        for (unsigned j = 0u; j < i; j++) TEST_ASSERT_NOT_EQUAL(seen[i], seen[j]);
    }
    list.def[1] = list.def[0];                     /* and back */
    list.def[0] = swap;
    TEST_ASSERT_TRUE(option(&list.def[0], "min=auto"));
    TEST_ASSERT_EQUAL_HEX32(seen[2], dali_lights_sum(&list));
    TEST_ASSERT_TRUE(dali_lights_remove(&list, 1u));
    TEST_ASSERT_EQUAL_HEX32(seen[1], dali_lights_sum(&list));
}

/* ── The stored form ─────────────────────────────────────────────────────── */

static void test_blob_round_trip(void)
{
    static uint8_t blob[DALI_LIGHTS_BLOB_MAX];
    DaliLightDef back_def[DALI_LIGHTS_MAX];
    DaliLightList back = { .def = back_def, .count = 9u, .max = DALI_LIGHTS_MAX };
    DaliLightList list = list_of(DALI_LIGHTS_MAX);
    uint8_t left = 7u;

    TEST_ASSERT_EQUAL_UINT32(DALI_LIGHTS_BLOB_HEAD, dali_lights_encode(&list, blob, sizeof(blob)));
    TEST_ASSERT_EQUAL(DALI_OK, dali_lights_decode(blob, DALI_LIGHTS_BLOB_HEAD, &back, &left));
    TEST_ASSERT_EQUAL_UINT8(0u, back.count);
    TEST_ASSERT_EQUAL_UINT8(0u, left);

    for (unsigned i = 0u; i < DALI_LIGHTS_MAX; i++) {
        char to[5], name[16];
        snprintf(to, sizeof(to), "a%u", i);
        snprintf(name, sizeof(name), "Light %u", i);
        add(&list, to, name);
    }
    TEST_ASSERT_TRUE(option(&list.def[3], "groups=1,9") && option(&list.def[3], "min=7"));
    uint32_t len = dali_lights_encode(&list, blob, sizeof(blob));
    TEST_ASSERT_EQUAL_UINT32(sizeof(blob), len);
    TEST_ASSERT_EQUAL_UINT32(0u, dali_lights_encode(&list, blob, len - 1u));
    TEST_ASSERT_EQUAL_MEMORY("DLT\x01\x20Light 0", blob, 12u);
    TEST_ASSERT_EQUAL(DALI_OK, dali_lights_decode(blob, len, &back, &left));
    TEST_ASSERT_EQUAL_UINT8(list.count, back.count);
    TEST_ASSERT_EQUAL_MEMORY(list.def, back.def, sizeof(s_store));
    TEST_ASSERT_EQUAL_HEX32(dali_lights_sum(&list), dali_lights_sum(&back));
    TEST_ASSERT_EQUAL_UINT8(0u, left);

    /* A build with fewer spares takes the first ones and says how many it left. */
    back.max = 5u;
    TEST_ASSERT_EQUAL(DALI_OK, dali_lights_decode(blob, len, &back, &left));
    TEST_ASSERT_EQUAL_UINT8(5u, back.count);
    TEST_ASSERT_EQUAL_UINT8(27u, left);
    TEST_ASSERT_EQUAL_STRING("Light 4", back.def[4].name);

    /* The layout is what flash holds, so it is fixed here. */
    static const uint8_t options[8] = { 0u, 3u, 0xFFu, 7u, 0u, 0xFFu, 0x02u, 0x02u };
    TEST_ASSERT_EQUAL_HEX8_ARRAY(options, &blob[DALI_LIGHTS_BLOB_HEAD + 3u * 40u + 32u], 8u);
}

static void test_blob_refuses_what_is_not_whole(void)
{
    uint8_t blob[DALI_LIGHTS_BLOB_HEAD + 3u * 40u];
    DaliLightDef out_def[4], before[4];
    DaliLightList out = { .def = out_def, .count = 2u, .max = 4u };
    DaliLightList list = list_of(4u);
    add(&list, "g1", "Kitchen");
    add(&list, "a5", "Hall");
    memset(blob, 0, sizeof(blob));
    uint32_t len = dali_lights_encode(&list, blob, sizeof(blob));
    memset(out_def, 0x5A, sizeof(out_def));
    memcpy(before, out_def, sizeof(before));

    for (uint32_t cut = 0u; cut < len; cut++) {
        TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_lights_decode(blob, cut, &out, NULL));
    }
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_lights_decode(blob, len + 1u, &out, NULL));
    enum { A = DALI_LIGHTS_BLOB_HEAD, B = DALI_LIGHTS_BLOB_HEAD + 40 };
    static const struct { uint32_t at; uint8_t value; } k[] = {
        { 0u, 'X' }, { 3u, 2u }, { 4u, 1u }, { 4u, 3u }, { 4u, 33u },
        { A, '/' }, { A, 0u }, { A + 20u, 'x' },     /* a byte after the name's end */
        { A + 32u, 9u }, { A + 33u, 16u }, { A + 37u, 9u }, { A + 38u, 1u },
    };
    for (size_t i = 0u; i < sizeof(k) / sizeof(k[0]); i++) {
        uint8_t keep = blob[k[i].at];
        blob[k[i].at] = k[i].value;
        TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_lights_decode(blob, len, &out, NULL));
        blob[k[i].at] = keep;
    }
    /* Two that could not both exist. */
    uint8_t second[40];
    memcpy(second, &blob[B], 40u);
    memcpy(&blob[B], &blob[A], 32u);
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_lights_decode(blob, len, &out, NULL));
    memcpy(&blob[B], second, 40u);
    memcpy(&blob[B + 32], &blob[A + 32], 8u);
    TEST_ASSERT_EQUAL(DALI_ERR_INVALID, dali_lights_decode(blob, len, &out, NULL));
    memcpy(&blob[B], second, 40u);

    TEST_ASSERT_EQUAL_MEMORY(before, out_def, sizeof(before));
    TEST_ASSERT_EQUAL_UINT8(2u, out.count);
    TEST_ASSERT_EQUAL(DALI_OK, dali_lights_decode(blob, len, &out, NULL));
}

/* ── Printing ────────────────────────────────────────────────────────────── */

static bool yaml_at(void *ctx, uint8_t index, DaliLightYaml *out)
{
    static const DaliLightYaml k[] = {
        { "Old \"one\"\\", { .type = DALI_ADDR_SHORT, .address = 9u } },
        { "K\xC3\xB6\xC3\xB6k", { .type = DALI_ADDR_BROADCAST, .address = 0u } },
    };
    if (index >= *(uint8_t *)ctx) return false;
    *out = k[index];
    return true;
}

static const char *taken_by_name(void *ctx, const DaliLightDef *def)
{
    (void)ctx;
    return strcmp(def->name, "Kitchen") == 0 ? "the YAML has it" : NULL;
}

static void test_list_text(void)
{
    DaliLightList list = list_of(8u);
    DaliLightsState state = { false, false };
    uint8_t yaml = 0u;
    DaliCliOut out = capture_begin();
    dali_lights_print(&out, &list, &state, yaml_at, NULL, &yaml);
    TEST_ASSERT_EQUAL_STRING("lights: 0 of 8 spares in use\r\n", s_capture);

    add(&list, "g1", "Kitchen");
    add(&list, "a63", "Hall lamp");
    TEST_ASSERT_TRUE(option(&list.def[1], "min=5"));
    state.needs_restart = true;
    yaml = 1u;
    out = capture_begin();
    dali_lights_print(&out, &list, &state, yaml_at, taken_by_name, &yaml);
    TEST_ASSERT_EQUAL_STRING("lights: 2 of 8 spares in use, saved; a restart puts them to use\r\n"
                             "   1  g1   Kitchen\r\n"
                             "      not announced: the YAML has it\r\n"
                             "   2  a63  Hall lamp   min=5\r\n"
                             "yaml  a9   Old \"one\"\\\r\n", s_capture);
    state.unsaved = true;
    out = capture_begin();
    dali_lights_print(&out, &list, &state, NULL, NULL, NULL);
    TEST_ASSERT_NOT_NULL(strstr(s_capture, "in use, changed and not saved\r\n"));
}

static void test_list_json(void)
{
    DaliLightList list = list_of(8u);
    DaliLightsState state = { true, false };
    DaliCliOut out = capture_begin();
    dali_lights_print_json(&out, &list, &state, NULL, NULL, NULL);
    TEST_ASSERT_EQUAL_STRING("{\r\n  \"schema_version\": 1, \"max\": 8, \"unsaved\": true, "
                             "\"needs_restart\": false,\r\n  \"lights\": [],\r\n  \"yaml\": []\r\n}\r\n",
                             s_capture);
    add(&list, "a3", "Desk");
    TEST_ASSERT_TRUE(option(&list.def[0], "min=5") && option(&list.def[0], "max=99") &&
                     option(&list.def[0], "curve=linear") && option(&list.def[0], "query=a4") &&
                     option(&list.def[0], "groups=0,15"));
    add(&list, "b", "All");
    uint8_t yaml = 2u;
    out = capture_begin();
    dali_lights_print_json(&out, &list, &state, yaml_at, taken_by_name, &yaml);
    TEST_ASSERT_NULL(strstr(s_capture, "not_announced"));
    memcpy(list.def[1].name, "Kitchen", 8u);
    out = capture_begin();
    dali_lights_print_json(&out, &list, &state, NULL, taken_by_name, NULL);
    TEST_ASSERT_NOT_NULL(strstr(s_capture, "\"to\": \"b\", \"not_announced\": \"the YAML has it\"}"));
    memcpy(list.def[1].name, "All\0\0\0\0", 8u);
    out = capture_begin();
    dali_lights_print_json(&out, &list, &state, yaml_at, taken_by_name, &yaml);
    TEST_ASSERT_NOT_NULL(strstr(s_capture,
        "    {\"position\": 1, \"name\": \"Desk\", \"to\": \"a3\", \"min\": 5, \"max\": 99, "
        "\"curve\": \"linear\", \"query\": \"a4\", \"groups\": [0, 15]},\r\n"
        "    {\"position\": 2, \"name\": \"All\", \"to\": \"b\"}\r\n  ],\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(s_capture,
        "\"yaml\": [\r\n    {\"to\": \"a9\", \"name\": \"Old \\\"one\\\"\\\\\"},\r\n"
        "    {\"to\": \"b\", \"name\": \"K\\u00C3\\u00B6\\u00C3\\u00B6k\"}\r\n  ]\r\n}\r\n"));
    for (const char *p = s_capture; *p != '\0'; p++) TEST_ASSERT_TRUE((unsigned char)*p < 0x7Fu);
}

void setUp(void) {}
void tearDown(void) {}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_names);
    RUN_TEST(test_name_from_the_words_of_a_line);
    RUN_TEST(test_names_that_clash);
    RUN_TEST(test_options);
    RUN_TEST(test_options_refused);
    RUN_TEST(test_a_whole_light_is_checked);
    RUN_TEST(test_a_list_refuses_doubles);
    RUN_TEST(test_put_and_remove);
    RUN_TEST(test_the_sum_follows_every_change);
    RUN_TEST(test_blob_round_trip);
    RUN_TEST(test_blob_refuses_what_is_not_whole);
    RUN_TEST(test_list_text);
    RUN_TEST(test_list_json);
    return UNITY_END();
}
