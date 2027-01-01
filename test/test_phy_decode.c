#include "unity.h"
#include "dali_phy.h"
#include "dali_frame.h"

static DaliPhyRxObservation s_observation;
static uint8_t s_observation_count;
static DaliPhyRxObservation s_overflow_observation;
static uint8_t s_overflow_observation_count;

static void capture_observation(const DaliPhyRxObservation *observation,
                                void *ctx)
{
    (void)ctx;
    TEST_ASSERT_NOT_NULL(observation);
    s_observation = *observation;
    s_observation_count++;
    if (observation->result == DALI_ERR_OVERFLOW) {
        s_overflow_observation = *observation;
        s_overflow_observation_count++;
    }
}

void setUp(void)
{
    s_observation = (DaliPhyRxObservation){0};
    s_observation_count = 0u;
    s_overflow_observation = (DaliPhyRxObservation){0};
    s_overflow_observation_count = 0u;
    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_init(0u, 0u));
    dali_phy_set_rx_callback(capture_observation, NULL);
}
void tearDown(void) {}

/* ---------------------------------------------------------------------------
 * Helper: derive edge-interval sequence from a Manchester half-bit buffer.
 *
 * hb[0] is the first half of the start bit (always LOW).
 * The first edge is at index 0 (idle HIGH into start LOW).
 * An edge occurs wherever hb[i] != hb[i-1].
 * Each interval is (number of half-bit periods) × DALI_HALF_BIT_US µs.
 *
 * Returns the number of intervals written to out[], or 0 on overflow.
 * --------------------------------------------------------------------------*/
static uint8_t half_bits_to_intervals(const uint8_t *hb, uint8_t hb_len,
                                       uint32_t *out, uint8_t out_max)
{
    uint8_t n        = 0u;
    uint8_t last_idx = 0u;   /* index of the first edge (leading start edge) */

    for (uint8_t i = 1u; i < hb_len; i++) {
        if (hb[i] != hb[i - 1u]) {
            if (n >= out_max) { return 0u; }
            out[n++] = (uint32_t)(i - last_idx) * (uint32_t)DALI_HALF_BIT_US;
            last_idx = i;
        }
    }
    return n;
}

/* ---------------------------------------------------------------------------
 * Helper: encode → derive intervals → decode → assert match.
 * --------------------------------------------------------------------------*/
static void assert_round_trip(uint32_t data_val, uint8_t bit_length)
{
    DaliFrame enc = { .data = data_val, .bit_length = bit_length };
    uint8_t   hb[64];
    uint32_t  ivs[64];

    uint8_t hb_len = dali_phy_encode_manchester(&enc, hb, (uint8_t)sizeof(hb));
    TEST_ASSERT_NOT_EQUAL_UINT8(0u, hb_len);

    uint8_t n_ivs = half_bits_to_intervals(hb, hb_len, ivs, 64u);
    TEST_ASSERT_NOT_EQUAL_UINT8(0u, n_ivs);

    DaliFrame dec;
    DaliError err = dali_phy_decode_manchester(ivs, n_ivs, &dec);
    TEST_ASSERT_EQUAL_INT(DALI_OK, err);
    TEST_ASSERT_EQUAL_UINT8(bit_length, dec.bit_length);
    TEST_ASSERT_EQUAL_UINT32(data_val, dec.data);
}

void test_decode_lunatone_broadcast_off_capture(void)
{
    const uint32_t ivs[] = {
        379u, 454u, 378u, 455u, 378u, 455u, 379u, 455u,
        378u, 455u, 378u, 455u, 378u, 455u, 378u, 455u,
        378u, 872u, 378u, 455u, 378u, 455u, 378u, 455u,
        378u, 455u, 378u, 455u, 379u, 454u, 379u, 455u,
        378u,
    };
    const uint8_t levels[] = {
        0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u,
        0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u,
        0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u,
        0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u,
        0u, 1u,
    };
    DaliFrame dec;
    DaliError err = dali_phy_decode_manchester_edges(
        ivs, (uint8_t)(sizeof(ivs) / sizeof(ivs[0])),
        levels, (uint8_t)(sizeof(levels) / sizeof(levels[0])),
        &dec);

    TEST_ASSERT_EQUAL_INT(DALI_OK, err);
    TEST_ASSERT_EQUAL_UINT8(16u, dec.bit_length);
    TEST_ASSERT_EQUAL_UINT32(0xFF00u, dec.data);
}

