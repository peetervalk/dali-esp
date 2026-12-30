/*
 * test_cli.c — native CLI parsing, dispatch, table, and formatting vectors
 *
 * These cover the half of the diagnostic CLI that decides what a typed line
 * means: tokenizing, the verb table, argument validation, the named command
 * tables, and how a reply is rendered. Execution — scheduler slots, transports,
 * and the long-running workflows — stays in dali_diag.c and is not reachable
 * from the host.
 *
 * The table assertions are the point of several of these: a name that resolves
 * to the wrong DaliCommandId, or a ranged opcode without a parameter, produces
 * a CLI verb that transmits a different command than the one the operator
 * asked for, and nothing else in the build would notice.
 */

#include "unity.h"
#include "dali_cli.h"
#include "dali_rules.h"
#include "dali_commissioning.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* ---------------------------------------------------------------------------
 * Capture helper
 * --------------------------------------------------------------------------*/

/* Large enough for the whole verb table's help. This is the harness's limit,
 * not the CLI's -- print_help() streams through the sink a row at a time -- so
 * it grows with the table rather than the table shrinking to fit it. */
static char              s_capture[8192];
static DaliCliBufferSink s_sink;

static DaliCliOut capture_begin(void)
{
    dali_cli_buffer_sink_init(&s_sink, s_capture, sizeof(s_capture));
    return dali_cli_buffer_out(&s_sink);
}

/* ---------------------------------------------------------------------------
 * Tokenizing
 * --------------------------------------------------------------------------*/

static void test_tokenize_splits_on_spaces(void)
{
    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK, dali_cli_tokenize("level a3 128", &t));
    TEST_ASSERT_EQUAL_UINT8(3u, t.count);
    TEST_ASSERT_EQUAL_STRING("level", t.tok[0]);
    TEST_ASSERT_EQUAL_STRING("a3", t.tok[1]);
    TEST_ASSERT_EQUAL_STRING("128", t.tok[2]);
}

static void test_tokenize_collapses_runs_and_tabs(void)
{
    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK,
                      dali_cli_tokenize("  level \t\t a3   128  ", &t));
    TEST_ASSERT_EQUAL_UINT8(3u, t.count);
    TEST_ASSERT_EQUAL_STRING("128", t.tok[2]);
}

static void test_tokenize_strips_line_endings(void)
{
    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK, dali_cli_tokenize("stats\r\n", &t));
    TEST_ASSERT_EQUAL_UINT8(1u, t.count);
    TEST_ASSERT_EQUAL_STRING("stats", t.tok[0]);
}

static void test_tokenize_empty_and_blank_lines(void)
{
    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_EMPTY, dali_cli_tokenize("", &t));
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_EMPTY, dali_cli_tokenize("   \t \r\n", &t));
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_EMPTY, dali_cli_tokenize(NULL, &t));
}

static void test_tokenize_rejects_too_many_tokens(void)
{
    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_TOO_MANY,
                      dali_cli_tokenize("a b c d e f g h i", &t));
}

/* An over-long token must not be silently truncated: "set-fade-time-dtr0xxx"
 * clipped to a valid prefix would run a command nobody typed. */
static void test_tokenize_rejects_over_long_token(void)
{
    char line[DALI_CLI_MAX_TOKEN_LEN + 8u];
    memset(line, 'a', sizeof(line) - 1u);
    line[sizeof(line) - 1u] = '\0';

    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_TOO_LONG, dali_cli_tokenize(line, &t));
}

static void test_tokenize_accepts_longest_valid_token(void)
{
    char line[DALI_CLI_MAX_TOKEN_LEN];
    memset(line, 'a', sizeof(line) - 1u);
    line[sizeof(line) - 1u] = '\0';

    DaliCliTokens t;
    TEST_ASSERT_EQUAL(DALI_CLI_TOKENIZE_OK, dali_cli_tokenize(line, &t));
    TEST_ASSERT_EQUAL_UINT8(1u, t.count);
    TEST_ASSERT_EQUAL_size_t(DALI_CLI_MAX_TOKEN_LEN - 1u, strlen(t.tok[0]));
}

/* ---------------------------------------------------------------------------
 * Verb table and enum parity
 * --------------------------------------------------------------------------*/

static void test_command_table_covers_every_id(void)
{
    TEST_ASSERT_EQUAL_UINT8((uint8_t)DALI_CLI_CMD_COUNT, dali_cli_command_count());

    for (uint8_t i = 0u; i < (uint8_t)DALI_CLI_CMD_COUNT; i++) {
        const DaliCliCommandSpec *spec =
            dali_cli_command_for_id((DaliCliCommandId)i);
        TEST_ASSERT_NOT_NULL_MESSAGE(spec, "DaliCliCommandId has no table entry");
        TEST_ASSERT_EQUAL((DaliCliCommandId)i, spec->id);
    }
}

static void test_command_table_entries_are_well_formed(void)
{
    for (uint8_t i = 0u; i < dali_cli_command_count(); i++) {
        const DaliCliCommandSpec *spec = dali_cli_command_at(i);
        TEST_ASSERT_NOT_NULL(spec);
        TEST_ASSERT_NOT_NULL(spec->name);
        TEST_ASSERT_NOT_NULL(spec->args);
        TEST_ASSERT_NOT_NULL(spec->summary);
        TEST_ASSERT_TRUE(spec->name[0] != '\0');
        TEST_ASSERT_TRUE(spec->summary[0] != '\0');
        TEST_ASSERT_TRUE(spec->min_args <= spec->max_args);
        /* Every argument has to fit alongside the verb in one tokenized line. */
        TEST_ASSERT_TRUE(spec->max_args < DALI_CLI_MAX_TOKENS);
        /* A verb that takes arguments has to document them. */
        if (spec->max_args > 0u) {
            TEST_ASSERT_TRUE(spec->args[0] != '\0');
        }
    }
}

static void test_command_names_are_unique_and_findable(void)
{
    for (uint8_t i = 0u; i < dali_cli_command_count(); i++) {
        const DaliCliCommandSpec *spec = dali_cli_command_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_command_find(spec->name));

        for (uint8_t j = (uint8_t)(i + 1u); j < dali_cli_command_count(); j++) {
            TEST_ASSERT_TRUE_MESSAGE(
                strcmp(spec->name, dali_cli_command_at(j)->name) != 0,
                "duplicate CLI verb name");
        }
    }
    TEST_ASSERT_NULL(dali_cli_command_find("no-such-verb"));
    TEST_ASSERT_NULL(dali_cli_command_find(NULL));
}

/*
 * A verb that dispatches on a fixed keyword declares those keywords in the
 * table, and the handler tests membership against that field. Both halves are
 * therefore one string. This test exists because the first version of the table
 * advertised "bus on|off" while the handler only accepted "bus check": help told
 * the operator to type a command that could not work, and nothing caught it.
 */
static void test_subcommands_appear_in_usage(void)
{
    for (uint8_t i = 0u; i < dali_cli_command_count(); i++) {
        const DaliCliCommandSpec *spec = dali_cli_command_at(i);
        if (spec->subcommands == NULL) {
            continue;
        }

        TEST_ASSERT_TRUE_MESSAGE(spec->max_args > 0u,
                                 "a verb with subcommands must take an argument");

        /* Every declared keyword must be visible in the usage line. */
        const char *pos = spec->subcommands;
        while (*pos != '\0') {
            while (*pos == ' ') { pos++; }
            const char *start = pos;
            while (*pos != '\0' && *pos != ' ') { pos++; }
            size_t len = (size_t)(pos - start);
            if (len == 0u) { break; }

            char word[DALI_CLI_MAX_TOKEN_LEN];
            TEST_ASSERT_TRUE(len < sizeof(word));
            memcpy(word, start, len);
            word[len] = '\0';

            TEST_ASSERT_TRUE_MESSAGE(dali_cli_has_subcommand(spec, word),
                                     "declared subcommand not recognized");
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(spec->args, word),
                                         "subcommand missing from usage line");
        }
    }
}

static void test_has_subcommand_rejects_non_members(void)
{
    const DaliCliCommandSpec *bus = dali_cli_command_for_id(DALI_CLI_CMD_BUS);
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(bus, "check"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(bus, "on"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(bus, "chec"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(bus, "checks"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(bus, ""));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(bus, NULL));

    const DaliCliCommandSpec *capture = dali_cli_command_for_id(DALI_CLI_CMD_CAPTURE);
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(capture, "start"));
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(capture, "export"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(capture, "stopp"));

    /* quiescent takes its on/off keyword first, then a target that may be a
     * short address or the literal `all`, so only on/off are keywords. */
    const DaliCliCommandSpec *quiescent =
        dali_cli_command_for_id(DALI_CLI_CMD_QUIESCENT);
    TEST_ASSERT_NOT_NULL(quiescent);
    TEST_ASSERT_EQUAL_STRING("quiescent", quiescent->name);
    TEST_ASSERT_EQUAL_UINT8(2u, quiescent->min_args);
    TEST_ASSERT_EQUAL_UINT8(2u, quiescent->max_args);
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(quiescent, "on"));
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(quiescent, "off"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(quiescent, "all"));

    /* A verb whose first argument is a value declares no keywords at all. */
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(
        dali_cli_command_for_id(DALI_CLI_CMD_LEVEL), "a3"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(NULL, "check"));
}

/* Help is generated from the table, so this asserts the generator rather than a
 * hand-written list: a verb missing here means help skipped a real command. */
static void test_help_lists_every_verb(void)
{
    DaliCliOut out = capture_begin();
    dali_cli_print_help(&out);
    TEST_ASSERT_FALSE_MESSAGE(s_sink.truncated, "help output overflowed capture");

    for (uint8_t i = 0u; i < dali_cli_command_count(); i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(s_capture, dali_cli_command_at(i)->name),
                                     "verb missing from help");
    }
}

static void test_usage_line_matches_table(void)
{
    DaliCliOut out = capture_begin();
    dali_cli_print_usage(&out, dali_cli_command_for_id(DALI_CLI_CMD_SCENE));
    TEST_ASSERT_EQUAL_STRING("usage: scene <addr|aN|gN|b> <0-15>\r\n", s_capture);

    out = capture_begin();
    dali_cli_print_usage(&out, dali_cli_command_for_id(DALI_CLI_CMD_STATS));
    TEST_ASSERT_EQUAL_STRING("usage: stats\r\n", s_capture);
}

/* ---------------------------------------------------------------------------
 * schema
 * --------------------------------------------------------------------------*/

/*
 * A sink that keeps every byte and counts the writes. `schema` is about 15.5 kB,
 * more than the shared capture holds, and how it is split into writes is half
 * of what these tests are about: a write per character once made each
 * interactive TCP session open with 6,660 sends.
 */
typedef struct {
    char     text[32768];
    size_t   len;
    unsigned writes;
    size_t   longest;
    size_t   shortest_before_last;
    size_t   last;
    bool     overflowed;
} SchemaCapture;

static SchemaCapture s_schema;

static void schema_capture_write(void *ctx, const char *text)
{
    SchemaCapture *cap = (SchemaCapture *)ctx;
    size_t len = strlen(text);

    if (cap->writes > 0u && cap->last < cap->shortest_before_last) {
        cap->shortest_before_last = cap->last;
    }
    cap->writes++;
    cap->last = len;
    if (len > cap->longest) {
        cap->longest = len;
    }
    if (cap->len + len >= sizeof(cap->text)) {
        cap->overflowed = true;
        return;
    }
    memcpy(cap->text + cap->len, text, len);
    cap->len += len;
    cap->text[cap->len] = '\0';
}

static void schema_capture(bool allow_commission, bool allow_reset)
{
    memset(&s_schema, 0, sizeof(s_schema));
    s_schema.shortest_before_last = SIZE_MAX;
    DaliCliOut out = { .write = schema_capture_write, .ctx = &s_schema };
    dali_cli_print_schema(&out, allow_commission, allow_reset);
    TEST_ASSERT_FALSE_MESSAGE(s_schema.overflowed, "schema overflowed the capture");
}

static unsigned count_occurrences(const char *haystack, const char *needle)
{
    unsigned count = 0u;
    size_t   step  = strlen(needle);
    for (const char *p = strstr(haystack, needle); p != NULL; p = strstr(p + step, needle)) {
        count++;
    }
    return count;
}

/* Every write but the last is a full chunk. That pins the property that matters
 * on a socket, a bounded number of sends, without pinning the byte count of
 * tables that grow. */
