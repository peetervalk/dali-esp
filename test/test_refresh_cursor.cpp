#include "unity.h"
#include "../components/dali/dali_refresh_cursor.h"

void setUp(void) {}
void tearDown(void) {}

void test_cursor_is_initially_inactive(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xA5u;

  TEST_ASSERT_FALSE(dali_refresh_cursor_current(&cursor, 3u, &index));
  TEST_ASSERT_FALSE(dali_refresh_cursor_is_active(&cursor));
  TEST_ASSERT_EQUAL_HEX8(0xA5u, index);
}

void test_request_visits_each_entry_once(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xFFu;

  dali_refresh_cursor_request(&cursor);
  for (uint8_t expected = 0u; expected < 3u; expected++) {
    TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 3u, &index));
    TEST_ASSERT_EQUAL_UINT8(expected, index);
    dali_refresh_cursor_complete(&cursor, 3u, DALI_REFRESH_ADVANCE);
  }
  TEST_ASSERT_FALSE(dali_refresh_cursor_current(&cursor, 3u, &index));
  TEST_ASSERT_FALSE(dali_refresh_cursor_is_active(&cursor));
}

void test_deferred_entry_keeps_same_index(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xFFu;

  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 3u, &index));
  TEST_ASSERT_EQUAL_UINT8(0u, index);

  /* Queue-full/scan pause: do not advance, so the next pump retries index 0. */
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 3u, &index));
  TEST_ASSERT_EQUAL_UINT8(0u, index);

  dali_refresh_cursor_complete(&cursor, 3u, DALI_REFRESH_RETRY);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 3u, &index));
  TEST_ASSERT_EQUAL_UINT8(0u, index);

  dali_refresh_cursor_complete(&cursor, 3u, DALI_REFRESH_ADVANCE);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 3u, &index));
  TEST_ASSERT_EQUAL_UINT8(1u, index);
}

void test_advance_can_skip_ineligible_entries(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xFFu;

  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 4u, &index));
  TEST_ASSERT_EQUAL_UINT8(0u, index);
  dali_refresh_cursor_complete(&cursor, 4u, DALI_REFRESH_ADVANCE);
  dali_refresh_cursor_complete(&cursor, 4u, DALI_REFRESH_ADVANCE);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 4u, &index));
  TEST_ASSERT_EQUAL_UINT8(2u, index);
}

void test_overlapping_requests_coalesce_into_one_rerun(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xFFu;

  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 2u, &index));
  TEST_ASSERT_EQUAL_UINT8(0u, index);
  dali_refresh_cursor_complete(&cursor, 2u, DALI_REFRESH_ADVANCE);

  dali_refresh_cursor_request(&cursor);
  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_TRUE(dali_refresh_cursor_has_pending_request(&cursor));

  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 2u, &index));
  TEST_ASSERT_EQUAL_UINT8(1u, index);
  dali_refresh_cursor_complete(&cursor, 2u, DALI_REFRESH_ADVANCE);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 2u, &index));
  TEST_ASSERT_EQUAL_UINT8(0u, index);
  TEST_ASSERT_FALSE(dali_refresh_cursor_has_pending_request(&cursor));
  dali_refresh_cursor_complete(&cursor, 2u, DALI_REFRESH_ADVANCE);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 2u, &index));
  TEST_ASSERT_EQUAL_UINT8(1u, index);
  dali_refresh_cursor_complete(&cursor, 2u, DALI_REFRESH_ADVANCE);
  TEST_ASSERT_FALSE(dali_refresh_cursor_current(&cursor, 2u, &index));
}

void test_request_after_completion_starts_new_pass(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xFFu;

  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 1u, &index));
  dali_refresh_cursor_complete(&cursor, 1u, DALI_REFRESH_ADVANCE);
  TEST_ASSERT_FALSE(dali_refresh_cursor_is_active(&cursor));

  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 1u, &index));
  TEST_ASSERT_EQUAL_UINT8(0u, index);
}

void test_empty_registry_finishes_request(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xA5u;

  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_FALSE(dali_refresh_cursor_current(&cursor, 0u, &index));
  TEST_ASSERT_FALSE(dali_refresh_cursor_is_active(&cursor));
  TEST_ASSERT_EQUAL_HEX8(0xA5u, index);
}

void test_mixed_retries_and_skips_do_not_drop_or_duplicate_entries(void) {
  DaliRefreshCursor cursor{};
  const bool eligible[6] = {true, false, true, true, false, true};
  uint8_t attempts[6] = {};
  uint8_t accepted[6] = {};
  uint8_t index = 0xFFu;

  dali_refresh_cursor_request(&cursor);
  while (dali_refresh_cursor_current(&cursor, 6u, &index)) {
    if (!eligible[index]) {
      dali_refresh_cursor_complete(&cursor, 6u, DALI_REFRESH_ADVANCE);
      continue;
    }

    attempts[index]++;
    bool first_backpressure =
        (index == 2u || index == 5u) && attempts[index] == 1u;
    if (first_backpressure) {
      dali_refresh_cursor_complete(&cursor, 6u, DALI_REFRESH_RETRY);
    } else {
      accepted[index]++;
      dali_refresh_cursor_complete(&cursor, 6u, DALI_REFRESH_ADVANCE);
    }
  }

  TEST_ASSERT_EQUAL_UINT8(1u, attempts[0]);
  TEST_ASSERT_EQUAL_UINT8(0u, attempts[1]);
  TEST_ASSERT_EQUAL_UINT8(2u, attempts[2]);
  TEST_ASSERT_EQUAL_UINT8(1u, attempts[3]);
  TEST_ASSERT_EQUAL_UINT8(0u, attempts[4]);
  TEST_ASSERT_EQUAL_UINT8(2u, attempts[5]);
  TEST_ASSERT_EQUAL_UINT8(1u, accepted[0]);
  TEST_ASSERT_EQUAL_UINT8(0u, accepted[1]);
  TEST_ASSERT_EQUAL_UINT8(1u, accepted[2]);
  TEST_ASSERT_EQUAL_UINT8(1u, accepted[3]);
  TEST_ASSERT_EQUAL_UINT8(0u, accepted[4]);
  TEST_ASSERT_EQUAL_UINT8(1u, accepted[5]);
}