/* ---------------------------------------------------------------------------
 * Argument validation
 * --------------------------------------------------------------------------*/

void test_decode_null_intervals_returns_invalid(void)
{
    DaliFrame f;
    TEST_ASSERT_EQUAL_INT(DALI_ERR_INVALID,
                          dali_phy_decode_manchester(NULL, 4u, &f));
}

void test_decode_null_frame_out_returns_invalid(void)
{
    uint32_t ivs[4] = { 417u, 417u, 417u, 417u };
    TEST_ASSERT_EQUAL_INT(DALI_ERR_INVALID,
                          dali_phy_decode_manchester(ivs, 4u, NULL));
}

void test_decode_zero_count_returns_invalid(void)
{
    uint32_t ivs[4] = { 417u, 417u, 417u, 417u };
    DaliFrame f;
    TEST_ASSERT_EQUAL_INT(DALI_ERR_INVALID,
                          dali_phy_decode_manchester(ivs, 0u, &f));
}

/* ---------------------------------------------------------------------------
 * Malformed input
 * --------------------------------------------------------------------------*/

void test_decode_interval_too_short_returns_malformed(void)
{
    /* 1 µs is far outside both SHORT (312–521) and LONG (625–1041) windows */
    uint32_t ivs[1] = { 1u };
    DaliFrame f;
    TEST_ASSERT_EQUAL_INT(DALI_ERR_MALFORMED,
                          dali_phy_decode_manchester(ivs, 1u, &f));
}

void test_decode_interval_between_windows_returns_malformed(void)
{
    /* 580 µs: too long for SHORT (max 521), too short for LONG (min 625) */
    uint32_t ivs[1] = { 580u };
    DaliFrame f;
    TEST_ASSERT_EQUAL_INT(DALI_ERR_MALFORMED,
                          dali_phy_decode_manchester(ivs, 1u, &f));
}

void test_decode_interval_too_long_returns_malformed(void)
{
    /* 2000 µs: beyond the LONG window maximum (1041 µs) */
    uint32_t ivs[1] = { 2000u };
    DaliFrame f;
    TEST_ASSERT_EQUAL_INT(DALI_ERR_MALFORMED,
                          dali_phy_decode_manchester(ivs, 1u, &f));
}

void test_decode_edges_non_alternating_levels_returns_malformed(void)
{
    /* Two consecutive edges with the same level indicate a physical glitch.
     * This path is unique to dali_phy_decode_manchester_edges() — the wrapper
     * always generates strictly alternating synthetic levels and cannot hit it. */
    uint32_t ivs[]    = { 400u };
    uint8_t  levels[] = { 0u, 0u };   /* both LOW — no real level change */
    DaliFrame f;
    DaliError err = dali_phy_decode_manchester_edges(
        ivs, (uint8_t)(sizeof(ivs) / sizeof(ivs[0])),
        levels, (uint8_t)(sizeof(levels) / sizeof(levels[0])),
        &f);
    TEST_ASSERT_EQUAL_INT(DALI_ERR_MALFORMED, err);
}