static void test_schema_writes_full_chunks(void)
{
    const size_t chunk = DALI_CLI_FORMAT_MAX - 1u;
    schema_capture(true, true);

    TEST_ASSERT_GREATER_THAN_UINT(1u, s_schema.writes);
    TEST_ASSERT_EQUAL_size_t(chunk, s_schema.longest);
    TEST_ASSERT_EQUAL_size_t(chunk, s_schema.shortest_before_last);
    TEST_ASSERT_TRUE(s_schema.last >= 1u && s_schema.last <= chunk);
    TEST_ASSERT_EQUAL_UINT((unsigned)((s_schema.len + chunk - 1u) / chunk), s_schema.writes);
}

/*
 * Structure, checked without a JSON library: brackets balance outside strings,
 * every escape is one the escaper writes, and no control character sits inside
 * a string. A chunk boundary that split or doubled a byte, or an unescaped
 * quote in a table, fails here.
 */
static void test_schema_is_well_formed(void)
{
    schema_capture(false, true);
    const char *json = s_schema.text;

    TEST_ASSERT_EQUAL_INT(0, strncmp(json, "{\n  \"verbs\": [", 14));
    TEST_ASSERT_EQUAL_STRING("}\r\n", json + s_schema.len - 3u);

    int  depth     = 0;
    bool in_string = false;
    for (size_t i = 0u; i < s_schema.len; i++) {
        char c = json[i];
        if (in_string) {
            TEST_ASSERT_TRUE_MESSAGE((unsigned char)c >= 0x20u, "control character in a string");
            if (c == '\\') {
                i++;
                TEST_ASSERT_TRUE_MESSAGE(json[i] == '"' || json[i] == '\\', "unexpected escape");
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            depth--;
            TEST_ASSERT_TRUE_MESSAGE(depth >= 0, "closing bracket without an opener");
        }
    }
    TEST_ASSERT_FALSE_MESSAGE(in_string, "unterminated string");
    TEST_ASSERT_EQUAL_INT(0, depth);
}

static void test_schema_lists_every_table(void)
{
    schema_capture(true, true);
    const char *json = s_schema.text;

    unsigned objects = (unsigned)dali_cli_command_count() + dali_cli_query_count() +
                       dali_cli_special_count() + dali_cli_config_count();
    TEST_ASSERT_EQUAL_UINT(objects, count_occurrences(json, "{\"name\": \""));

    char     needle[256];
    unsigned with_subcommands = 0u;
    for (uint8_t i = 0u; i < dali_cli_command_count(); i++) {
        const DaliCliCommandSpec *spec = dali_cli_command_at(i);
        snprintf(needle, sizeof(needle), "{\"name\": \"%s\", \"args\": ", spec->name);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, needle), "verb missing from schema");
        if (spec->subcommands != NULL) {
            with_subcommands++;
            snprintf(needle, sizeof(needle), "\"max_args\": %u, \"subcommands\": \"%s\"}",
                     (unsigned)spec->max_args, spec->subcommands);
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, needle), "subcommands missing");
        }
    }
    TEST_ASSERT_GREATER_THAN_UINT(0u, with_subcommands);
    TEST_ASSERT_EQUAL_UINT(with_subcommands, count_occurrences(json, "\"subcommands\": \""));
    const char *lists[] = { "\"query\": [", "\"special\": [", "\"config\": [",
                            "\"dt6\": [", "\"dt8\": [", "\"iquery\": [",
                            "\"iconfig\": [" };
    for (size_t i = 0u; i < sizeof(lists) / sizeof(lists[0]); i++) {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1u, count_occurrences(json, lists[i]), lists[i]);
    }
    /* The separators the bracket check cannot see. */
    snprintf(needle, sizeof(needle), "\"dt6\": [\"%s\", \"%s\"",
             dali_cli_dt6_at(0u)->name, dali_cli_dt6_at(1u)->name);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, needle), "dt6 list malformed");
    snprintf(needle, sizeof(needle), "\"iconfig\": [\"%s\", \"%s\"",
             dali_cli_iconfig_at(0u)->name, dali_cli_iconfig_at(1u)->name);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, needle), "iconfig list malformed");
    snprintf(needle, sizeof(needle), "\"query\": [\n    {\"name\": \"%s\", \"needs_param\": ",
             dali_cli_query_at(0u)->name);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, needle), "query table malformed");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, "},\n    {\"name\": \""), "entries not comma-separated");
}

static void test_schema_names_every_rule_action(void)
{
    schema_capture(true, true);
    const char *list = strstr(s_schema.text, "\"rule_actions\": [");
    TEST_ASSERT_NOT_NULL(list);
    const char *end = strchr(list, ']');
    TEST_ASSERT_NOT_NULL(end);
    for (uint8_t i = 0u; i < dali_rule_action_count(); i++) {
        char needle[24];
        snprintf(needle, sizeof(needle), "\"%s\"",
                 dali_rule_action_name((DaliDispatchAction)i));
        const char *at = strstr(list, needle);
        TEST_ASSERT_TRUE_MESSAGE(at != NULL && at < end, needle);
    }
}

static void test_schema_reports_policy(void)
{
    schema_capture(false, true);
    TEST_ASSERT_NOT_NULL(strstr(s_schema.text,
                                "\"policy\": {\"commission\": false, \"reset\": true}\n}\r\n"));

    schema_capture(true, false);
    TEST_ASSERT_NOT_NULL(strstr(s_schema.text,
                                "\"policy\": {\"commission\": true, \"reset\": false}\n}\r\n"));
}

/*
 * Each `special` entry says whether the commissioning policy covers it, and the
 * flags are exactly dali_cli_special_is_commissioning()'s. That is what lets a
 * client grey out the nine names a session refuses and nothing else. The other
 * two gear tables carry no flag.
 */
static void test_schema_marks_commissioning_specials(void)
{
    schema_capture(false, true);
    const char *json = s_schema.text;

    char     needle[256];
    unsigned marked = 0u;
    for (uint8_t i = 0u; i < dali_cli_special_count(); i++) {
        const DaliCliGearCommand *cmd = dali_cli_special_at(i);
        bool commissioning = dali_cli_special_is_commissioning(cmd->id);
        if (commissioning) {
            marked++;
        }
        snprintf(needle, sizeof(needle),
                 "{\"name\": \"%s\", \"needs_param\": %s, \"max_param\": %u, "
                 "\"commissioning\": %s}",
                 cmd->name, cmd->needs_param ? "true" : "false",
                 (unsigned)cmd->max_param, commissioning ? "true" : "false");
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, needle), cmd->name);
    }
    TEST_ASSERT_EQUAL_UINT(9u, marked);
    TEST_ASSERT_EQUAL_UINT(marked, count_occurrences(json, "\"commissioning\": true"));
    TEST_ASSERT_EQUAL_UINT(dali_cli_special_count(),
                           count_occurrences(json, "\"commissioning\": "));
}

/* ---------------------------------------------------------------------------
 * JSON address lists (`export inventory`)
 * --------------------------------------------------------------------------*/

static const char *address_list(const char *key, uint64_t mask)
{
    memset(&s_schema, 0, sizeof(s_schema));
    s_schema.shortest_before_last = SIZE_MAX;
    DaliCliOut out = { .write = schema_capture_write, .ctx = &s_schema };
    dali_cli_print_json_address_list(&out, key, mask);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1u, s_schema.writes, "an address list is one write");
    return s_schema.text;
}

static void test_address_list_empty(void)
{
    TEST_ASSERT_EQUAL_STRING("\"contested_gear\": []", address_list("contested_gear", 0u));
}

/* Ascending, both ends of the range, and the bit that a 32-bit shift would
 * lose. */
static void test_address_list_ascending(void)
{
    uint64_t mask = ((uint64_t)1u << 63) | ((uint64_t)1u << 32) |
                    ((uint64_t)1u << 5) | (uint64_t)1u;
    TEST_ASSERT_EQUAL_STRING("\"k\": [0, 5, 32, 63]", address_list("k", mask));
}

/* Every address with the longest key the header allows still fits, so the
 * list is never clipped into something that does not parse. */
static void test_address_list_full_with_longest_key(void)
{
    const char *key = "abcdefghijklmnopqrstuvwxyz012345";  /* 32 characters */
    const char *json = address_list(key, UINT64_MAX);

    char expected_start[64];
    snprintf(expected_start, sizeof(expected_start), "\"%s\": [0, 1, 2, ", key);
    TEST_ASSERT_EQUAL_INT(0, strncmp(json, expected_start, strlen(expected_start)));
    size_t len = strlen(json);
    TEST_ASSERT_EQUAL_STRING(", 62, 63]", json + len - 9u);
    TEST_ASSERT_EQUAL_UINT(63u, count_occurrences(json, ", "));
    TEST_ASSERT_LESS_THAN_size_t(DALI_CLI_ADDRESS_LIST_MAX, len + 1u);
}

/* ---------------------------------------------------------------------------
 * Resolve: verb lookup plus argument count
 * --------------------------------------------------------------------------*/

static void test_resolve_accepts_exact_arity(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK, dali_cli_resolve("level a3 128", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_CMD_LEVEL, spec->id);
    TEST_ASSERT_EQUAL_UINT8(3u, t.count);
}

static void test_resolve_reports_empty_line(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_EMPTY, dali_cli_resolve("  \r\n", &t, &spec));
    TEST_ASSERT_NULL(spec);
}

static void test_resolve_reports_unknown_verb(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_UNKNOWN, dali_cli_resolve("levl a3 1", &t, &spec));
    TEST_ASSERT_NULL(spec);
}

/*
 * The reason this layer exists: a handler that only checks it has enough
 * tokens accepts "level a1 100 junk" and acts on it. Extra tokens mean the
 * operator typed something other than what will be transmitted.
 */