/* The entries a pass stops at, in order, as bits of a digit string. */
static uint32_t walk(DaliRefreshCursor *cursor, uint8_t count) {
  uint32_t seen = 0u;
  uint8_t index = 0u;
  int last = -1;
  while (dali_refresh_cursor_current(cursor, count, &index)) {
    TEST_ASSERT_LESS_THAN_UINT8(count, index);
    TEST_ASSERT_GREATER_THAN_INT(last, (int)index);
    last = index;
    seen |= (uint32_t)1u << index;
    dali_refresh_cursor_complete(cursor, count, DALI_REFRESH_ADVANCE);
  }
  return seen;
}

void test_a_pass_stops_only_at_what_was_asked_for(void) {
  for (uint8_t count = 0u; count <= 6u; count++) {
    const uint32_t in_range = ((uint32_t)1u << count) - 1u;
    for (uint32_t asked = 0u; asked < 256u; asked++) {
      DaliRefreshCursor cursor{};
      dali_refresh_cursor_request_entries(&cursor, asked);
      TEST_ASSERT_EQUAL_HEX32(asked & in_range, walk(&cursor, count));
      TEST_ASSERT_FALSE(dali_refresh_cursor_is_active(&cursor));
      TEST_ASSERT_FALSE(dali_refresh_cursor_has_pending_request(&cursor));
    }
  }
}

void test_the_last_entry_of_a_full_registry_is_reached(void) {
  DaliRefreshCursor cursor{};
  dali_refresh_cursor_request_entries(&cursor, 0x80000001u);
  TEST_ASSERT_EQUAL_HEX32(0x80000001u, walk(&cursor, DALI_REFRESH_MAX_ENTRIES));
  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, walk(&cursor, DALI_REFRESH_MAX_ENTRIES));
}

void test_requests_before_a_pass_are_joined(void) {
  DaliRefreshCursor cursor{};
  dali_refresh_cursor_request_entries(&cursor, 0x02u);
  dali_refresh_cursor_request_entries(&cursor, 0x08u);
  dali_refresh_cursor_request_entries(&cursor, 0u);
  TEST_ASSERT_EQUAL_HEX32(0x0Au, walk(&cursor, 6u));

  /* A full request is not narrowed by a later one for a few. */
  dali_refresh_cursor_request(&cursor);
  dali_refresh_cursor_request_entries(&cursor, 0x02u);
  TEST_ASSERT_EQUAL_HEX32(0x3Fu, walk(&cursor, 6u));
}

/* A light read early in a pass, then moved again, is read again; the rest of
 * the first pass is not repeated. */
void test_a_request_during_a_pass_runs_after_it_over_its_own_entries(void) {
  DaliRefreshCursor cursor{};
  uint8_t index = 0xFFu;
  uint8_t visits[4] = {};

  dali_refresh_cursor_request(&cursor);
  TEST_ASSERT_TRUE(dali_refresh_cursor_current(&cursor, 4u, &index));
  visits[index]++;
  dali_refresh_cursor_complete(&cursor, 4u, DALI_REFRESH_ADVANCE);

  dali_refresh_cursor_request_entries(&cursor, 0x01u);
  while (dali_refresh_cursor_current(&cursor, 4u, &index)) {
    visits[index]++;
    dali_refresh_cursor_complete(&cursor, 4u, DALI_REFRESH_ADVANCE);
  }
  const uint8_t expected[4] = {2u, 1u, 1u, 1u};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, visits, 4u);
}

int main(void) {
  UNITY_BEGIN();

  RUN_TEST(test_cursor_is_initially_inactive);
  RUN_TEST(test_request_visits_each_entry_once);
  RUN_TEST(test_deferred_entry_keeps_same_index);
  RUN_TEST(test_advance_can_skip_ineligible_entries);
  RUN_TEST(test_overlapping_requests_coalesce_into_one_rerun);
  RUN_TEST(test_request_after_completion_starts_new_pass);
  RUN_TEST(test_empty_registry_finishes_request);
  RUN_TEST(test_mixed_retries_and_skips_do_not_drop_or_duplicate_entries);
  RUN_TEST(test_a_pass_stops_only_at_what_was_asked_for);
  RUN_TEST(test_the_last_entry_of_a_full_registry_is_reached);
  RUN_TEST(test_requests_before_a_pass_are_joined);
  RUN_TEST(test_a_request_during_a_pass_runs_after_it_over_its_own_entries);

  return UNITY_END();
}