void test_frame_like_malformed_edges_emit_timestamped_observation(void)
{
    uint32_t timestamp_us = 100000u;
    uint8_t level = 0u;
    TEST_ASSERT_EQUAL(DALI_OK,
                      dali_phy_test_feed_rx_edge(timestamp_us, level));

    for (uint8_t i = 0u; i < 15u; i++) {
        timestamp_us += i == 5u ? 580u : DALI_HALF_BIT_US;
        level ^= 1u;
        TEST_ASSERT_EQUAL(DALI_OK,
                          dali_phy_test_feed_rx_edge(timestamp_us, level));
    }
    dali_phy_rx_process();

    TEST_ASSERT_EQUAL_UINT8(1u, s_observation_count);
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED, s_observation.result);
    TEST_ASSERT_TRUE(s_observation.has_timestamps);
    TEST_ASSERT_EQUAL_UINT32(100000u, s_observation.first_edge_us);
    TEST_ASSERT_EQUAL_UINT32(timestamp_us & 0xFFFFFFFEu,
                             s_observation.last_edge_us);
    TEST_ASSERT_EQUAL_UINT8(16u, s_observation.edge_count);
}

void test_lone_short_pulse_does_not_emit_rx_observation(void)
{
    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_test_feed_rx_edge(200000u, 0u));
    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_test_feed_rx_edge(200100u, 1u));
    dali_phy_rx_process();

    TEST_ASSERT_EQUAL_UINT8(0u, s_observation_count);
    TEST_ASSERT_EQUAL_UINT32(1u, g_dali_stats.rx_glitch_drops);
}

void test_rx_ring_overflow_emits_task_context_observation(void)
{
    uint32_t timestamp_us = 300000u;
    uint8_t level = 0u;
    for (uint16_t i = 0u; i < DALI_RX_EDGE_BUFFER_SIZE; i++) {
        TEST_ASSERT_EQUAL(DALI_OK,
                          dali_phy_test_feed_rx_edge(timestamp_us, level));
        timestamp_us += 200u;
        level ^= 1u;
    }

    TEST_ASSERT_EQUAL(DALI_ERR_OVERFLOW,
                      dali_phy_test_feed_rx_edge(timestamp_us, level));
    TEST_ASSERT_EQUAL_UINT32(1u, g_dali_stats.rx_overflow);
    dali_phy_rx_process();

    TEST_ASSERT_GREATER_THAN_UINT8(0u, s_observation_count);
    /* The deliberately overlong buffered waveform can also overflow the
     * decoder interval array; at least one observation must be the ring event. */
    TEST_ASSERT_GREATER_THAN_UINT8(0u, s_overflow_observation_count);
    TEST_ASSERT_EQUAL(DALI_ERR_OVERFLOW, s_overflow_observation.result);
    TEST_ASSERT_TRUE(s_overflow_observation.has_timestamps);
    TEST_ASSERT_EQUAL_UINT32(timestamp_us & 0xFFFFFFFEu,
                             s_overflow_observation.first_edge_us);
    TEST_ASSERT_EQUAL_UINT32(s_overflow_observation.first_edge_us,
                             s_overflow_observation.last_edge_us);
}

/* ---------------------------------------------------------------------------
 * The pre-TX check: another master's frame the decoder has not reported
 *
 * dali_phy_tx() declines with DALI_ERR_BUS_ACTIVE while this holds, so the
 * scheduler sees the frame and spaces ours from it, rather than the PHY
 * transmitting about 1.7 ms after it.
 * --------------------------------------------------------------------------*/

/* Sixteen edges a half-bit apart: frame-shaped, whatever it decodes to. */
static uint32_t feed_frame_like_edges(uint32_t first_edge_us)
{
    uint32_t timestamp_us = first_edge_us;
    uint8_t level = 0u;
    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_test_feed_rx_edge(timestamp_us, level));
    for (uint8_t i = 0u; i < 15u; i++) {
        timestamp_us += DALI_HALF_BIT_US;
        level ^= 1u;
        TEST_ASSERT_EQUAL(DALI_OK,
                          dali_phy_test_feed_rx_edge(timestamp_us, level));
    }
    return timestamp_us & 0xFFFFFFFEu;
}

void test_quiet_bus_has_no_unreported_activity(void)
{
    TEST_ASSERT_FALSE(dali_phy_test_rx_activity_unreported(0u));
    TEST_ASSERT_FALSE(dali_phy_test_rx_activity_unreported(123456u));
}