static void test_resolve_rejects_trailing_tokens(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY,
                      dali_cli_resolve("level a1 100 junk", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_CMD_LEVEL, spec->id);

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY, dali_cli_resolve("stats now", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY, dali_cli_resolve("off a1 a2", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY,
                      dali_cli_resolve("raw2 FE00 len=16 wait", &t, &spec));
}

static void test_resolve_rejects_missing_arguments(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY, dali_cli_resolve("level a3", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY, dali_cli_resolve("off", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY, dali_cli_resolve("devmem read 3 0", &t, &spec));
}

static void test_resolve_accepts_optional_arguments(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK, dali_cli_resolve("queue", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK, dali_cli_resolve("queue reset", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK, dali_cli_resolve("raw FE00 len=16", &t, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK,
                      dali_cli_resolve("raw FE00 len=16 wait", &t, &spec));
}

static void test_resolve_reports_malformed_line(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_MALFORMED,
                      dali_cli_resolve("a b c d e f g h i", &t, &spec));
}

static void test_report_resolve_messages(void)
{
    DaliCliTokens t;
    const DaliCliCommandSpec *spec = NULL;

    DaliCliResolveResult r = dali_cli_resolve("levl a3", &t, &spec);
    DaliCliOut out = capture_begin();
    dali_cli_report_resolve(&out, r, &t, spec);
    TEST_ASSERT_EQUAL_STRING("unknown command: levl\r\n"
                             "type 'help' for commands\r\n", s_capture);

    r = dali_cli_resolve("scene a3", &t, &spec);
    out = capture_begin();
    dali_cli_report_resolve(&out, r, &t, spec);
    TEST_ASSERT_EQUAL_STRING("usage: scene <addr|aN|gN|b> <0-15>\r\n", s_capture);

    r = dali_cli_resolve("", &t, &spec);
    out = capture_begin();
    dali_cli_report_resolve(&out, r, &t, spec);
    TEST_ASSERT_EQUAL_STRING("", s_capture);
}

/* ---------------------------------------------------------------------------
 * Argument validation
 * --------------------------------------------------------------------------*/

static void test_parse_u32_decimal_and_hex(void)
{
    uint32_t v = 0u;
    TEST_ASSERT_TRUE(dali_cli_parse_u32("0", 255u, &v));
    TEST_ASSERT_EQUAL_UINT32(0u, v);
    TEST_ASSERT_TRUE(dali_cli_parse_u32("254", 255u, &v));
    TEST_ASSERT_EQUAL_UINT32(254u, v);
    TEST_ASSERT_TRUE(dali_cli_parse_u32("0xFE", 255u, &v));
    TEST_ASSERT_EQUAL_UINT32(254u, v);
    TEST_ASSERT_TRUE(dali_cli_parse_u32("0Xfe", 255u, &v));
    TEST_ASSERT_EQUAL_UINT32(254u, v);
}

/* A leading zero is decimal here. Reading "010" as octal would silently make a
 * DTR value or a memory offset eight instead of ten. */
static void test_parse_u32_leading_zero_is_decimal(void)
{
    uint32_t v = 0u;
    TEST_ASSERT_TRUE(dali_cli_parse_u32("010", 255u, &v));
    TEST_ASSERT_EQUAL_UINT32(10u, v);
}

static void test_parse_u32_rejects_junk_and_overflow(void)
{
    uint32_t v = 0u;
    TEST_ASSERT_FALSE(dali_cli_parse_u32("", 255u, &v));
    TEST_ASSERT_FALSE(dali_cli_parse_u32("0x", 255u, &v));
    TEST_ASSERT_FALSE(dali_cli_parse_u32("12x", 255u, &v));
    TEST_ASSERT_FALSE(dali_cli_parse_u32("-1", 255u, &v));
    TEST_ASSERT_FALSE(dali_cli_parse_u32(" 12", 255u, &v));
    TEST_ASSERT_FALSE(dali_cli_parse_u32("256", 255u, &v));
    TEST_ASSERT_FALSE(dali_cli_parse_u32("FE", 255u, &v));   /* hex needs 0x */
    TEST_ASSERT_FALSE(dali_cli_parse_u32("99999999999", UINT32_MAX, &v));
    TEST_ASSERT_FALSE(dali_cli_parse_u32(NULL, 255u, &v));
}

static void test_parse_u8_bounds(void)
{
    uint8_t v = 0u;
    TEST_ASSERT_TRUE(dali_cli_parse_u8("15", DALI_MAX_SCENE, &v));
    TEST_ASSERT_EQUAL_UINT8(15u, v);
    TEST_ASSERT_FALSE(dali_cli_parse_u8("16", DALI_MAX_SCENE, &v));
    TEST_ASSERT_TRUE(dali_cli_parse_u8("255", 255u, &v));
    TEST_ASSERT_EQUAL_UINT8(255u, v);
}

static void test_parse_hex_bytes_appends_across_calls(void)
{
    uint8_t  buf[8] = {0};
    uint32_t len    = 0u;

    TEST_ASSERT_TRUE(dali_cli_parse_hex_bytes("DA11", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(2u, len);
    TEST_ASSERT_TRUE(dali_cli_parse_hex_bytes("0002", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(4u, len);

    const uint8_t expect[4] = { 0xDAu, 0x11u, 0x00u, 0x02u };
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, buf, 4);
}

static void test_parse_hex_bytes_accepts_either_case(void)
{
    uint8_t  buf[4] = {0};
    uint32_t len    = 0u;

    TEST_ASSERT_TRUE(dali_cli_parse_hex_bytes("aBcDeF01", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(4u, len);

    const uint8_t expect[4] = { 0xABu, 0xCDu, 0xEFu, 0x01u };
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, buf, 4);
}

static void test_parse_hex_bytes_rejects_an_odd_length(void)
{
    uint8_t  buf[8] = {0};
    uint32_t len    = 0u;

    /* Not "drop the last nibble": half a byte means the line lost a character,
     * and every byte after it in the blob would be shifted. */
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("ABC", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(0u, len);
}

static void test_parse_hex_bytes_rejects_junk_without_appending(void)
{
    uint8_t  buf[8] = {0};
    uint32_t len    = 0u;

    TEST_ASSERT_TRUE(dali_cli_parse_hex_bytes("1122", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(2u, len);

    /* The bad character is in the third byte. The first two must not land:
     * a partially applied chunk is a silently corrupted blob. */
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("3344ZZ", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(2u, len);
    TEST_ASSERT_EQUAL_UINT8(0x00u, buf[2]);
    TEST_ASSERT_EQUAL_UINT8(0x00u, buf[3]);

    /* An 0x prefix is junk here too: this is a bare-hex format. */
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("0x11", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(2u, len);
}

static void test_parse_hex_bytes_stops_at_capacity(void)
{
    uint8_t  buf[4] = {0};
    uint32_t len    = 0u;

    TEST_ASSERT_TRUE(dali_cli_parse_hex_bytes("11223344", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(4u, len);
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("55", buf, sizeof(buf), &len));
    TEST_ASSERT_EQUAL_UINT32(4u, len);
}

static void test_parse_hex_bytes_rejects_bad_arguments(void)
{
    uint8_t  buf[4] = {0};
    uint32_t len    = 0u;

    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes(NULL, buf, sizeof(buf), &len));
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("11", NULL, sizeof(buf), &len));
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("11", buf, sizeof(buf), NULL));
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("", buf, sizeof(buf), &len));

    /* A length already past capacity is a caller bug, not a full buffer. */
    len = sizeof(buf) + 1u;
    TEST_ASSERT_FALSE(dali_cli_parse_hex_bytes("11", buf, sizeof(buf), &len));
}

static void test_parse_target_forms(void)
{
    DaliTarget target;

    TEST_ASSERT_TRUE(dali_cli_parse_target("b", &target));
    TEST_ASSERT_EQUAL(DALI_ADDR_BROADCAST, target.type);
    TEST_ASSERT_TRUE(dali_cli_parse_target("broadcast", &target));
    TEST_ASSERT_EQUAL(DALI_ADDR_BROADCAST, target.type);

    TEST_ASSERT_TRUE(dali_cli_parse_target("g7", &target));
    TEST_ASSERT_EQUAL(DALI_ADDR_GROUP, target.type);
    TEST_ASSERT_EQUAL_UINT8(7u, target.address);

    TEST_ASSERT_TRUE(dali_cli_parse_target("a12", &target));
    TEST_ASSERT_EQUAL(DALI_ADDR_SHORT, target.type);
    TEST_ASSERT_EQUAL_UINT8(12u, target.address);

    TEST_ASSERT_TRUE(dali_cli_parse_target("12", &target));
    TEST_ASSERT_EQUAL(DALI_ADDR_SHORT, target.type);
    TEST_ASSERT_EQUAL_UINT8(12u, target.address);
}

static void test_parse_target_rejects_out_of_range(void)
{
    DaliTarget target;
    TEST_ASSERT_FALSE(dali_cli_parse_target("g16", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_target("a64", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_target("64", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_target("g", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_target("a", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_target("s1", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_target("x1", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_target("", &target));
}

static void test_parse_short_addr_and_instance(void)
{
    uint8_t v = 0u;
    TEST_ASSERT_TRUE(dali_cli_parse_short_addr("3", &v));
    TEST_ASSERT_EQUAL_UINT8(3u, v);
    TEST_ASSERT_TRUE(dali_cli_parse_short_addr("a63", &v));
    TEST_ASSERT_EQUAL_UINT8(63u, v);
    TEST_ASSERT_FALSE(dali_cli_parse_short_addr("64", &v));

    TEST_ASSERT_TRUE(dali_cli_parse_instance("31", &v));
    TEST_ASSERT_EQUAL_UINT8(31u, v);
    TEST_ASSERT_FALSE(dali_cli_parse_instance("32", &v));
    /* The single-instance parser stays strict: a sensor poll needs one. */
    TEST_ASSERT_FALSE(dali_cli_parse_instance("g3", &v));
}

/*
 * iquery and iconfig take the whole Part 103 instance byte: a number, an
 * instance group (100GGGGG), an instance type (110TTTTT), or every instance.
 */
static void test_parse_instance_selector(void)
{
    uint8_t v = 0u;
    TEST_ASSERT_TRUE(dali_cli_parse_instance_selector("1", &v));
    TEST_ASSERT_EQUAL_HEX8(0x01u, v);
    TEST_ASSERT_FALSE(dali_cli_instance_selector_is_multi(v));

    TEST_ASSERT_TRUE(dali_cli_parse_instance_selector("g3", &v));
    TEST_ASSERT_EQUAL_HEX8(0x83u, v);
    TEST_ASSERT_TRUE(dali_cli_instance_selector_is_multi(v));
    TEST_ASSERT_TRUE(dali_cli_parse_instance_selector("g31", &v));
    TEST_ASSERT_EQUAL_HEX8(0x9Fu, v);

    TEST_ASSERT_TRUE(dali_cli_parse_instance_selector("t3", &v));
    TEST_ASSERT_EQUAL_HEX8(0xC3u, v);
    TEST_ASSERT_TRUE(dali_cli_instance_selector_is_multi(v));

    TEST_ASSERT_TRUE(dali_cli_parse_instance_selector("all", &v));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, v);
    TEST_ASSERT_TRUE(dali_cli_instance_selector_is_multi(v));

    TEST_ASSERT_FALSE(dali_cli_parse_instance_selector("32", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_instance_selector("g32", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_instance_selector("t32", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_instance_selector("g", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_instance_selector("x3", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_instance_selector("d3", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_instance_selector(NULL, &v));
}

/*
 * 255 is MASK, not a level. Both spellings resolve to the same flagged value so
 * the handler picks the MASK builder rather than a DAPC level of 255, which the
 * frame builder refuses outright.
 */
static void test_parse_level_distinguishes_mask(void)
{
    DaliCliLevel level;

    TEST_ASSERT_TRUE(dali_cli_parse_level("0", &level));
    TEST_ASSERT_FALSE(level.is_mask);
    TEST_ASSERT_EQUAL_UINT8(0u, level.level);

    TEST_ASSERT_TRUE(dali_cli_parse_level("254", &level));
    TEST_ASSERT_FALSE(level.is_mask);
    TEST_ASSERT_EQUAL_UINT8(DALI_DAPC_MAX_LEVEL, level.level);

    TEST_ASSERT_TRUE(dali_cli_parse_level("255", &level));
    TEST_ASSERT_TRUE(level.is_mask);
    TEST_ASSERT_EQUAL_UINT8(DALI_DAPC_MASK_LEVEL, level.level);

    TEST_ASSERT_TRUE(dali_cli_parse_level("mask", &level));
    TEST_ASSERT_TRUE(level.is_mask);
    TEST_ASSERT_EQUAL_UINT8(DALI_DAPC_MASK_LEVEL, level.level);

    TEST_ASSERT_FALSE(dali_cli_parse_level("256", &level));
    TEST_ASSERT_FALSE(dali_cli_parse_level("MASK", &level));
}

static void test_parse_len_token(void)
{
    uint8_t bits = 0u;
    TEST_ASSERT_TRUE(dali_cli_parse_len_token("len=16", &bits));
    TEST_ASSERT_EQUAL_UINT8(16u, bits);
    TEST_ASSERT_TRUE(dali_cli_parse_len_token("len=24", &bits));
    TEST_ASSERT_EQUAL_UINT8(24u, bits);

    TEST_ASSERT_FALSE(dali_cli_parse_len_token("len=0", &bits));
    TEST_ASSERT_FALSE(dali_cli_parse_len_token("len=25", &bits));
    TEST_ASSERT_FALSE(dali_cli_parse_len_token("len=", &bits));
    TEST_ASSERT_FALSE(dali_cli_parse_len_token("16", &bits));
    TEST_ASSERT_FALSE(dali_cli_parse_len_token("length=16", &bits));
}

static void test_parse_raw_frame(void)
{
    DaliFrame frame;

    TEST_ASSERT_TRUE(dali_cli_parse_raw_frame("FE00", "len=16", &frame));
    TEST_ASSERT_EQUAL_HEX32(0xFE00u, frame.data);
    TEST_ASSERT_EQUAL_UINT8(16u, frame.bit_length);

    TEST_ASSERT_TRUE(dali_cli_parse_raw_frame("0xfe00", "len=16", &frame));
    TEST_ASSERT_EQUAL_HEX32(0xFE00u, frame.data);

    TEST_ASSERT_TRUE(dali_cli_parse_raw_frame("A3FF00", "len=24", &frame));
    TEST_ASSERT_EQUAL_HEX32(0xA3FF00u, frame.data);
    TEST_ASSERT_EQUAL_UINT8(24u, frame.bit_length);
}

/* A value wider than the stated frame would be transmitted as a differently
 * framed command, so the width is a bound rather than a hint. */
static void test_parse_raw_frame_rejects_over_wide_value(void)
{
    DaliFrame frame;
    TEST_ASSERT_FALSE(dali_cli_parse_raw_frame("1FE00", "len=16", &frame));
    TEST_ASSERT_FALSE(dali_cli_parse_raw_frame("100", "len=8", &frame));
    TEST_ASSERT_TRUE(dali_cli_parse_raw_frame("FF", "len=8", &frame));
}

static void test_parse_raw_frame_rejects_malformed(void)
{
    DaliFrame frame;
    TEST_ASSERT_FALSE(dali_cli_parse_raw_frame("", "len=16", &frame));
    TEST_ASSERT_FALSE(dali_cli_parse_raw_frame("0x", "len=16", &frame));
    TEST_ASSERT_FALSE(dali_cli_parse_raw_frame("FE0G", "len=16", &frame));
    TEST_ASSERT_FALSE(dali_cli_parse_raw_frame("FE00", "16", &frame));
    TEST_ASSERT_FALSE(dali_cli_parse_raw_frame(NULL, "len=16", &frame));
}

/* ---------------------------------------------------------------------------
 * Named control-gear tables
 * --------------------------------------------------------------------------*/

static void test_query_table_entries_are_addressed_queries(void)
{
    TEST_ASSERT_TRUE(dali_cli_query_count() > 0u);

    for (uint8_t i = 0u; i < dali_cli_query_count(); i++) {
        const DaliCliGearCommand *spec = dali_cli_query_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_query_find(spec->name));

        const DaliCommandInfo *cmd = dali_command_lookup(spec->id);
        TEST_ASSERT_NOT_NULL_MESSAGE(cmd, "query name maps to no command");
        TEST_ASSERT_EQUAL_MESSAGE(DALI_CMD_FRAME_16BIT, cmd->frame_kind,
                                  "query must be an addressed 16-bit command");
        TEST_ASSERT_NOT_EQUAL_MESSAGE(DALI_RESP_NONE, cmd->response_kind,
                                      "query must expect a reply");

        /* A ranged opcode selects its target with the parameter, so a table
         * entry without one would always address element zero. */
        bool ranged = cmd->opcode_first != cmd->opcode_last;
        TEST_ASSERT_EQUAL_MESSAGE(ranged, spec->needs_param,
                                  "ranged query needs a parameter");
        if (ranged) {
            TEST_ASSERT_EQUAL_UINT8((uint8_t)(cmd->opcode_last - cmd->opcode_first),
                                    spec->max_param);
        }
    }
}

static void test_config_table_entries_are_configuration_commands(void)
{
    for (uint8_t i = 0u; i < dali_cli_config_count(); i++) {
        const DaliCliGearCommand *spec = dali_cli_config_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_config_find(spec->name));

        const DaliCommandInfo *cmd = dali_command_lookup(spec->id);
        TEST_ASSERT_NOT_NULL(cmd);
        TEST_ASSERT_EQUAL(DALI_CMD_FRAME_16BIT, cmd->frame_kind);
        TEST_ASSERT_EQUAL_MESSAGE(DALI_RESP_NONE, cmd->response_kind,
                                  "configuration command expects no reply");
        TEST_ASSERT_TRUE_MESSAGE(cmd->send_twice,
                                 "configuration command must be sent twice");

        bool ranged = cmd->opcode_first != cmd->opcode_last;
        TEST_ASSERT_EQUAL_MESSAGE(ranged, spec->needs_param,
                                  "ranged configuration needs a parameter");

        /* The uses_dtr0 column drives the config-dtr0 verb, so it has to agree
         * with the shared stack rather than be maintained separately. */
        TEST_ASSERT_EQUAL_MESSAGE(dali_control_config_uses_dtr0(spec->id),
                                  spec->uses_dtr0,
                                  "uses_dtr0 disagrees with dali_control");
    }
}

static void test_special_table_entries_are_special_frames(void)
{
    for (uint8_t i = 0u; i < dali_cli_special_count(); i++) {
        const DaliCliGearCommand *spec = dali_cli_special_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_special_find(spec->name));

        const DaliCommandInfo *cmd = dali_command_lookup(spec->id);
        TEST_ASSERT_NOT_NULL(cmd);
        TEST_ASSERT_EQUAL_MESSAGE(DALI_CMD_FRAME_SPECIAL, cmd->frame_kind,
                                  "special name maps to a non-special frame");
    }
}

static void test_gear_table_names_are_unique(void)
{
    for (uint8_t i = 0u; i < dali_cli_query_count(); i++) {
        for (uint8_t j = (uint8_t)(i + 1u); j < dali_cli_query_count(); j++) {
            TEST_ASSERT_TRUE(strcmp(dali_cli_query_at(i)->name,
                                    dali_cli_query_at(j)->name) != 0);
        }
    }
    for (uint8_t i = 0u; i < dali_cli_config_count(); i++) {
        for (uint8_t j = (uint8_t)(i + 1u); j < dali_cli_config_count(); j++) {
            TEST_ASSERT_TRUE(strcmp(dali_cli_config_at(i)->name,
                                    dali_cli_config_at(j)->name) != 0);
        }
    }
    for (uint8_t i = 0u; i < dali_cli_special_count(); i++) {
        for (uint8_t j = (uint8_t)(i + 1u); j < dali_cli_special_count(); j++) {
            TEST_ASSERT_TRUE(strcmp(dali_cli_special_at(i)->name,
                                    dali_cli_special_at(j)->name) != 0);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Device-type tables
 * --------------------------------------------------------------------------*/

static void test_dt6_table_is_well_formed(void)
{
    TEST_ASSERT_TRUE(dali_cli_dt6_count() > 0u);

    for (uint8_t i = 0u; i < dali_cli_dt6_count(); i++) {
        const DaliCliDtCommand *spec = dali_cli_dt6_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_dt6_find(spec->name));
        TEST_ASSERT_NOT_NULL_MESSAGE(spec->build, "DT6 entry needs a builder");
        TEST_ASSERT_TRUE(spec->dtr_count <= DALI_DT6_MAX_DTR_BYTES);
        TEST_ASSERT_NOT_EQUAL_MESSAGE(DALI_CLI_DT_COLOUR16, spec->kind,
                                      "the 16-bit colour read is DT8-only");
        if (spec->dtr_count > 0u) {
            TEST_ASSERT_NOT_NULL_MESSAGE(spec->dtr_help,
                                         "a DTR-taking entry must say what they mean");
        }
        if (spec->kind == DALI_CLI_DT_QUERY) {
            TEST_ASSERT_NOT_EQUAL(DALI_RESP_NONE, spec->response_kind);
        } else {
            TEST_ASSERT_EQUAL(DALI_RESP_NONE, spec->response_kind);
        }
        /* Every command must fit in one sequence alongside its enable. */
        TEST_ASSERT_TRUE((uint8_t)(spec->dtr_count + 2u) <= DALI_SEQUENCE_MAX_STEPS);
    }
}

static void test_dt8_table_is_well_formed(void)
{
    TEST_ASSERT_TRUE(dali_cli_dt8_count() > 0u);

    for (uint8_t i = 0u; i < dali_cli_dt8_count(); i++) {
        const DaliCliDtCommand *spec = dali_cli_dt8_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_dt8_find(spec->name));
        TEST_ASSERT_TRUE(spec->dtr_count <= DALI_DT8_MAX_DTR_BYTES);

        if (spec->kind == DALI_CLI_DT_COLOUR16) {
            /* This one is built by the four-step colour sequence, not by a
             * plain frame builder, and it takes a selector name. */
            TEST_ASSERT_NULL(spec->build);
            TEST_ASSERT_EQUAL_UINT8(1u, spec->dtr_count);
            continue;
        }

        TEST_ASSERT_NOT_NULL(spec->build);
        TEST_ASSERT_TRUE((uint8_t)(spec->dtr_count + 2u) <= DALI_SEQUENCE_MAX_STEPS);
        if (spec->kind == DALI_CLI_DT_QUERY) {
            TEST_ASSERT_NOT_EQUAL(DALI_RESP_NONE, spec->response_kind);
        } else {
            TEST_ASSERT_EQUAL(DALI_RESP_NONE, spec->response_kind);
        }
    }
}

static void test_dt6_builders_emit_addressed_frames(void)
{
    const DaliCliDtCommand *spec = dali_cli_dt6_find("select-curve");
    TEST_ASSERT_NOT_NULL(spec);
    TEST_ASSERT_EQUAL(DALI_CLI_DT_CONFIG, spec->kind);
    TEST_ASSERT_EQUAL_UINT8(1u, spec->dtr_count);

    /* Short address 3, command selector set: 0x07; SELECT DIMMING CURVE = 0xE3. */
    DaliFrame frame = spec->build(3u);
    TEST_ASSERT_EQUAL_UINT8(DALI_FORWARD_FRAME_BITS, frame.bit_length);
    TEST_ASSERT_EQUAL_HEX32(0x07E3u, frame.data);
}

static void test_dt8_selector_table(void)
{
    TEST_ASSERT_TRUE(dali_cli_dt8_selector_count() > 0u);

    const DaliCliDt8Selector *tc = dali_cli_dt8_selector_find("tc");
    TEST_ASSERT_NOT_NULL(tc);
    TEST_ASSERT_EQUAL(DALI_DT8_VALUE_COLOUR_TEMP_TC, tc->selector);

    TEST_ASSERT_NOT_NULL(dali_cli_dt8_selector_find("x"));
    TEST_ASSERT_NOT_NULL(dali_cli_dt8_selector_find("red"));
    TEST_ASSERT_NULL(dali_cli_dt8_selector_find("magenta"));

    for (uint8_t i = 0u; i < dali_cli_dt8_selector_count(); i++) {
        const DaliCliDt8Selector *sel = dali_cli_dt8_selector_at(i);
        TEST_ASSERT_EQUAL_PTR(sel, dali_cli_dt8_selector_find(sel->name));
    }
}

/* ---------------------------------------------------------------------------
 * Part 103 tables
 * --------------------------------------------------------------------------*/

static void test_iquery_table_is_well_formed(void)
{
    TEST_ASSERT_TRUE(dali_cli_iquery_count() > 0u);

    for (uint8_t i = 0u; i < dali_cli_iquery_count(); i++) {
        const DaliCliInstanceQuery *spec = dali_cli_iquery_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_iquery_find(spec->name));
        TEST_ASSERT_NOT_NULL(spec->build);
        TEST_ASSERT_NOT_EQUAL_MESSAGE(DALI_RESP_NONE, spec->response_kind,
                                      "a query must expect a reply");

        /* Every instance query is a 24-bit instance frame addressed to a real
         * short address and instance. */
        DaliFrame frame = spec->build(3u, 1u);
        TEST_ASSERT_EQUAL_UINT8(DALI_EXTENDED_FRAME_BITS, frame.bit_length);
        TEST_ASSERT_EQUAL_HEX32(0x07u, (frame.data >> 16u) & 0xFFu);
        TEST_ASSERT_EQUAL_HEX32(0x01u, (frame.data >> 8u) & 0xFFu);

        for (uint8_t j = (uint8_t)(i + 1u); j < dali_cli_iquery_count(); j++) {
            TEST_ASSERT_TRUE(strcmp(spec->name, dali_cli_iquery_at(j)->name) != 0);
        }
    }
}

/* An out-of-range address must not produce a sendable frame. */
static void test_iquery_builders_reject_bad_arguments(void)
{
    const DaliCliInstanceQuery *spec = dali_cli_iquery_find("type");
    TEST_ASSERT_NOT_NULL(spec);
    TEST_ASSERT_EQUAL_UINT8(0u, spec->build(64u, 1u).bit_length);
    TEST_ASSERT_EQUAL_UINT8(0u, spec->build(3u, 32u).bit_length);
}

static void test_iconfig_table_is_well_formed(void)
{
    TEST_ASSERT_TRUE(dali_cli_iconfig_count() > 0u);

    for (uint8_t i = 0u; i < dali_cli_iconfig_count(); i++) {
        const DaliCliInstanceConfig *spec = dali_cli_iconfig_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_iconfig_find(spec->name));
        TEST_ASSERT_NOT_NULL(spec->build);
        TEST_ASSERT_TRUE(spec->dtr_count <= DALI_INPUT_CONFIG_MAX_DTR_BYTES);
        TEST_ASSERT_TRUE((uint8_t)(spec->dtr_count + 1u) <= DALI_SEQUENCE_MAX_STEPS);
        if (spec->dtr_count > 0u) {
            TEST_ASSERT_NOT_NULL(spec->dtr_help);
        }

        DaliFrame frame = spec->build(3u, 1u);
        TEST_ASSERT_EQUAL_UINT8(DALI_EXTENDED_FRAME_BITS, frame.bit_length);

        for (uint8_t j = (uint8_t)(i + 1u); j < dali_cli_iconfig_count(); j++) {
            TEST_ASSERT_TRUE(strcmp(spec->name, dali_cli_iconfig_at(j)->name) != 0);
        }
    }
}

/*
 * CATCH MOVEMENT and CANCEL HOLD TIMER are the only Part 303 instance commands
 * sent once; everything else in the table is a configuration write and must be
 * marked send-twice, or the device discards it.
 */
static void test_iconfig_send_twice_matches_standard(void)
{
    TEST_ASSERT_FALSE(dali_cli_iconfig_find("occ-catch-movement")->send_twice);
    TEST_ASSERT_FALSE(dali_cli_iconfig_find("occ-cancel-hold")->send_twice);

    for (uint8_t i = 0u; i < dali_cli_iconfig_count(); i++) {
        const DaliCliInstanceConfig *spec = dali_cli_iconfig_at(i);
        if (strcmp(spec->name, "occ-catch-movement") == 0 ||
            strcmp(spec->name, "occ-cancel-hold") == 0) {
            continue;
        }
        TEST_ASSERT_TRUE_MESSAGE(spec->send_twice,
                                 "instance configuration must be sent twice");
    }
}

static void test_lunatone_table(void)
{
    TEST_ASSERT_EQUAL_UINT8(dali_lunatone_command_count(), dali_cli_lunatone_count());

    for (uint8_t i = 0u; i < dali_cli_lunatone_count(); i++) {
        const DaliCliLunatoneCommand *spec = dali_cli_lunatone_at(i);
        TEST_ASSERT_EQUAL_PTR(spec, dali_cli_lunatone_find(spec->name));
        TEST_ASSERT_NOT_NULL(dali_lunatone_command_lookup(spec->id));
    }
    TEST_ASSERT_NULL(dali_cli_lunatone_find("nope"));
}

/* ---------------------------------------------------------------------------
 * Table listing
 * --------------------------------------------------------------------------*/

static void test_table_names_round_trip(void)
{
    for (uint8_t i = 0u; i < (uint8_t)DALI_CLI_TABLE_COUNT; i++) {
        const char *name = dali_cli_table_name((DaliCliTableId)i);
        TEST_ASSERT_NOT_NULL(name);

        DaliCliTableId found;
        TEST_ASSERT_TRUE(dali_cli_table_find(name, &found));
        TEST_ASSERT_EQUAL((DaliCliTableId)i, found);
    }

    DaliCliTableId found;
    TEST_ASSERT_FALSE(dali_cli_table_find("nope", &found));
    TEST_ASSERT_NULL(dali_cli_table_name(DALI_CLI_TABLE_COUNT));
}

static void test_print_table_lists_every_entry(void)
{
    DaliCliOut out = capture_begin();
    dali_cli_print_table(&out, DALI_CLI_TABLE_QUERY);
    TEST_ASSERT_FALSE(s_sink.truncated);
    for (uint8_t i = 0u; i < dali_cli_query_count(); i++) {
        TEST_ASSERT_NOT_NULL(strstr(s_capture, dali_cli_query_at(i)->name));
    }

    out = capture_begin();
    dali_cli_print_table(&out, DALI_CLI_TABLE_DT8);
    TEST_ASSERT_FALSE(s_sink.truncated);
    for (uint8_t i = 0u; i < dali_cli_dt8_count(); i++) {
        TEST_ASSERT_NOT_NULL(strstr(s_capture, dali_cli_dt8_at(i)->name));
    }

    out = capture_begin();
    dali_cli_print_table(&out, DALI_CLI_TABLE_ICONFIG);
    TEST_ASSERT_FALSE(s_sink.truncated);
    for (uint8_t i = 0u; i < dali_cli_iconfig_count(); i++) {
        TEST_ASSERT_NOT_NULL(strstr(s_capture, dali_cli_iconfig_at(i)->name));
    }
}

static void test_print_table_marks_send_twice_specials(void)
{
    DaliCliOut out = capture_begin();
    dali_cli_print_table(&out, DALI_CLI_TABLE_SPECIAL);
    TEST_ASSERT_NOT_NULL(strstr(s_capture, "initialise <0-255> [send twice]"));
    TEST_ASSERT_NOT_NULL(strstr(s_capture, "compare [waits reply]"));
}

/* ---------------------------------------------------------------------------
 * Response formatting
 * --------------------------------------------------------------------------*/

static DaliFrame backward(uint8_t raw)
{
    return (DaliFrame){ .data = raw, .bit_length = DALI_BACKWARD_FRAME_BITS };
}

static void test_print_response_status_decodes_fields(void)
{
    DaliFrame reply = backward(0x04u);  /* lamp arc power on */
    DaliCliOut out = capture_begin();
    dali_cli_print_response(&out, "status", DALI_RESP_STATUS, &reply);

    TEST_ASSERT_NOT_NULL(strstr(s_capture, "status: 0x04 arc-on\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(s_capture, "Lamp arc power on:     YES"));
    TEST_ASSERT_NOT_NULL(strstr(s_capture, "Ballast failure:       no"));
}

/* ---------------------------------------------------------------------------
 * Single-line response formatting
 *
 * The ESPHome console's whole answer is one Home Assistant text state, so it
 * formats replies through these rather than through the printing forms. The
 * values are written from the standard's response definitions, not read back
 * from the formatter.
 * --------------------------------------------------------------------------*/

static void test_format_status_names_only_the_set_flags(void)
{
    char buf[DALI_CLI_STATUS_LINE_MAX];

    TEST_ASSERT_EQUAL_UINT(strlen("0x00 none"),
                           dali_cli_format_status(buf, sizeof(buf), 0x00u));
    TEST_ASSERT_EQUAL_STRING("0x00 none", buf);

    /* bit 1 lamp failure, bit 2 lamp arc power on */
    dali_cli_format_status(buf, sizeof(buf), 0x06u);
    TEST_ASSERT_EQUAL_STRING("0x06 lamp-fail,arc-on", buf);

    /* bit 6 missing short address — the one a freshly reset gear reports */
    dali_cli_format_status(buf, sizeof(buf), 0x40u);
    TEST_ASSERT_EQUAL_STRING("0x40 no-addr", buf);
}

/*
 * The buffer has to hold the worst case, or a gear reporting every fault at
 * once would have its status silently clipped to the faults that fitted.
 */
static void test_format_status_fits_all_eight_flags(void)
{
    char buf[DALI_CLI_STATUS_LINE_MAX];
    size_t len = dali_cli_format_status(buf, sizeof(buf), 0xFFu);

    TEST_ASSERT_LESS_THAN_UINT(sizeof(buf) - 1u, len);
    TEST_ASSERT_EQUAL_STRING(
        "0xFF ballast-fail,lamp-fail,arc-on,limit-err,fading,reset,no-addr,power-fail",
        buf);
}

/*
 * `discover` printed the version byte halved, so DALI-2 gear read "v4". The
 * byte packs major.minor into 6 + 2 bits: 0x08 is 2.0.
 */
static void test_format_gear_version_unpacks_major_and_minor(void)
{
    char buf[DALI_CLI_VERSION_TEXT_MAX];

    TEST_ASSERT_EQUAL_UINT(strlen("v2.0"),
                           dali_cli_format_gear_version(buf, sizeof(buf), 0x08u));
    TEST_ASSERT_EQUAL_STRING("v2.0", buf);

    dali_cli_format_gear_version(buf, sizeof(buf), 0x09u);
    TEST_ASSERT_EQUAL_STRING("v2.1", buf);

    dali_cli_format_gear_version(buf, sizeof(buf), 0x0Cu);
    TEST_ASSERT_EQUAL_STRING("v3.0", buf);

    dali_cli_format_gear_version(buf, sizeof(buf), 0xFFu);
    TEST_ASSERT_EQUAL_STRING("v63.3", buf);
}

/* Below 2.0 the packing would claim versions nobody published, so the byte
 * prints as it came. */
static void test_format_gear_version_prints_older_answers_raw(void)
{
    char buf[DALI_CLI_VERSION_TEXT_MAX];

    dali_cli_format_gear_version(buf, sizeof(buf), 0x01u);
    TEST_ASSERT_EQUAL_STRING("version=0x01", buf);

    dali_cli_format_gear_version(buf, sizeof(buf), 0x00u);
    TEST_ASSERT_EQUAL_STRING("version=0x00", buf);

    /* The longest output there is, and it fits. */
    TEST_ASSERT_EQUAL_UINT(strlen("version=0x07"),
                           dali_cli_format_gear_version(buf, sizeof(buf), 0x07u));
    TEST_ASSERT_EQUAL_STRING("version=0x07", buf);

    TEST_ASSERT_EQUAL_UINT(0u, dali_cli_format_gear_version(NULL, 8u, 0x08u));
}

static void test_format_response_matches_the_printed_forms(void)
{
    char buf[DALI_CLI_RESPONSE_LINE_MAX];

    DaliFrame yes = backward(DALI_YES_RESPONSE);
    dali_cli_format_response(buf, sizeof(buf), "present", DALI_RESP_YES_NO, &yes);
    TEST_ASSERT_EQUAL_STRING("present: yes (0xFF)", buf);

    DaliFrame value = backward(0x2Au);
    dali_cli_format_response(buf, sizeof(buf), "actual", DALI_RESP_UINT8, &value);
    TEST_ASSERT_EQUAL_STRING("actual: 42 (0x2A)", buf);

    dali_cli_format_response(buf, sizeof(buf), "groups-0-7", DALI_RESP_BITSET8, &value);
    TEST_ASSERT_EQUAL_STRING("groups-0-7: 0x2A", buf);

    DaliFrame fade = backward(0x37u);
    dali_cli_format_response(buf, sizeof(buf), "fade", DALI_RESP_FADE_TIME_RATE, &fade);
    TEST_ASSERT_EQUAL_STRING("fade: fade_time=3 fade_rate=7 (0x37)", buf);

    DaliFrame status = backward(0x04u);
    dali_cli_format_response(buf, sizeof(buf), "status", DALI_RESP_STATUS, &status);
    TEST_ASSERT_EQUAL_STRING("status: 0x04 arc-on", buf);
}

/* A reply that never arrived must not be formatted as a plausible number. */
static void test_format_response_reports_malformed(void)
{
    char buf[DALI_CLI_RESPONSE_LINE_MAX];

    DaliFrame forward = { .data = 0xFF00u, .bit_length = DALI_FORWARD_FRAME_BITS };
    dali_cli_format_response(buf, sizeof(buf), "actual", DALI_RESP_UINT8, &forward);
    TEST_ASSERT_EQUAL_STRING("actual: malformed reply", buf);

    dali_cli_format_response(buf, sizeof(buf), "actual", DALI_RESP_UINT8, NULL);
    TEST_ASSERT_EQUAL_STRING("actual: malformed reply", buf);
}

/*
 * A short buffer truncates rather than overruns, and always stays terminated.
 * The console's result buffer is fixed, so this is the behaviour it relies on.
 */
static void test_format_response_truncates_within_bounds(void)
{
    char buf[8] = { 'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x' };
    DaliFrame reply = backward(0x2Au);

    size_t len = dali_cli_format_response(buf, sizeof(buf), "actual",
                                          DALI_RESP_UINT8, &reply);
    TEST_ASSERT_EQUAL_UINT(sizeof(buf) - 1u, len);
    TEST_ASSERT_EQUAL_CHAR('\0', buf[sizeof(buf) - 1u]);
    TEST_ASSERT_EQUAL_STRING("actual:", buf);

    /* A zero-capacity buffer writes nothing at all. */
    TEST_ASSERT_EQUAL_UINT(0u, dali_cli_format_response(buf, 0u, "actual",
                                                        DALI_RESP_UINT8, &reply));
}

/*
 * Which specials a front end without a guarded commissioning workflow refuses.
 *
 * The list is asserted in both directions: a name wrongly marked would either
 * put a bus-wide readdressing behind a Home Assistant text box, or withhold
 * TERMINATE from the operator who needs it to undo one.
 */
static void test_special_commissioning_set(void)
{
    static const char *restricted[] = {
        "initialise", "randomise", "search-h", "search-m", "search-l",
        "program-short", "withdraw", "write-memory", "write-memory-nr",
    };
    static const char *allowed[] = {
        "terminate", "compare", "ping", "verify-short", "query-short",
        "enable-type", "dtr0", "dtr1", "dtr2",
    };

    for (size_t i = 0u; i < sizeof(restricted) / sizeof(restricted[0]); i++) {
        const DaliCliGearCommand *spec = dali_cli_special_find(restricted[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(spec, restricted[i]);
        TEST_ASSERT_TRUE_MESSAGE(dali_cli_special_is_commissioning(spec->id),
                                 restricted[i]);
    }

    for (size_t i = 0u; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        const DaliCliGearCommand *spec = dali_cli_special_find(allowed[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(spec, allowed[i]);
        TEST_ASSERT_FALSE_MESSAGE(dali_cli_special_is_commissioning(spec->id),
                                  allowed[i]);
    }

    /* Every name in the table is accounted for above. */
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(sizeof(restricted) / sizeof(restricted[0]) +
                                      sizeof(allowed) / sizeof(allowed[0])),
                            dali_cli_special_count());
}

/*
 * The config table's commissioning set. Gating `special program-short` while
 * leaving SET SHORT ADDRESS open refuses the harder spelling of re-addressing
 * and permits the easier one, so this asserts the set by name rather than by
 * whether the command happens to consume DTR0.
 */
/*
 * The `address` verb's shape.
 *
 * It is the checked tier over `config`/`config-dtr0`, so its arguments are
 * addresses written the way targets are, and the keyword sits second rather
 * than first. That last part is unusual enough in this table to be worth
 * asserting: dali_cli_has_subcommand() does not care about position, and a
 * handler that assumed tok[1] would silently accept `address set a5`.
 */
static void test_address_verb_shape(void)
{
    const DaliCliCommandSpec *spec = dali_cli_command_find("address");
    TEST_ASSERT_NOT_NULL(spec);
    TEST_ASSERT_EQUAL(DALI_CLI_CMD_ADDRESS, spec->id);

    /*
     * Subject and keyword, plus an argument on every arm but `clear` — which
     * takes the address away and so has nothing to name. The spec declares the
     * widest form, and the handler checks the exact shape per subcommand; what
     * is asserted here is that a two-argument line reaches the handler at all,
     * because the resolver rejects on arity before dispatch.
     */
    TEST_ASSERT_EQUAL_UINT8(2u, spec->min_args);
    TEST_ASSERT_EQUAL_UINT8(3u, spec->max_args);

    TEST_ASSERT_TRUE(dali_cli_has_subcommand(spec, "set"));
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(spec, "add"));
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(spec, "remove"));
    TEST_ASSERT_TRUE(dali_cli_has_subcommand(spec, "clear"));
    /* The config table's spellings are not this verb's. */
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(spec, "add-group"));
    TEST_ASSERT_FALSE(dali_cli_has_subcommand(spec, "set-short-address-dtr0"));
}

/*
 * The arity widening `clear` needed must not turn the other arms into
 * two-argument verbs. `address a5 set` resolves — the bounds cannot express
 * "three unless the keyword is clear" — so the handler is what refuses it, and
 * this pins the resolver's half of that split: both lengths reach dispatch,
 * neither one nor four does.
 */
static void test_address_clear_arity(void)
{
    DaliCliTokens             tokens;
    const DaliCliCommandSpec *spec = NULL;

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK,
                      dali_cli_resolve("address a5 clear", &tokens, &spec));
    TEST_ASSERT_EQUAL_UINT8(3u, tokens.count);
    /* Absent tokens are empty rather than stale, which is what lets the
     * handler dispatch on count without reading past the end. */
    TEST_ASSERT_EQUAL_STRING("", tokens.tok[3]);

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK,
                      dali_cli_resolve("address a5 set a13", &tokens, &spec));
    TEST_ASSERT_EQUAL_UINT8(4u, tokens.count);

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY,
                      dali_cli_resolve("address a5", &tokens, &spec));
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_ARITY,
                      dali_cli_resolve("address a5 clear now please",
                                       &tokens, &spec));
}

/*
 * `clear` is the same DALI command as `set` with a different DTR0, so it is the
 * same gated operation. The gate lives in the shell; what is pinned here is
 * that there is no second command it could be spelled with that might escape
 * the commissioning set.
 */
static void test_address_clear_is_the_gated_operation(void)
{
    const DaliCliGearCommand *spec =
        dali_cli_config_find("set-short-address-dtr0");
    TEST_ASSERT_NOT_NULL(spec);
    TEST_ASSERT_EQUAL(DALI_CMD_SET_SHORT_ADDRESS_DTR0, spec->id);
    TEST_ASSERT_TRUE(dali_cli_config_is_commissioning(spec->id));

    /* The value that means "no short address" is outside the encoded range, so
     * it can never be a destination `set` would produce. */
    uint8_t decoded = 0u;
    TEST_ASSERT_NOT_EQUAL(DALI_OK,
                          dali_commissioning_decode_short_address(
                              DALI_COMMISSIONING_NO_SHORT_ADDRESS, &decoded));
    for (uint8_t addr = 0u; addr <= DALI_MAX_SHORT_ADDRESS; addr++) {
        TEST_ASSERT_NOT_EQUAL(DALI_COMMISSIONING_NO_SHORT_ADDRESS,
                              dali_commissioning_encode_short_address(addr));
    }
}

/*
 * Both halves of an `address` line parse through dali_cli_parse_target(), which
 * is what makes `a13` and `g1` self-describing: the handler type-checks what
 * came back rather than guessing from the keyword. Assert the discrimination
 * those refusals rest on.
 */
static void test_address_arguments_are_targets(void)
{
    DaliTarget v;

    TEST_ASSERT_TRUE(dali_cli_parse_target("a13", &v));
    TEST_ASSERT_EQUAL(DALI_ADDR_SHORT, v.type);
    TEST_ASSERT_EQUAL_UINT8(13u, v.address);

    TEST_ASSERT_TRUE(dali_cli_parse_target("g1", &v));
    TEST_ASSERT_EQUAL(DALI_ADDR_GROUP, v.type);
    TEST_ASSERT_EQUAL_UINT8(1u, v.address);

    /* `address b set ...` and `address g1 set ...` are refused on this type,
     * because neither subject can be read back off the bus. */
    TEST_ASSERT_TRUE(dali_cli_parse_target("b", &v));
    TEST_ASSERT_EQUAL(DALI_ADDR_BROADCAST, v.type);

    /* A bare number is a short address, so `address a5 add 1` is caught as
     * "add takes a group" rather than quietly meaning g1. */
    TEST_ASSERT_TRUE(dali_cli_parse_target("1", &v));
    TEST_ASSERT_EQUAL(DALI_ADDR_SHORT, v.type);
}

/*
 * The device-space subject.
 *
 * `d<N>` is the only spelling that reaches the control-device arms, and the `d`
 * is mandatory. That strictness is the safety property: every other address
 * argument in this CLI accepts a bare number, so a device parser that did too
 * would leave `address 5 clear` meaning gear and `address d5 clear` meaning a
 * device with nothing on the line to say which -- and the two spaces are
 * independent, so gear 5 and device 5 are unrelated units.
 */
static void test_parse_device_addr_requires_the_d_prefix(void)
{
    uint8_t v = 0xFFu;

    TEST_ASSERT_TRUE(dali_cli_parse_device_addr("d0", &v));
    TEST_ASSERT_EQUAL_UINT8(0u, v);
    TEST_ASSERT_TRUE(dali_cli_parse_device_addr("d63", &v));
    TEST_ASSERT_EQUAL_UINT8(63u, v);

    /* A bare number is never a device address, and neither is the gear or
     * group spelling. Each of these would be a write into the wrong space. */
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr("5", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr("a5", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr("g5", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr("b", &v));

    /* Same bounds and same trailing-character rejection as everything else. */
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr("d64", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr("d", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr("d5x", &v));
    TEST_ASSERT_FALSE(dali_cli_parse_device_addr(NULL, &v));
}

/*
 * The gear parser must not accept the device spelling either. If it did,
 * `address d5 set d7` would resolve as gear and re-address the wrong space --
 * the exact confusion the separate parser exists to prevent.
 */
static void test_the_gear_parsers_reject_the_device_spelling(void)
{
    DaliTarget target;
    uint8_t    v = 0u;

    TEST_ASSERT_FALSE(dali_cli_parse_target("d5", &target));
    TEST_ASSERT_FALSE(dali_cli_parse_short_addr("d5", &v));
}

/*
 * A device line resolves to the same arity the gear one does, so both reach the
 * handler and the handler is what splits them. `address d5 add g3` resolves
 * here and is refused there, because the resolver cannot express "the group
 * arms are gear only".
 */
static void test_address_device_lines_reach_the_handler(void)
{
    DaliCliTokens             tokens;
    const DaliCliCommandSpec *spec = NULL;

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK,
                      dali_cli_resolve("address d5 clear", &tokens, &spec));
    TEST_ASSERT_EQUAL_UINT8(3u, tokens.count);
    TEST_ASSERT_EQUAL_STRING("d5", tokens.tok[1]);

    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK,
                      dali_cli_resolve("address d5 set d7", &tokens, &spec));
    TEST_ASSERT_EQUAL_UINT8(4u, tokens.count);
    TEST_ASSERT_EQUAL_STRING("d7", tokens.tok[3]);

    /* Resolves; the handler refuses it. */
    TEST_ASSERT_EQUAL(DALI_CLI_RESOLVE_OK,
                      dali_cli_resolve("address d5 add g3", &tokens, &spec));
}

/*
 * The device re-addressing command must be the one the walk's own de-address
 * uses, and its DTR0 sentinel must stay outside the range a device reads as an
 * address -- otherwise `address d<N> clear` would write an address rather than
 * remove one. The device space reads DTR0 raw, so that range is 0..63 itself.
 */
static void test_device_clear_writes_a_value_no_address_encodes_to(void)
{
    const DaliCommandInfo *cmd =
        dali_command_lookup(DALI_CMD_DEVICE_SET_SHORT_ADDRESS_DTR0);
    TEST_ASSERT_NOT_NULL(cmd);
    TEST_ASSERT_TRUE_MESSAGE(cmd->send_twice,
                             "SET SHORT ADDRESS DTR0 is send-twice in both spaces");

    TEST_ASSERT_GREATER_THAN_UINT8(DALI_MAX_SHORT_ADDRESS,
                                   DALI_COMMISSIONING_NO_SHORT_ADDRESS);
}

/*
 * `set` re-addresses gear, so it must be gated wherever the config spelling is.
 * The gate itself lives in the shell, but the fact it is the same operation is
 * asserted here: if SET SHORT ADDRESS ever left the commissioning set, the
 * `address` verb would need to stop being gated too, and this pins the pair.
 */
static void test_address_set_is_the_gated_operation(void)
{
    const DaliCliGearCommand *spec =
        dali_cli_config_find("set-short-address-dtr0");
    TEST_ASSERT_NOT_NULL(spec);
    TEST_ASSERT_TRUE(dali_cli_config_is_commissioning(spec->id));

    /* Group membership is not gated on either spelling. */
    const DaliCliGearCommand *add = dali_cli_config_find("add-group");
    TEST_ASSERT_NOT_NULL(add);
    TEST_ASSERT_FALSE(dali_cli_config_is_commissioning(add->id));
}

static void test_config_commissioning_set(void)
{
    const DaliCliGearCommand *spec =
        dali_cli_config_find("set-short-address-dtr0");
    TEST_ASSERT_NOT_NULL(spec);
    TEST_ASSERT_TRUE(dali_cli_config_is_commissioning(spec->id));

    /* Every other config name, including the rest of the DTR0 forms: a wrong
     * fade time is visible and reversible, a lost short address is not. */
    uint8_t count = dali_cli_config_count();
    uint8_t restricted = 0u;
    for (uint8_t i = 0u; i < count; i++) {
        const DaliCliGearCommand *entry = dali_cli_config_at(i);
        TEST_ASSERT_NOT_NULL(entry);
        if (dali_cli_config_is_commissioning(entry->id)) {
            restricted++;
        }
    }
    TEST_ASSERT_EQUAL_UINT8(1u, restricted);
}

/*
 * The group edits are the config commands a broadcast target must not carry,
 * and they are the only ones: the predicate is what keeps the console and the
 * shell from disagreeing about it.
 */
static void test_config_broadcast_rejection_set(void)
{
    static const char *rejected[] = { "add-group", "remove-group" };

    for (size_t i = 0u; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
        const DaliCliGearCommand *spec = dali_cli_config_find(rejected[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(spec, rejected[i]);
        TEST_ASSERT_TRUE_MESSAGE(dali_cli_config_rejects_broadcast(spec->id),
                                 rejected[i]);
    }

    uint8_t count = dali_cli_config_count();
    uint8_t rejecting = 0u;
    for (uint8_t i = 0u; i < count; i++) {
        const DaliCliGearCommand *entry = dali_cli_config_at(i);
        TEST_ASSERT_NOT_NULL(entry);
        if (dali_cli_config_rejects_broadcast(entry->id)) {
            rejecting++;
        }
    }
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(sizeof(rejected) / sizeof(rejected[0])),
                            rejecting);

    /* `remove-scene` shares the group commands' shape — addressed, one 0-15
     * parameter — and is deliberately not in the set: clearing a scene on every
     * device is representable, and losing a group's poll target is not. */
    const DaliCliGearCommand *scene = dali_cli_config_find("remove-scene");
    TEST_ASSERT_NOT_NULL(scene);
    TEST_ASSERT_FALSE(dali_cli_config_rejects_broadcast(scene->id));
}

/* ---------------------------------------------------------------------------
 * Raw frames and the commissioning policy
 * --------------------------------------------------------------------------*/

/*
 * Every Part 102 special a raw frame can spell is classified exactly as the
 * `special` verb classifies it by name. One list, read two ways: a special
 * added to the gated set is gated in hex without anyone remembering to.
 */
static void test_raw_classifier_agrees_with_the_special_policy(void)
{
    for (uint8_t i = 0u; i < dali_cli_special_count(); i++) {
        const DaliCliGearCommand *spec = dali_cli_special_at(i);
        DaliFrame frame;
        TEST_ASSERT_EQUAL(DALI_OK, dali_build_special(spec->id, 0x00u, &frame));
        TEST_ASSERT_EQUAL_MESSAGE(dali_cli_special_is_commissioning(spec->id),
                                  dali_cli_raw_frame_is_commissioning(&frame),
                                  spec->name);
    }

    /* The two lines from the report, spelled as an operator would type them. */
    DaliFrame initialise = { .data = 0xA500u, .bit_length = 16u };
    DaliFrame randomise  = { .data = 0xA700u, .bit_length = 16u };
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&initialise));
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&randomise));
}

/* SET SHORT ADDRESS (DTR0) is gated whatever it is addressed to, including
 * broadcast unaddressed, which no named verb can reach. Its neighbours are not. */
static void test_raw_classifier_gates_set_short_address_on_every_target(void)
{
    DaliFrame frame;

    TEST_ASSERT_EQUAL(DALI_OK, dali_build_command(DALI_ADDR_SHORT, 5u,
                                                  DALI_CMD_SET_SHORT_ADDRESS_DTR0,
                                                  0u, &frame));
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));
    TEST_ASSERT_EQUAL(DALI_OK, dali_build_command(DALI_ADDR_GROUP, 3u,
                                                  DALI_CMD_SET_SHORT_ADDRESS_DTR0,
                                                  0u, &frame));
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));
    TEST_ASSERT_EQUAL(DALI_OK, dali_build_command(DALI_ADDR_BROADCAST, 0u,
                                                  DALI_CMD_SET_SHORT_ADDRESS_DTR0,
                                                  0u, &frame));
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));
    DaliFrame unaddressed = { .data = 0xFD80u, .bit_length = 16u };
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&unaddressed));

    TEST_ASSERT_EQUAL(DALI_OK, dali_build_command(DALI_ADDR_SHORT, 5u,
                                                  DALI_CMD_ADD_TO_GROUP,
                                                  3u, &frame));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&frame));
    TEST_ASSERT_EQUAL(DALI_OK, dali_build_command(DALI_ADDR_BROADCAST, 0u,
                                                  DALI_CMD_RESET, 0u, &frame));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&frame));

    /* DAPC 0x80 to a5 has the opcode byte of SET SHORT ADDRESS but no selector
     * bit: it sets a level, and must not be caught by the byte value alone. */
    DaliFrame dapc = { .data = 0x0A80u, .bit_length = 16u };
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&dapc));
}