void test_frame_holds_tx_until_the_decoder_reports_it(void)
{
    const uint32_t last_edge_us = feed_frame_like_edges(400000u);

    /* Edges in the ring: the frame is still the PHY's secret. */
    TEST_ASSERT_TRUE(dali_phy_test_rx_activity_unreported(last_edge_us + 1700u));

    dali_phy_rx_process();
    TEST_ASSERT_EQUAL_UINT8(1u, s_observation_count);
    TEST_ASSERT_EQUAL_UINT32(last_edge_us, s_observation.last_edge_us);

    /* Reported: spacing is now the scheduler's, from that observation. */
    TEST_ASSERT_FALSE(dali_phy_test_rx_activity_unreported(last_edge_us + 1700u));
}

void test_unfinished_frame_holds_tx_only_for_the_longest_gap(void)
{
    /* One falling edge and nothing more: a frame the decoder starts and,
     * with no second edge, never finishes. A bus stuck low looks the same. */
    const uint32_t edge_us = 500000u;
    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_test_feed_rx_edge(edge_us, 0u));
    dali_phy_rx_process();
    TEST_ASSERT_EQUAL_UINT8(0u, s_observation_count);

    TEST_ASSERT_TRUE(dali_phy_test_rx_activity_unreported(
        edge_us + DALI_AFTER_FOREIGN_FRAME_GAP_US - 1u));
    /* Past every gap the scheduler could arm, so it no longer matters what
     * the frame was. A stuck bus is then the idle wait's to report. */
    TEST_ASSERT_FALSE(dali_phy_test_rx_activity_unreported(
        edge_us + DALI_AFTER_FOREIGN_FRAME_GAP_US));
}

void test_dropped_glitch_does_not_hold_tx(void)
{
    /* A rising edge with no frame open is a glitch the decoder drops. */
    const uint32_t edge_us = 600000u;
    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_test_feed_rx_edge(edge_us, 1u));
    TEST_ASSERT_TRUE(dali_phy_test_rx_activity_unreported(edge_us + 100u));

    dali_phy_rx_process();
    TEST_ASSERT_EQUAL_UINT32(1u, g_dali_stats.rx_glitch_drops);
    TEST_ASSERT_FALSE(dali_phy_test_rx_activity_unreported(edge_us + 100u));
}

void test_edge_stamped_after_now_counts_as_recent(void)
{
    /* dali_phy_tx() reads the clock, then the ISR's stamp; an edge in
     * between is newer than "now", and must not wrap into an old one. */
    const uint32_t edge_us = 700000u;
    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_test_feed_rx_edge(edge_us, 0u));
    TEST_ASSERT_TRUE(dali_phy_test_rx_activity_unreported(edge_us - 10u));
}

void test_phy_reset_forgets_unreported_activity(void)
{
    const uint32_t last_edge_us = feed_frame_like_edges(800000u);
    TEST_ASSERT_TRUE(dali_phy_test_rx_activity_unreported(last_edge_us));

    TEST_ASSERT_EQUAL(DALI_OK, dali_phy_reset());
    TEST_ASSERT_FALSE(dali_phy_test_rx_activity_unreported(last_edge_us));
}

/* ---------------------------------------------------------------------------
 * The settle window after our own frame
 *
 * Nothing answers a command, so the end of its window stays armed until another
 * master speaks, however long that takes.
 * --------------------------------------------------------------------------*/

#define MINUTES_US(m) ((uint32_t)((uint64_t)(m) * 60000000u))

void test_settle_window_covers_the_echo_and_no_more(void)
{
    const uint32_t done_us  = 5000000u;
    const uint32_t until_us = done_us + DALI_SETTLE_MS * 1000u;

    TEST_ASSERT_TRUE(dali_phy_test_settle_covers(done_us, until_us));
    TEST_ASSERT_TRUE(dali_phy_test_settle_covers(until_us, until_us));
    TEST_ASSERT_FALSE(dali_phy_test_settle_covers(until_us + 2u, until_us));
    /* An edge of the echo whose interrupt ran late is stamped before the end. */
    TEST_ASSERT_TRUE(dali_phy_test_settle_covers(done_us - 270u, until_us));
}

void test_settle_window_stays_shut_however_long_the_bus_was_quiet(void)
{
    const uint32_t until_us = 5000000u;

    /* 1k, 2027-01-01: from 35.8 to 71.6 minutes after a command, and again from
     * 107.4, every press of a wall switch was dropped as our echo. */
    for (uint32_t minute = 1u; minute <= 300u; minute++) {
        TEST_ASSERT_FALSE_MESSAGE(
            dali_phy_test_settle_covers(until_us + MINUTES_US(minute), until_us),
            "a wall switch was taken for our own echo");
    }
}

void test_settle_window_holds_across_the_clock_wrapping(void)
{
    const uint32_t done_us  = 0xFFFFFC18u;   /* 1 ms before the wrap */
    const uint32_t until_us = done_us + DALI_SETTLE_MS * 1000u;

    TEST_ASSERT_TRUE(dali_phy_test_settle_covers(done_us + 500u, until_us));
    TEST_ASSERT_TRUE(dali_phy_test_settle_covers(done_us + 1500u, until_us));
    TEST_ASSERT_FALSE(dali_phy_test_settle_covers(done_us + 2002u, until_us));
}

/* ---------------------------------------------------------------------------
 * The pre-TX idle check, read from the last RX edge instead of polled
 * --------------------------------------------------------------------------*/

void test_idle_bus_with_no_recent_edge_is_ready_at_once(void)
{
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_READY,
                          dali_phy_test_idle_verdict(true, 50000u, true,
                                                     50000u - DALI_BUS_IDLE_GUARD_US));
    /* Nothing ever received: idle since boot. */
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_READY,
                          dali_phy_test_idle_verdict(true, 50000u, false, 0u));
}

void test_idle_bus_with_a_recent_edge_is_polled(void)
{
    /* High now, but inside a frame's high half-bit is high too. */
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_UNKNOWN,
                          dali_phy_test_idle_verdict(true, 50000u, true,
                                                     50000u - DALI_BUS_IDLE_GUARD_US + 1u));
    /* An edge stamped after the clock was read. */
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_UNKNOWN,
                          dali_phy_test_idle_verdict(true, 50000u, true, 50010u));
}

void test_bus_low_past_the_timeout_is_stuck_at_once(void)
{
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_STUCK,
                          dali_phy_test_idle_verdict(false, 90000u, true,
                                                     90000u - DALI_BUS_IDLE_TIMEOUT_US));
    /* Low for less than that is a frame, or a stuck bus not yet shown. */
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_UNKNOWN,
                          dali_phy_test_idle_verdict(false, 90000u, true,
                                                     90000u - DALI_BUS_IDLE_TIMEOUT_US + 1u));
    /* Low with no edge ever recorded: low since before boot. Poll for it. */
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_UNKNOWN,
                          dali_phy_test_idle_verdict(false, 90000u, false, 0u));
}

void test_a_stamp_older_than_half_the_clock_falls_back_to_polling(void)
{
    /* After about 35 quiet minutes the 32-bit age wraps negative. Polling
     * must decide then, never a verdict of stuck. */
    const uint32_t edge_us = 1000u;
    const uint32_t now_us  = edge_us + 0x80000000u + 5u;
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_UNKNOWN,
                          dali_phy_test_idle_verdict(true, now_us, true, edge_us));
    TEST_ASSERT_EQUAL_INT(DALI_PHY_TEST_IDLE_UNKNOWN,
                          dali_phy_test_idle_verdict(false, now_us, true, edge_us));
}

/* ---------------------------------------------------------------------------
 * Round-trip decode tests — 8-bit backward / response frames
 * --------------------------------------------------------------------------*/