/* The Part 103 addressing steps are gated; the rest of the special space is
 * not, which is the same line `special` draws for Part 102. */
static void test_raw_classifier_gates_part_103_addressing(void)
{
    static const DaliCommandId gated[] = {
        DALI_CMD_DEVICE_INITIALISE,
        DALI_CMD_DEVICE_RANDOMISE,
        DALI_CMD_DEVICE_WITHDRAW,
        DALI_CMD_DEVICE_SEARCH_ADDRH,
        DALI_CMD_DEVICE_SEARCH_ADDRM,
        DALI_CMD_DEVICE_SEARCH_ADDRL,
        DALI_CMD_DEVICE_PROGRAM_SHORT_ADDRESS,
    };
    static const DaliCommandId open[] = {
        DALI_CMD_DEVICE_TERMINATE,
        DALI_CMD_DEVICE_COMPARE,
        DALI_CMD_DEVICE_VERIFY_SHORT_ADDRESS,
        DALI_CMD_DEVICE_QUERY_SHORT_ADDRESS,
    };
    DaliFrame frame;

    for (size_t i = 0u; i < sizeof(gated) / sizeof(gated[0]); i++) {
        TEST_ASSERT_EQUAL(DALI_OK, dali_build_device_special(gated[i], 0x7Fu, &frame));
        TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));
    }
    for (size_t i = 0u; i < sizeof(open) / sizeof(open[0]); i++) {
        TEST_ASSERT_EQUAL(DALI_OK, dali_build_device_special(open[i], 0u, &frame));
        TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&frame));
    }

    /* A device DTR load is open, as `dtr` is. The memory write is gated, as
     * `devmem write` is: spelling it in hex must not get round the verb. */
    TEST_ASSERT_EQUAL(DALI_OK, dali_build_control_device_dtr_data(DALI_DTR0, 5u, &frame));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&frame));
    frame = dali_cmd_control_device_write_memory_location_no_reply(0x55u);
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));
    frame = dali_cmd_control_device_write_memory_location(0x55u);
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));
}