void test_decode_8bit_all_zeros(void)        { assert_round_trip(0x00u, 8u); }
void test_decode_8bit_all_ones(void)         { assert_round_trip(0xFFu, 8u); }
void test_decode_8bit_alternating_AA(void)   { assert_round_trip(0xAAu, 8u); }
void test_decode_8bit_alternating_55(void)   { assert_round_trip(0x55u, 8u); }
void test_decode_8bit_response_0xAF(void)    { assert_round_trip(0xAFu, 8u); }

/* ---------------------------------------------------------------------------
 * Round-trip decode tests — 16-bit standard DALI forward frames
 * --------------------------------------------------------------------------*/

void test_decode_16bit_dapc_addr0_lvl128(void)  { assert_round_trip(0x0080u, 16u); }
void test_decode_16bit_query_status_addr5(void) { assert_round_trip(0x0B90u, 16u); }
void test_decode_16bit_broadcast_off(void)      { assert_round_trip(0xFF00u, 16u); }
void test_decode_16bit_all_zeros(void)          { assert_round_trip(0x0000u, 16u); }
void test_decode_16bit_all_ones(void)           { assert_round_trip(0xFFFFu, 16u); }
void test_decode_16bit_alternating_AAAA(void)   { assert_round_trip(0xAAAAu, 16u); }
void test_decode_16bit_alternating_5555(void)   { assert_round_trip(0x5555u, 16u); }

/* ---------------------------------------------------------------------------
 * Round-trip decode tests — 24-bit DALI-2 extended frames
 * --------------------------------------------------------------------------*/

void test_decode_24bit_example(void)          { assert_round_trip(0x123456u, 24u); }
void test_decode_24bit_all_zeros(void)        { assert_round_trip(0x000000u, 24u); }
void test_decode_24bit_all_ones(void)         { assert_round_trip(0xFFFFFFu, 24u); }
void test_decode_24bit_alternating_AA(void)   { assert_round_trip(0xAAAAAAu, 24u); }
void test_decode_24bit_alternating_55(void)   { assert_round_trip(0x555555u, 24u); }

/* ---------------------------------------------------------------------------
 * Main
 * --------------------------------------------------------------------------*/
/* ---------------------------------------------------------------------------
 * The time of an edge from the capture unit's count
 *
 * The unit counts 80 a microsecond, from anywhere. CAP(us) is its count at a time.
 * --------------------------------------------------------------------------*/
#define CAP_START 0xF1234567u
#define CAP(us)   ((uint32_t)(us) * 80u + CAP_START)

static uint32_t late(uint32_t edge_us, uint32_t by_us)
{
    return dali_phy_test_capture_lateness_us(edge_us + by_us, CAP(edge_us));
}

void test_a_prompt_interrupt_is_not_late(void)
{
    dali_phy_test_capture_clock_start(80u);
    TEST_ASSERT_EQUAL_UINT32(0u, late(1000u, 0u));
    TEST_ASSERT_EQUAL_UINT32(0u, late(1417u, 0u));
    TEST_ASSERT_EQUAL_UINT32(0u, late(900000000u, 0u));
}

void test_a_late_interrupt_is_measured(void)
{
    dali_phy_test_capture_clock_start(80u);
    TEST_ASSERT_EQUAL_UINT32(0u, late(1000u, 0u));
    TEST_ASSERT_EQUAL_UINT32(267u, late(1417u, 267u));
    TEST_ASSERT_EQUAL_UINT32(1u, late(1834u, 1u));
    TEST_ASSERT_EQUAL_UINT32(1000u, late(2251u, 1000u));
    TEST_ASSERT_EQUAL_UINT32(0u, late(4000u, 0u));
}

void test_a_first_edge_that_was_late_is_corrected_by_the_next(void)
{
    dali_phy_test_capture_clock_start(80u);
    TEST_ASSERT_EQUAL_UINT32(0u, late(1000u, 200u));   /* cannot be known yet */
    TEST_ASSERT_EQUAL_UINT32(0u, late(1417u, 0u));     /* sooner: this is the constant */
    TEST_ASSERT_EQUAL_UINT32(200u, late(1834u, 200u));
}

void test_lateness_survives_both_clocks_wrapping(void)
{
    /* The count wraps every 53.7 s and the microseconds after 71.6 minutes. */
    dali_phy_test_capture_clock_start(80u);
    TEST_ASSERT_EQUAL_UINT32(0u, late(1000u, 0u));
    TEST_ASSERT_EQUAL_UINT32(120u, late(53687091u, 120u));
    TEST_ASSERT_EQUAL_UINT32(120u, late(0xFFFFFFF0u, 120u));
    TEST_ASSERT_EQUAL_UINT32(0u, late(50u, 0u));
    TEST_ASSERT_EQUAL_UINT32(120u, late(500u, 120u));
}

void test_a_capture_clock_that_jumped_is_learned_again(void)
{
    dali_phy_test_capture_clock_start(80u);
    TEST_ASSERT_EQUAL_UINT32(0u, late(1000u, 0u));
    /* The unit stood still for 5 ms: every edge now looks 5 ms late. */
    TEST_ASSERT_EQUAL_UINT32(0u,
        dali_phy_test_capture_lateness_us(20000u, CAP(15000u)));
    TEST_ASSERT_EQUAL_UINT32(150u,
        dali_phy_test_capture_lateness_us(20417u + 150u, CAP(15417u)));
}

void test_an_unknown_capture_rate_leaves_the_time_alone(void)
{
    dali_phy_test_capture_clock_start(0u);
    TEST_ASSERT_EQUAL_UINT32(0u, dali_phy_test_capture_lateness_us(1000u, 5u));
    TEST_ASSERT_EQUAL_UINT32(0u, dali_phy_test_capture_lateness_us(9000u, 7u));
    TEST_ASSERT_EQUAL_UINT32(0u, dali_phy_test_capture_lateness_us(9400u, 7u));
}

void test_a_first_edge_is_never_late(void)
{
    /* Clocks that start 100 us apart look like an interrupt 100 us late. */
    dali_phy_test_capture_clock_start(80u);
    TEST_ASSERT_EQUAL_UINT32(0u,
        dali_phy_test_capture_lateness_us(5000u, (5000u - 100u) * 80u));
}

/* A reply whose interrupts run up to 0.27 ms late, as at the end of a flash write. */
static DaliError decode_with_late_interrupts(bool corrected, DaliFrame *out)
{
    static const uint16_t by_us[] = { 0u, 3u, 267u, 2u, 90u, 260u, 0u, 180u, 1u, 240u };
    const DaliFrame sent = { .data = 0x83u, .bit_length = 8u };
    uint8_t  hb[DALI_TX_HALF_BIT_BUFFER_SIZE];
    uint32_t iv[DALI_PHY_RXDEBUG_MAX_INTERVALS];
    const uint8_t hb_len = dali_phy_encode_manchester(&sent, hb, sizeof hb);
    const uint8_t n = half_bits_to_intervals(hb, hb_len, iv, DALI_PHY_RXDEBUG_MAX_INTERVALS);
    uint32_t edge_us = 700000u, last_us = 0u;

    dali_phy_test_capture_clock_start(80u);
    (void)late(1000u, 0u);
    for (uint8_t i = 0u; i <= n; i++) {
        const uint32_t now_us = edge_us + by_us[i % 10u];
        const uint32_t us = corrected
            ? now_us - dali_phy_test_capture_lateness_us(now_us, CAP(edge_us)) : now_us;
        const uint32_t next = i < n ? iv[i] : 0u;
        if (i > 0u) {
            iv[i - 1u] = us - last_us;
        }
        last_us = us;
        edge_us += next;
    }
    return dali_phy_decode_manchester(iv, n, out);
}