/* Device-level SET SHORT ADDRESS is `address dN set`'s frame; the instance
 * byte is what separates it from an instance command sharing its opcode. */
static void test_raw_classifier_gates_device_set_short_address(void)
{
    DaliFrame frame;

    TEST_ASSERT_EQUAL(DALI_OK, dali_build_device_command(
                                   7u, DALI_CMD_DEVICE_SET_SHORT_ADDRESS_DTR0, &frame));
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));
    TEST_ASSERT_EQUAL(DALI_OK, dali_build_device_broadcast_command(
                                   DALI_CMD_DEVICE_SET_SHORT_ADDRESS_DTR0, &frame));
    TEST_ASSERT_TRUE(dali_cli_raw_frame_is_commissioning(&frame));

    TEST_ASSERT_EQUAL(DALI_OK, dali_build_device_broadcast_command(
                                   DALI_CMD_START_QUIESCENT_MODE, &frame));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&frame));
    DaliFrame instance_command = dali_cmd_instance(7u, 0u, 0x14u);
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&instance_command));
}

/* Ordinary traffic, events, and odd widths pass. */
static void test_raw_classifier_passes_everything_else(void)
{
    DaliFrame frame;

    TEST_ASSERT_EQUAL(DALI_OK, dali_build_command(DALI_ADDR_SHORT, 0u,
                                                  DALI_CMD_OFF, 0u, &frame));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&frame));
    TEST_ASSERT_EQUAL(DALI_OK, dali_build_command(DALI_ADDR_SHORT, 0u,
                                                  DALI_CMD_QUERY_STATUS, 0u, &frame));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&frame));

    DaliFrame event = { .data = 0x008001u, .bit_length = 24u };
    DaliFrame backward_width = { .data = 0xA5u, .bit_length = 8u };
    DaliFrame odd_width = { .data = 0xA500u, .bit_length = 17u };
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&event));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&backward_width));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(&odd_width));
    TEST_ASSERT_FALSE(dali_cli_raw_frame_is_commissioning(NULL));
}

static void test_print_response_yes_no(void)
{
    DaliFrame yes = backward(DALI_YES_RESPONSE);
    DaliCliOut out = capture_begin();
    dali_cli_print_response(&out, "present", DALI_RESP_YES_NO, &yes);
    TEST_ASSERT_EQUAL_STRING("present: yes (0xFF)\r\n", s_capture);

    DaliFrame no = backward(0x00u);
    out = capture_begin();
    dali_cli_print_response(&out, "present", DALI_RESP_YES_NO, &no);
    TEST_ASSERT_EQUAL_STRING("present: no (0x00)\r\n", s_capture);
}

static void test_print_response_uint8_and_bitset(void)
{
    DaliFrame reply = backward(0x2Au);

    DaliCliOut out = capture_begin();
    dali_cli_print_response(&out, "actual", DALI_RESP_UINT8, &reply);
    TEST_ASSERT_EQUAL_STRING("actual: 42 (0x2A)\r\n", s_capture);

    out = capture_begin();
    dali_cli_print_response(&out, "groups-0-7", DALI_RESP_BITSET8, &reply);
    TEST_ASSERT_EQUAL_STRING("groups-0-7: 0x2A\r\n", s_capture);
}

static void test_print_response_fade_splits_nibbles(void)
{
    DaliFrame reply = backward(0x37u);
    DaliCliOut out = capture_begin();
    dali_cli_print_response(&out, "fade", DALI_RESP_FADE_TIME_RATE, &reply);
    TEST_ASSERT_EQUAL_STRING("fade: fade_time=3 fade_rate=7 (0x37)\r\n", s_capture);
}