void test_a_frame_with_late_interrupts_decodes(void)
{
    DaliFrame frame = {0};
    TEST_ASSERT_EQUAL(DALI_ERR_MALFORMED, decode_with_late_interrupts(false, &frame));
    TEST_ASSERT_EQUAL(DALI_OK, decode_with_late_interrupts(true, &frame));
    TEST_ASSERT_EQUAL_UINT32(0x83u, frame.data);
    TEST_ASSERT_EQUAL_UINT8(8u, frame.bit_length);
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_decode_null_intervals_returns_invalid);
    RUN_TEST(test_decode_null_frame_out_returns_invalid);
    RUN_TEST(test_decode_zero_count_returns_invalid);
    RUN_TEST(test_decode_interval_too_short_returns_malformed);
    RUN_TEST(test_decode_interval_between_windows_returns_malformed);
    RUN_TEST(test_decode_interval_too_long_returns_malformed);
    RUN_TEST(test_decode_edges_non_alternating_levels_returns_malformed);
    RUN_TEST(test_frame_like_malformed_edges_emit_timestamped_observation);
    RUN_TEST(test_lone_short_pulse_does_not_emit_rx_observation);
    RUN_TEST(test_rx_ring_overflow_emits_task_context_observation);
    RUN_TEST(test_quiet_bus_has_no_unreported_activity);
    RUN_TEST(test_frame_holds_tx_until_the_decoder_reports_it);
    RUN_TEST(test_unfinished_frame_holds_tx_only_for_the_longest_gap);
    RUN_TEST(test_dropped_glitch_does_not_hold_tx);
    RUN_TEST(test_edge_stamped_after_now_counts_as_recent);
    RUN_TEST(test_phy_reset_forgets_unreported_activity);
    RUN_TEST(test_settle_window_covers_the_echo_and_no_more);
    RUN_TEST(test_settle_window_stays_shut_however_long_the_bus_was_quiet);
    RUN_TEST(test_settle_window_holds_across_the_clock_wrapping);
    RUN_TEST(test_idle_bus_with_no_recent_edge_is_ready_at_once);
    RUN_TEST(test_idle_bus_with_a_recent_edge_is_polled);
    RUN_TEST(test_bus_low_past_the_timeout_is_stuck_at_once);
    RUN_TEST(test_a_stamp_older_than_half_the_clock_falls_back_to_polling);
    RUN_TEST(test_decode_lunatone_broadcast_off_capture);

    RUN_TEST(test_a_prompt_interrupt_is_not_late);
    RUN_TEST(test_a_late_interrupt_is_measured);
    RUN_TEST(test_a_first_edge_that_was_late_is_corrected_by_the_next);
    RUN_TEST(test_lateness_survives_both_clocks_wrapping);
    RUN_TEST(test_a_capture_clock_that_jumped_is_learned_again);
    RUN_TEST(test_an_unknown_capture_rate_leaves_the_time_alone);
    RUN_TEST(test_a_first_edge_is_never_late);
    RUN_TEST(test_a_frame_with_late_interrupts_decodes);

    RUN_TEST(test_decode_8bit_all_zeros);
    RUN_TEST(test_decode_8bit_all_ones);
    RUN_TEST(test_decode_8bit_alternating_AA);
    RUN_TEST(test_decode_8bit_alternating_55);
    RUN_TEST(test_decode_8bit_response_0xAF);

    RUN_TEST(test_decode_16bit_dapc_addr0_lvl128);
    RUN_TEST(test_decode_16bit_query_status_addr5);
    RUN_TEST(test_decode_16bit_broadcast_off);
    RUN_TEST(test_decode_16bit_all_zeros);
    RUN_TEST(test_decode_16bit_all_ones);
    RUN_TEST(test_decode_16bit_alternating_AAAA);
    RUN_TEST(test_decode_16bit_alternating_5555);

    RUN_TEST(test_decode_24bit_example);
    RUN_TEST(test_decode_24bit_all_zeros);
    RUN_TEST(test_decode_24bit_all_ones);
    RUN_TEST(test_decode_24bit_alternating_AA);
    RUN_TEST(test_decode_24bit_alternating_55);

    return UNITY_END();
}