/*
 * A forward-length frame is not a backward frame. Printing it as a number would
 * hand the operator a plausible value for a reply that never arrived.
 */
static void test_print_response_rejects_non_backward_frame(void)
{
    DaliFrame wrong = { .data = 0xFF00u, .bit_length = DALI_FORWARD_FRAME_BITS };
    DaliCliOut out = capture_begin();
    dali_cli_print_response(&out, "actual", DALI_RESP_UINT8, &wrong);
    TEST_ASSERT_EQUAL_STRING("actual: malformed reply\r\n", s_capture);

    out = capture_begin();
    dali_cli_print_response(&out, "actual", DALI_RESP_UINT8, NULL);
    TEST_ASSERT_EQUAL_STRING("actual: malformed reply\r\n", s_capture);
}

static void test_print_tx_and_error_results(void)
{
    DaliCliOut out = capture_begin();
    dali_cli_print_tx_result(&out, "level", DALI_OK);
    TEST_ASSERT_EQUAL_STRING("level: OK\r\n", s_capture);

    out = capture_begin();
    dali_cli_print_tx_result(&out, "level", DALI_ERR_QUEUE_FULL);
    TEST_ASSERT_EQUAL_STRING("level: queue full\r\n", s_capture);

    out = capture_begin();
    dali_cli_print_error(&out, "status", DALI_ERR_TIMEOUT);
    TEST_ASSERT_EQUAL_STRING("status: timeout\r\n", s_capture);

    out = capture_begin();
    dali_cli_print_error(&out, "status", DALI_ERR_INTERVENED);
    TEST_ASSERT_EQUAL_STRING("status: intervened\r\n", s_capture);

    /* The reason this stopped printing numbers: a commissioning run reports
     * this code routinely, and "ERR 12" told an operator nothing. */
    out = capture_begin();
    dali_cli_print_error(&out, "compare", DALI_ERR_RX_ACTIVITY);
    TEST_ASSERT_EQUAL_STRING("compare: rx activity\r\n", s_capture);

    /* A code this build has no name for still carries its number. */
    out = capture_begin();
    dali_cli_print_error(&out, "status", (DaliError)99);
    TEST_ASSERT_EQUAL_STRING("status: ERR 99\r\n", s_capture);
}

static void test_print_frame_widths(void)
{
    DaliFrame f16 = { .data = 0x00FEu, .bit_length = DALI_FORWARD_FRAME_BITS };
    DaliCliOut out = capture_begin();
    dali_cli_print_frame(&out, "TX: ", &f16);
    TEST_ASSERT_EQUAL_STRING("TX: 0x00FE (16-bit)\r\n", s_capture);

    DaliFrame f24 = { .data = 0x0103A5u, .bit_length = DALI_EXTENDED_FRAME_BITS };
    out = capture_begin();
    dali_cli_print_frame(&out, "RX: ", &f24);
    TEST_ASSERT_EQUAL_STRING("RX: 0x0103A5 (24-bit)\r\n", s_capture);

    DaliFrame f8 = backward(0x0Fu);
    out = capture_begin();
    dali_cli_print_frame(&out, "", &f8);
    TEST_ASSERT_EQUAL_STRING("0x0F (8-bit)\r\n", s_capture);
}

static void test_print_memory_block(void)
{
    const uint8_t data[] = { 0x00u, 0x1Fu, 0xA5u };
    DaliCliOut out = capture_begin();
    dali_cli_print_memory_block(&out, 0u, 0x03u, data, 3u);
    TEST_ASSERT_EQUAL_STRING("  bank 0 offset 0x03: 00 1F A5\r\n", s_capture);

    out = capture_begin();
    dali_cli_print_memory_block(&out, 0u, 0x03u, data, 0u);
    TEST_ASSERT_EQUAL_STRING("", s_capture);
}

/* A sink that runs out of room says so rather than reporting a clipped line. */
static void test_buffer_sink_reports_truncation(void)
{
    char small[8];
    DaliCliBufferSink sink;
    dali_cli_buffer_sink_init(&sink, small, sizeof(small));
    DaliCliOut out = dali_cli_buffer_out(&sink);

    dali_cli_write(&out, "1234");
    TEST_ASSERT_FALSE(sink.truncated);
    dali_cli_write(&out, "5678901");
    TEST_ASSERT_TRUE(sink.truncated);
    TEST_ASSERT_EQUAL_STRING("1234567", small);
}

/* ---------------------------------------------------------------------------
 * Peer classification
 * --------------------------------------------------------------------------*/

/*
 * Feed `text` one byte at a time, as a front end does. Returns the verdict after
 * the last byte and, through `decided_at`, how many bytes it took to become
 * final (0 when it never did).
 */
static DaliCliPeerVerdict sniff_text(const char *text, size_t *decided_at)
{
    DaliCliPeerSniffer sniffer;
    dali_cli_peer_sniffer_init(&sniffer);

    DaliCliPeerVerdict verdict = DALI_CLI_PEER_UNDECIDED;
    size_t at = 0u;
    for (size_t i = 0u; text[i] != '\0'; i++) {
        verdict = dali_cli_peer_sniff(&sniffer, (uint8_t)text[i]);
        if (verdict != DALI_CLI_PEER_UNDECIDED && at == 0u) {
            at = i + 1u;
        }
    }
    if (decided_at != NULL) {
        *decided_at = at;
    }
    return verdict;
}

/*
 * What a cross-site POST puts on the wire, body included: "scan" would run if
 * the body's lines reached the shell. The verdict lands on the request
 * target's '/', the sixth byte, long before the first line can end.
 */
static void test_peer_sniff_refuses_a_browser_post(void)
{
    size_t at = 0u;
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP,
                      sniff_text("POST / HTTP/1.1\r\n"
                                 "Host: dali-2k.local:2323\r\n"
                                 "Content-Type: text/plain\r\n"
                                 "\r\n"
                                 "x=\r\nscan\r\n", &at));
    TEST_ASSERT_EQUAL(6u, at);
}

/* Every request form a browser can be made to send to an origin server. */
static void test_peer_sniff_refuses_every_request_form(void)
{
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("GET / HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("GET /ws HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("HEAD /favicon.ico HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("OPTIONS * HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("PUT /x HTTP/1.1\r\n", NULL));
    /* WebDAV methods carry a hyphen; HTTP/2 prior knowledge opens with PRI. */
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("BASELINE-CONTROL / HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("UPDATEREDIRECTREF / HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("PRI * HTTP/2.0\r\n", NULL));
}

/* A shell client is passed on its first byte; verbs are lowercase. */
static void test_peer_sniff_passes_shell_lines(void)
{
    size_t at = 0u;
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("scan\r\n", &at));
    TEST_ASSERT_EQUAL(1u, at);
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("discover\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("query a3 status\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("\r\n", NULL));
    /* A telnet client opens with IAC option negotiation. */
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("\xFF\xFB\x01", NULL));
}

/*
 * The property a front end relies on to feed bytes through without holding any
 * back: the verdict is final by the time a CR or LF arrives, so the shell's
 * line assembly never completes a line ahead of it.
 */
static void test_peer_sniff_decides_before_any_line_ends(void)
{
    static const char *const cases[] = {
        "\r", "\n", "GET\r\n", "GET \r\n", "GET\n", "OPTIONS \n",
        "POST  \r\n", "A\r\n", "TRACE on\r\n", "scan\r\n",
    };

    for (size_t c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
        DaliCliPeerSniffer sniffer;
        dali_cli_peer_sniffer_init(&sniffer);
        for (const char *p = cases[c]; *p != '\0'; p++) {
            DaliCliPeerVerdict v = dali_cli_peer_sniff(&sniffer, (uint8_t)*p);
            if (*p == '\r' || *p == '\n') {
                TEST_ASSERT_NOT_EQUAL_MESSAGE(DALI_CLI_PEER_UNDECIDED, v, cases[c]);
            }
        }
    }
}

/* An uppercase word alone is not a request line: a target must follow. */
static void test_peer_sniff_needs_a_request_target(void)
{
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("TRACE on\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("GET  / HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("Get / HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("-GET / HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text(" GET / HTTP/1.1\r\n", NULL));
    /* A method and its space with nothing after them yet stay undecided,
     * which is safe: no line has ended. */
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_UNDECIDED, sniff_text("GET ", NULL));
}

static void test_peer_sniff_bounds_the_method(void)
{
    char line[DALI_CLI_HTTP_METHOD_MAX + 8u];

    memset(line, 'A', DALI_CLI_HTTP_METHOD_MAX);
    strcpy(line + DALI_CLI_HTTP_METHOD_MAX, " / H");
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text(line, NULL));

    memset(line, 'A', DALI_CLI_HTTP_METHOD_MAX + 1u);
    strcpy(line + DALI_CLI_HTTP_METHOD_MAX + 1u, " / H");
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text(line, NULL));
}

/* Only the opening line counts, in both directions. */
static void test_peer_sniff_verdict_is_final(void)
{
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, sniff_text("help\r\nGET / HTTP/1.1\r\n", NULL));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_HTTP, sniff_text("GET / HTTP/1.1\r\nhelp\r\n", NULL));

    DaliCliPeerSniffer sniffer;
    dali_cli_peer_sniffer_init(&sniffer);
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_UNDECIDED, dali_cli_peer_sniff(&sniffer, (uint8_t)'G'));
    dali_cli_peer_sniffer_init(&sniffer);
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, dali_cli_peer_sniff(&sniffer, (uint8_t)'s'));
    TEST_ASSERT_EQUAL(DALI_CLI_PEER_SHELL, dali_cli_peer_sniff(NULL, (uint8_t)'G'));
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_tokenize_splits_on_spaces);
    RUN_TEST(test_tokenize_collapses_runs_and_tabs);
    RUN_TEST(test_tokenize_strips_line_endings);
    RUN_TEST(test_tokenize_empty_and_blank_lines);
    RUN_TEST(test_tokenize_rejects_too_many_tokens);
    RUN_TEST(test_tokenize_rejects_over_long_token);
    RUN_TEST(test_tokenize_accepts_longest_valid_token);

    RUN_TEST(test_peer_sniff_refuses_a_browser_post);
    RUN_TEST(test_peer_sniff_refuses_every_request_form);
    RUN_TEST(test_peer_sniff_passes_shell_lines);
    RUN_TEST(test_peer_sniff_decides_before_any_line_ends);
    RUN_TEST(test_peer_sniff_needs_a_request_target);
    RUN_TEST(test_peer_sniff_bounds_the_method);
    RUN_TEST(test_peer_sniff_verdict_is_final);

    RUN_TEST(test_command_table_covers_every_id);
    RUN_TEST(test_command_table_entries_are_well_formed);
    RUN_TEST(test_command_names_are_unique_and_findable);
    RUN_TEST(test_subcommands_appear_in_usage);
    RUN_TEST(test_has_subcommand_rejects_non_members);
    RUN_TEST(test_help_lists_every_verb);
    RUN_TEST(test_usage_line_matches_table);
    RUN_TEST(test_schema_writes_full_chunks);
    RUN_TEST(test_schema_is_well_formed);
    RUN_TEST(test_schema_lists_every_table);
    RUN_TEST(test_schema_names_every_rule_action);
    RUN_TEST(test_schema_reports_policy);
    RUN_TEST(test_schema_marks_commissioning_specials);
    RUN_TEST(test_address_list_empty);
    RUN_TEST(test_address_list_ascending);
    RUN_TEST(test_address_list_full_with_longest_key);

    RUN_TEST(test_resolve_accepts_exact_arity);
    RUN_TEST(test_resolve_reports_empty_line);
    RUN_TEST(test_resolve_reports_unknown_verb);
    RUN_TEST(test_resolve_rejects_trailing_tokens);
    RUN_TEST(test_resolve_rejects_missing_arguments);
    RUN_TEST(test_resolve_accepts_optional_arguments);
    RUN_TEST(test_resolve_reports_malformed_line);
    RUN_TEST(test_report_resolve_messages);

    RUN_TEST(test_parse_u32_decimal_and_hex);
    RUN_TEST(test_parse_u32_leading_zero_is_decimal);
    RUN_TEST(test_parse_u32_rejects_junk_and_overflow);
    RUN_TEST(test_parse_u8_bounds);
    RUN_TEST(test_parse_hex_bytes_appends_across_calls);
    RUN_TEST(test_parse_hex_bytes_accepts_either_case);
    RUN_TEST(test_parse_hex_bytes_rejects_an_odd_length);
    RUN_TEST(test_parse_hex_bytes_rejects_junk_without_appending);
    RUN_TEST(test_parse_hex_bytes_stops_at_capacity);
    RUN_TEST(test_parse_hex_bytes_rejects_bad_arguments);
    RUN_TEST(test_parse_target_forms);
    RUN_TEST(test_parse_target_rejects_out_of_range);
    RUN_TEST(test_parse_short_addr_and_instance);
    RUN_TEST(test_parse_instance_selector);
    RUN_TEST(test_parse_device_addr_requires_the_d_prefix);
    RUN_TEST(test_the_gear_parsers_reject_the_device_spelling);
    RUN_TEST(test_address_device_lines_reach_the_handler);
    RUN_TEST(test_device_clear_writes_a_value_no_address_encodes_to);
    RUN_TEST(test_parse_level_distinguishes_mask);
    RUN_TEST(test_parse_len_token);
    RUN_TEST(test_parse_raw_frame);
    RUN_TEST(test_parse_raw_frame_rejects_over_wide_value);
    RUN_TEST(test_parse_raw_frame_rejects_malformed);

    RUN_TEST(test_query_table_entries_are_addressed_queries);
    RUN_TEST(test_config_table_entries_are_configuration_commands);
    RUN_TEST(test_special_table_entries_are_special_frames);
    RUN_TEST(test_gear_table_names_are_unique);

    RUN_TEST(test_dt6_table_is_well_formed);
    RUN_TEST(test_dt8_table_is_well_formed);
    RUN_TEST(test_dt6_builders_emit_addressed_frames);
    RUN_TEST(test_dt8_selector_table);

    RUN_TEST(test_iquery_table_is_well_formed);
    RUN_TEST(test_iquery_builders_reject_bad_arguments);
    RUN_TEST(test_iconfig_table_is_well_formed);
    RUN_TEST(test_iconfig_send_twice_matches_standard);
    RUN_TEST(test_lunatone_table);

    RUN_TEST(test_table_names_round_trip);
    RUN_TEST(test_print_table_lists_every_entry);
    RUN_TEST(test_print_table_marks_send_twice_specials);

    RUN_TEST(test_special_commissioning_set);
    RUN_TEST(test_config_commissioning_set);
    RUN_TEST(test_address_verb_shape);
    RUN_TEST(test_address_clear_arity);
    RUN_TEST(test_address_clear_is_the_gated_operation);
    RUN_TEST(test_address_arguments_are_targets);
    RUN_TEST(test_address_set_is_the_gated_operation);
    RUN_TEST(test_config_broadcast_rejection_set);
    RUN_TEST(test_raw_classifier_agrees_with_the_special_policy);
    RUN_TEST(test_raw_classifier_gates_set_short_address_on_every_target);
    RUN_TEST(test_raw_classifier_gates_part_103_addressing);
    RUN_TEST(test_raw_classifier_gates_device_set_short_address);
    RUN_TEST(test_raw_classifier_passes_everything_else);

    RUN_TEST(test_format_status_names_only_the_set_flags);
    RUN_TEST(test_format_status_fits_all_eight_flags);
    RUN_TEST(test_format_gear_version_unpacks_major_and_minor);
    RUN_TEST(test_format_gear_version_prints_older_answers_raw);
    RUN_TEST(test_format_response_matches_the_printed_forms);
    RUN_TEST(test_format_response_reports_malformed);
    RUN_TEST(test_format_response_truncates_within_bounds);

    RUN_TEST(test_print_response_status_decodes_fields);
    RUN_TEST(test_print_response_yes_no);
    RUN_TEST(test_print_response_uint8_and_bitset);
    RUN_TEST(test_print_response_fade_splits_nibbles);
    RUN_TEST(test_print_response_rejects_non_backward_frame);
    RUN_TEST(test_print_tx_and_error_results);
    RUN_TEST(test_print_frame_widths);
    RUN_TEST(test_print_memory_block);
    RUN_TEST(test_buffer_sink_reports_truncation);

    return UNITY_END();
}
