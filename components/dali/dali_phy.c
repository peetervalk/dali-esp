#include "dali_phy.h"
#include "dali_ringbuf.h"

#ifndef DALI_HOST_BUILD
#include "esp_attr.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
/*
 * Where RX edges come from.
 *
 * An MCPWM capture channel, on a chip that has one. Its interrupt belongs to
 * that peripheral, so it can be made cache-safe by itself and keeps running
 * while the flash is written. Without the option it would be masked then, and
 * no better than the GPIO interrupt.
 *
 * Otherwise the GPIO ISR service, which every GPIO interrupt in the firmware
 * shares and which is therefore masked during a flash write.
 */
#if SOC_MCPWM_SUPPORTED && CONFIG_MCPWM_ISR_CACHE_SAFE
#define DALI_PHY_HAS_CAPTURE 1
#include "driver/mcpwm_cap.h"
#else
#define DALI_PHY_HAS_CAPTURE 0
#if SOC_MCPWM_SUPPORTED
#warning "CONFIG_MCPWM_ISR_CACHE_SAFE is off: DALI frames that arrive during a flash write will be lost"
#endif
#endif
#else
#define IRAM_ATTR
/* Stub out ESP-IDF logging for host builds */
#define ESP_LOGE(tag, fmt, ...) ((void)(tag))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag))
#define ESP_LOGD(tag, fmt, ...) ((void)(tag))
#define ESP_LOGV(tag, fmt, ...) ((void)(tag))
#endif

#include <string.h>
#include <inttypes.h>

static const char *TAG = "DALI-PHY";

_Static_assert((DALI_RX_EDGE_BUFFER_SIZE & (DALI_RX_EDGE_BUFFER_SIZE - 1u)) == 0u,
               "DALI_RX_EDGE_BUFFER_SIZE must be a power of two");
_Static_assert(DALI_TX_HALF_BIT_BUFFER_SIZE >= ((1u + DALI_MAX_FRAME_BITS + 2u) * 2u),
               "DALI_TX_HALF_BIT_BUFFER_SIZE must hold the largest encoded frame");

/* ---------------------------------------------------------------------------
 * Global stats (declared extern in dali_frame.h)
 * --------------------------------------------------------------------------*/
dali_stats_t g_dali_stats;

/* ---------------------------------------------------------------------------
 * RX ring buffer storage
 * Each entry packs a 32-bit wrapping timestamp at 2 us resolution in bits
 * [31:1], with bit[0] holding the edge level.
 * --------------------------------------------------------------------------*/
static uint32_t s_rx_edge_buf[DALI_RX_EDGE_BUFFER_SIZE];
static DaliRingBuf s_rx_rb;

/* ---------------------------------------------------------------------------
 * RX frame accumulation state (task context only — never touched from ISR)
 *
 * Intervals between consecutive RX edges, in microseconds.
 * Max: 1 start + 24 data bits Manchester-encoded = up to ~54 edge intervals.
 * --------------------------------------------------------------------------*/
#define RX_FRAME_GAP_MIN_US ((DALI_BIT_US * 3u) / 2u)
#define RX_FULL_BIT_MAX_US  ((DALI_BIT_US * 5u) / 4u)
#define RX_GLITCH_MIN_US    150u
_Static_assert(RX_FRAME_GAP_MIN_US > RX_FULL_BIT_MAX_US,
               "RX frame gap must be wider than a legal full-bit interval");

static uint32_t s_rx_intervals[DALI_PHY_RXDEBUG_MAX_INTERVALS];
static uint8_t  s_rx_edge_levels[DALI_PHY_RXDEBUG_MAX_EDGES];
static uint8_t  s_rx_interval_count;
static uint8_t  s_rx_edge_count;
static uint8_t  s_rx_last_edge_level;
static uint32_t s_rx_first_edge_ts_us;
static uint32_t s_rx_last_edge_ts_us;
static bool     s_rx_in_frame;           /* currently accumulating edges */

static DaliPhyRxDebugSnapshot s_rx_debug_snapshot;

/* ---------------------------------------------------------------------------
 * TX half-bit buffer: one byte per half-bit (1 = HIGH, 0 = LOW)
 * Max frame: 1 start + 24 data + 2 stop = 27 bits → 54 half-bits
 * --------------------------------------------------------------------------*/
static uint8_t  s_tx_half_bits[DALI_TX_HALF_BIT_BUFFER_SIZE];
static uint8_t  s_tx_total_half_bits;
static uint8_t  s_tx_half_bit_idx;
/* Index of the first stop half-bit: the moment it goes out, the last data bit
 * has ended. dali_phy_encode_manchester() always appends four. */
static uint8_t  s_tx_first_stop_half_bit;

/* ---------------------------------------------------------------------------
 * TX state machine
 * --------------------------------------------------------------------------*/
static volatile DaliPhyTxState s_tx_state;
static volatile uint8_t        s_tx_tick_count; /* counts 0..3 per half-bit  */

#define RX_TS_VALUE_MASK 0xFFFFFFFEu
#define RX_TS_HALF_RANGE 0x80000000u

static volatile uint8_t  s_rx_settle_suppression_active;
static volatile uint32_t s_rx_suppress_until_us;
static volatile uint32_t s_rx_ring_overflow_ts_us;
static volatile uint32_t s_rx_ring_overflow_generation;
static uint32_t          s_rx_ring_overflow_seen;
static volatile uint8_t  s_last_tx_end_valid;
static volatile uint32_t s_last_tx_end_us;
/* Stamped by the TX ISR at the frame end of the transmission in progress, and
 * published as s_last_tx_end_us only once that transmission completes. */
static volatile uint32_t s_tx_frame_end_us;
/* The RX ISR's last accepted edge: past both suppressions, so never our own
 * frame. Read by dali_phy_tx() to tell whether a frame is still being
 * received; see rx_activity_unreported(). Stamp first, flag second. */
static volatile uint32_t s_rx_last_isr_edge_us;
static volatile uint8_t  s_rx_last_isr_edge_valid;

/* Task to notify when TX completes */
#ifndef DALI_HOST_BUILD
static TaskHandle_t s_tx_notify_task;
#endif

/* ---------------------------------------------------------------------------
 * RX callback
 * --------------------------------------------------------------------------*/
static DaliPhyRxCallback s_rx_callback;
static void             *s_rx_callback_ctx;

/* ---------------------------------------------------------------------------
 * GPIO configuration
 * --------------------------------------------------------------------------*/
static uint8_t s_tx_gpio;
static uint8_t s_rx_gpio;

/* ---------------------------------------------------------------------------
 * GPTIMER handle
 * --------------------------------------------------------------------------*/
#ifndef DALI_HOST_BUILD
static gptimer_handle_t s_gptimer;

/* ---- Diagnostic only; not for dev or main. ------------------------------ *
 * Index 0: no test write going on. Index 1: inside one. */
typedef struct { uint32_t n, over[6], max; } DiagHist;
typedef struct {
    uint32_t seq, data, end_us, w_start_us, w_end_us;
    uint16_t dev_max, late_max, done_to_idle_10us;
    uint8_t  bits, echo, in_done, after, decoded, garbled, overlap;
} DiagTx;
#define DIAG_RING 220u
static const uint32_t s_diag_us[6] = { 20u, 50u, 104u, 208u, 416u, 1000u };
static const uint32_t s_diag_ms[6] = { 1000u, 2000u, 3500u, 5000u, 10000u, 20000u };
static DRAM_ATTR volatile DiagHist s_diag_rx[2], s_diag_txd[2], s_diag_done[2], s_diag_loop[2];
static volatile uint32_t s_diag_merged[2], s_diag_in_done, s_diag_cut;
static volatile uint32_t s_diag_base, s_diag_base_ok, s_diag_last_pin;
static volatile uint32_t s_diag_last_half_us, s_diag_done_us, s_diag_proc_us;
static volatile DiagTx   s_diag_cur;
static DiagTx            s_diag_ring[DIAG_RING];
static uint32_t          s_diag_ring_n, s_diag_ring_lost, s_diag_seq;
static volatile uint32_t s_diag_writing, s_diag_w_start_us, s_diag_w_end_us, s_diag_w_count;
static volatile uint32_t s_diag_w_ok, s_diag_w_bad, s_diag_w_max_us;
static uint32_t          s_diag_w_at_tx;
/* Bit 0: the echo window ends with the frame. Bit 1: an edge gets the capture
 * unit's time. Both: as fix-1k is. Neither: as 58a71c7 was. */
static volatile uint32_t s_diag_fix = 3u;
volatile uint32_t        g_dali_diag_flash_want;

static inline __attribute__((always_inline)) void diag_add(volatile DiagHist *h, uint32_t v,
                                                           uint32_t a, uint32_t b, uint32_t c,
                                                           uint32_t d, uint32_t e, uint32_t f)
{
    h->n++;
    if (v > a) h->over[0]++;
    if (v > b) h->over[1]++;
    if (v > c) h->over[2]++;
    if (v > d) h->over[3]++;
    if (v > e) h->over[4]++;
    if (v > f) h->over[5]++;
    if (v > h->max) h->max = v;
}
#define DIAG_US(h, v) diag_add((h), (v), 20u, 50u, 104u, 208u, 416u, 1000u)
#define DIAG_MS(h, v) diag_add((h), (v), 1000u, 2000u, 3500u, 5000u, 10000u, 20000u)
/* ------------------------------------------------------------------------- */

/* Set while dali_phy_reset() clears what the RX ISR writes. */
static volatile uint8_t s_rx_paused;
/* Which of the two sources above dali_phy_init() ended up with. */
static bool             s_rx_by_capture;
#if DALI_PHY_HAS_CAPTURE
static mcpwm_cap_timer_handle_t   s_rx_cap_timer;
static mcpwm_cap_channel_handle_t s_rx_cap_channel;
#endif

/*
 * MikroE DALI 2 Click optocoupler polarity:
 *   - TX GPIO high turns the transmit optocoupler on and drives the DALI bus low.
 *   - RX GPIO is pulled low when the receive optocoupler reports DALI bus high.
 *
 * The PHY internals use logical DALI bus level: 1 = idle/high, 0 = active/low.
 */
static uint8_t IRAM_ATTR tx_pin_level_for_bus_level(uint8_t bus_level)
{
    return bus_level == 0u ? 1u : 0u;
}

static uint8_t IRAM_ATTR rx_bus_level_from_pin(void)
{
    return gpio_get_level(s_rx_gpio) == 0 ? 1u : 0u;
}
#endif

/* ---------------------------------------------------------------------------
 * ISR guard: detect re-entry (overrun)
 * --------------------------------------------------------------------------*/
static volatile uint8_t s_isr_active;

#ifndef DALI_HOST_BUILD
static portMUX_TYPE s_rx_debug_mux = portMUX_INITIALIZER_UNLOCKED;
#define RX_DEBUG_ENTER() taskENTER_CRITICAL(&s_rx_debug_mux)
#define RX_DEBUG_EXIT()  taskEXIT_CRITICAL(&s_rx_debug_mux)
#else
#define RX_DEBUG_ENTER() ((void)0)
#define RX_DEBUG_EXIT()  ((void)0)
#endif

/*
 * Whether the bus has been idle long enough to transmit, read from the RX
 * ISR's last edge rather than polled for. Pure, so the host can test it.
 *
 * The pre-TX idle check used to busy-wait DALI_BUS_IDLE_GUARD_US before every
 * frame, 1.67 ms on the core ESPHome's loop also runs on. Nearly always it only
 * confirmed what the stamp already says. The ISR stamps every edge past its
 * suppressions, and those cover only our own frame and the 2 ms after it.
 * The scheduler never sends within 22 Te of our own frame, so by then any
 * other frame on the wire has stamped an edge, at least one per bit period.
 * Level high and no stamp for the guard period therefore means idle.
 *
 * READY:   high now, and no edge in the guard period, or none ever recorded.
 * STUCK:   low now, and the last edge, the one that took it low, was longer
 *          ago than any frame can hold the line low.
 * UNKNOWN: anything else. The caller polls, as before. That also covers a
 *          stamp too old to compare: the 32-bit clock wraps, so after about
 *          35 quiet minutes the age reads as negative.
 *
 * A flash write is no hole here. A capture interrupt runs through it. A GPIO
 * one is masked, but stays pending, and fires with a fresh stamp before the
 * task can ask.
 */
typedef enum {
    PHY_IDLE_UNKNOWN = 0,
    PHY_IDLE_READY,
    PHY_IDLE_STUCK,
} PhyIdleVerdict;

static PhyIdleVerdict phy_idle_verdict(bool     level_idle,
                                       uint32_t now_us,
                                       bool     edge_valid,
                                       uint32_t edge_us)
{
    if (!edge_valid) {
        return level_idle ? PHY_IDLE_READY : PHY_IDLE_UNKNOWN;
    }
    /* Signed: an edge stamped after now_us was taken is as recent as it gets. */
    const int32_t age_us = (int32_t)(now_us - edge_us);
    if (age_us < 0) {
        return PHY_IDLE_UNKNOWN;
    }
    if (level_idle) {
        return (uint32_t)age_us >= DALI_BUS_IDLE_GUARD_US ? PHY_IDLE_READY
                                                          : PHY_IDLE_UNKNOWN;
    }
    return (uint32_t)age_us >= DALI_BUS_IDLE_TIMEOUT_US ? PHY_IDLE_STUCK
                                                        : PHY_IDLE_UNKNOWN;
}

#if defined(DALI_HOST_BUILD) || DALI_PHY_HAS_CAPTURE
/*
 * How long ago the capture unit saw an edge that its interrupt reports only now.
 *
 * Interrupts are held off for a moment when a flash write ends, by up to 0.27 ms
 * as measured on an ESP32. Stamped with the time of the interrupt, an edge that
 * late garbles its frame. The capture unit latches its own count at the edge, so
 * that is the time to use, but its counter starts anywhere.
 *
 * Both clocks come from one crystal, so they differ by a constant. No interrupt
 * comes before its edge, so the constant is the smallest difference seen, and
 * whatever an edge is above it is how late its interrupt ran. A difference below
 * the constant, or too far above it to be a late interrupt, replaces it: a
 * constant learned from a late edge corrects itself at the next prompt one.
 *
 * All of it wraps, harmlessly: the constant is a difference modulo 2^32 counts.
 */
#define RX_CAPTURE_LATE_MAX_US 1000u

static uint32_t s_rx_cap_ticks_per_us;   /* 0: unknown, so take now as the time */
static uint32_t s_rx_cap_offset;
static uint8_t  s_rx_cap_offset_known;

static void rx_capture_clock_start(uint32_t ticks_per_us)
{
    s_rx_cap_ticks_per_us = ticks_per_us;
    s_rx_cap_offset       = 0u;
    s_rx_cap_offset_known = 0u;
}

static uint32_t IRAM_ATTR rx_capture_lateness_us(uint32_t now_us, uint32_t cap_value)
{
    if (s_rx_cap_ticks_per_us == 0u) {
        return 0u;
    }
    const uint32_t offset = now_us * s_rx_cap_ticks_per_us - cap_value;
    /* Unsigned, so an offset below the constant is a large number too. */
    const uint32_t above = offset - s_rx_cap_offset;
    if (s_rx_cap_offset_known == 0u ||
        above > RX_CAPTURE_LATE_MAX_US * s_rx_cap_ticks_per_us) {
        s_rx_cap_offset       = offset;
        s_rx_cap_offset_known = 1u;
        return 0u;
    }
    return above / s_rx_cap_ticks_per_us;
}
#endif

#ifndef DALI_HOST_BUILD
static bool IRAM_ATTR rx_ts_not_after(uint32_t now_us, uint32_t deadline_us)
{
    return (deadline_us - now_us) < RX_TS_HALF_RANGE;
}

static bool IRAM_ATTR rx_settle_suppression_active(uint32_t now_us)
{
    if (!s_rx_settle_suppression_active) {
        return false;
    }

    if (rx_ts_not_after(now_us, s_rx_suppress_until_us)) {
        return true;
    }

    s_rx_settle_suppression_active = 0u;
    return false;
}

/*
 * Is what the RX interrupt sees our own frame going out?
 *
 * Until the TX ISR sets DONE, and no longer: it has armed the settle window by
 * then, which covers what is left of the echo. The state goes back to IDLE only
 * when the DALI task runs, and a flash write can hold that task past the start of
 * the reply, which this then took for an echo and dropped.
 */
static bool IRAM_ATTR tx_rx_suppression_active(void)
{
    if ((s_diag_fix & 1u) == 0u) {
        return s_tx_state != DALI_PHY_TX_IDLE;
    }
    return s_tx_state == DALI_PHY_TX_BUSY;
}

static DaliError wait_for_bus_idle_before_tx(void)
{
    int64_t start_us      = esp_timer_get_time();
    int64_t deadline_us   = start_us + (int64_t)DALI_BUS_IDLE_TIMEOUT_US;
    int64_t idle_since_us = -1;

    while (esp_timer_get_time() < deadline_us) {
        int64_t now_us = esp_timer_get_time();
        uint8_t level = rx_bus_level_from_pin();

        /* The stamp is read after the clock, so an edge in between reads as
         * newer than now and the verdict falls back to polling. */
        const bool     edge_valid = s_rx_last_isr_edge_valid != 0u;
        const uint32_t edge_us    = s_rx_last_isr_edge_us;
        const PhyIdleVerdict verdict =
            phy_idle_verdict(level != 0u, (uint32_t)now_us, edge_valid, edge_us);
        if (verdict == PHY_IDLE_READY) {
            return DALI_OK;
        }
        if (verdict == PHY_IDLE_STUCK) {
            break;
        }

        if (level != 0u) {
            if (idle_since_us < 0) {
                idle_since_us = now_us;
            }
            if ((now_us - idle_since_us) >= (int64_t)DALI_BUS_IDLE_GUARD_US) {
                return DALI_OK;
            }
        } else {
            idle_since_us = -1;
        }

        esp_rom_delay_us(50u);
    }

    g_dali_stats.bus_idle_failures++;
    return DALI_ERR_BUS_STUCK;
}
#endif

static void rx_debug_clear(void)
{
    DaliPhyRxDebugSnapshot empty = {0};

    RX_DEBUG_ENTER();
    s_rx_debug_snapshot = empty;
    RX_DEBUG_EXIT();
}

static void rx_debug_store(DaliError error)
{
    DaliPhyRxDebugSnapshot snapshot = {
        .valid          = true,
        .error          = error,
        .interval_count = s_rx_interval_count,
        .edge_count     = s_rx_edge_count,
    };

    if (snapshot.interval_count > DALI_PHY_RXDEBUG_MAX_INTERVALS) {
        snapshot.interval_count = DALI_PHY_RXDEBUG_MAX_INTERVALS;
    }
    if (snapshot.edge_count > DALI_PHY_RXDEBUG_MAX_EDGES) {
        snapshot.edge_count = DALI_PHY_RXDEBUG_MAX_EDGES;
    }

    memcpy(snapshot.intervals_us,
           s_rx_intervals,
           (size_t)snapshot.interval_count * sizeof(snapshot.intervals_us[0]));
    memcpy(snapshot.edge_levels,
           s_rx_edge_levels,
           (size_t)snapshot.edge_count * sizeof(snapshot.edge_levels[0]));

    RX_DEBUG_ENTER();
    s_rx_debug_snapshot = snapshot;
    RX_DEBUG_EXIT();
}

static void rx_emit_observation(DaliError result, const DaliFrame *frame)
{
    if (s_rx_callback == NULL) {
        return;
    }

    DaliPhyRxObservation observation = {
        .result          = result,
        .frame           = frame != NULL ? *frame : (DaliFrame){0u, 0u},
        .first_edge_us   = s_rx_first_edge_ts_us,
        .last_edge_us    = s_rx_last_edge_ts_us,
        .edge_count      = s_rx_edge_count,
        .has_timestamps  = true,
    };
    s_rx_callback(&observation, s_rx_callback_ctx);
}

static void complete_rx_frame(void)
{
    if (!s_rx_in_frame || s_rx_interval_count == 0u) {
        s_rx_in_frame       = false;
        s_rx_interval_count = 0u;
        s_rx_edge_count     = 0u;
        s_rx_last_edge_level = 0u;
        return;
    }

    DaliFrame frame;
    DaliError err = dali_phy_decode_manchester_edges(
        s_rx_intervals, s_rx_interval_count,
        s_rx_edge_levels, s_rx_edge_count, &frame);
#ifndef DALI_HOST_BUILD
    if (err == DALI_OK) s_diag_cur.decoded++; else s_diag_cur.garbled++;
#endif
    if (err == DALI_OK) {
        ESP_LOGD(TAG, "RX frame: 0x%"PRIx32" (%u bits)",
                 frame.data, (unsigned)frame.bit_length);
        rx_emit_observation(DALI_OK, &frame);
    } else {
        rx_debug_store(err);
        g_dali_stats.malformed_frames++;
        rx_emit_observation(err, NULL);
        ESP_LOGD(TAG, "RX decode error %d (%u intervals)",
                 (int)err, (unsigned)s_rx_interval_count);
    }

    s_rx_in_frame       = false;
    s_rx_interval_count = 0u;
    s_rx_edge_count     = 0u;
    s_rx_last_edge_level = 0u;
}

/*
 * Is another master's frame still being received, or received but not yet
 * reported? Task context, on the task that runs dali_phy_rx_process().
 *
 * The scheduler spaces our next frame from every RX observation it is handed.
 * It is handed one only after the decoder has seen RX_FRAME_GAP_MIN_US of
 * silence, so it cannot see a frame still on the wire, or one that ended just
 * before its pass. Before this check, dali_phy_tx() waited such a frame out and
 * transmitted DALI_BUS_IDLE_GUARD_US after it, about 1.7 ms later. That is too
 * soon for the device that sent the frame to see our start bit.
 *
 * Pending means edges still in the ring, or a frame the decoder has started
 * and not finished. Neither counts once the newest edge is older than the
 * longest gap the scheduler could arm for it. So a lone edge the decoder never
 * completes cannot hold transmission longer than that, and neither can a stuck
 * bus; the idle wait reports the stuck bus, as before.
 */
static bool rx_activity_unreported(uint32_t now_us)
{
    if (!s_rx_last_isr_edge_valid) {
        return false;
    }
    if (!s_rx_in_frame && dali_rb_empty(&s_rx_rb)) {
        return false;
    }
    /* Signed: an edge stamped after now_us was taken is as recent as it gets. */
    int32_t age_us = (int32_t)(now_us - s_rx_last_isr_edge_us);
    return age_us < (int32_t)DALI_AFTER_FOREIGN_FRAME_GAP_US;
}

/* ===========================================================================
 * Manchester encode / decode — host-portable, no hardware calls
 * =========================================================================*/

uint8_t dali_phy_encode_manchester(const DaliFrame *frame,
                                   uint8_t *out_buf,
                                   uint8_t  out_buf_len)
{
    if (frame == NULL || out_buf == NULL || frame->bit_length == 0u) {
        return 0u;
    }

    /* start + data bits + 2 stop bits, each 2 half-bits */
    uint8_t total = (uint8_t)((1u + frame->bit_length + 2u) * 2u);
    if (total > out_buf_len) {
        return 0u;
    }

    uint8_t idx = 0u;

    /* Start bit: LOW then HIGH */
    out_buf[idx++] = 0u;
    out_buf[idx++] = 1u;

    /* Data bits, MSB first */
    for (uint8_t bit = frame->bit_length; bit > 0u; bit--) {
        uint8_t b = (uint8_t)((frame->data >> (bit - 1u)) & 0x01u);
        if (b) {
            out_buf[idx++] = 0u; /* LOW  first half */
            out_buf[idx++] = 1u; /* HIGH second half */
        } else {
            out_buf[idx++] = 1u; /* HIGH first half */
            out_buf[idx++] = 0u; /* LOW  second half */
        }
    }

    /* Two stop bits: both halves HIGH */
    out_buf[idx++] = 1u;
    out_buf[idx++] = 1u;
    out_buf[idx++] = 1u;
    out_buf[idx++] = 1u;

    return idx;
}

static DaliError decode_half_bits(const uint8_t *half_bits,
                                  uint8_t half_bit_count,
                                  DaliFrame *frame_out)
{
    static const uint8_t frame_lengths[] = {
        DALI_BACKWARD_FRAME_BITS,
        DALI_FORWARD_FRAME_BITS,
        DALI_EXTENDED_FRAME_BITS,
    };

    if (half_bits == NULL || frame_out == NULL) {
        return DALI_ERR_INVALID;
    }

    if (half_bit_count < (uint8_t)((1u + DALI_BACKWARD_FRAME_BITS) * 2u) ||
        half_bits[0] != 0u || half_bits[1] != 1u) {
        return DALI_ERR_MALFORMED;
    }

    for (uint8_t len_i = 0u;
         len_i < (uint8_t)(sizeof(frame_lengths) / sizeof(frame_lengths[0]));
         len_i++) {
        uint8_t bit_length = frame_lengths[len_i];
        uint8_t needed = (uint8_t)((1u + bit_length) * 2u);
        uint8_t max_with_stops = (uint8_t)(needed + 4u);

        if (half_bit_count < needed || half_bit_count > max_with_stops) {
            continue;
        }

        uint32_t data = 0u;
        uint8_t hb = 2u; /* first data bit after the start-bit pair */
        for (uint8_t bit = 0u; bit < bit_length; bit++, hb = (uint8_t)(hb + 2u)) {
            uint8_t first  = half_bits[hb];
            uint8_t second = half_bits[hb + 1u];
            uint8_t value;

            if (first == 0u && second == 1u) {
                value = 1u;
            } else if (first == 1u && second == 0u) {
                value = 0u;
            } else {
                return DALI_ERR_MALFORMED;
            }

            data = (data << 1u) | value;
        }

        for (uint8_t stop = needed; stop < half_bit_count; stop++) {
            if (half_bits[stop] != 1u) {
                return DALI_ERR_MALFORMED;
            }
        }

        frame_out->data       = data;
        frame_out->bit_length = bit_length;
        return DALI_OK;
    }

    return DALI_ERR_MALFORMED;
}

DaliError dali_phy_decode_manchester_edges(const uint32_t *intervals,
                                           uint8_t         num_intervals,
                                           const uint8_t  *edge_levels,
                                           uint8_t         edge_count,
                                           DaliFrame      *frame_out)
{
    if (intervals == NULL || edge_levels == NULL || frame_out == NULL ||
        num_intervals == 0u || edge_count != (uint8_t)(num_intervals + 1u)) {
        return DALI_ERR_INVALID;
    }

    if (num_intervals > DALI_PHY_RXDEBUG_MAX_INTERVALS) {
        return DALI_ERR_MALFORMED;
    }

    /* Tolerance: ±25% of nominal half-bit period (IEC 62386 Annex A) */
    const uint32_t half_min = (DALI_HALF_BIT_US * 3u) / 4u;  /* 312 µs */
    const uint32_t half_max = (DALI_HALF_BIT_US * 5u) / 4u;  /* 521 µs */
    const uint32_t full_min = (DALI_BIT_US      * 3u) / 4u;  /* 625 µs */
    const uint32_t full_max = (DALI_BIT_US      * 5u) / 4u;  /* 1041 µs*/

    uint8_t half_bits[(1u + DALI_MAX_FRAME_BITS + 2u) * 2u];
    uint8_t half_count = 0u;

    if (edge_levels[0] > 1u) {
        return DALI_ERR_MALFORMED;
    }
    half_bits[half_count++] = edge_levels[0];

    for (uint8_t i = 0u; i < num_intervals; i++) {
        uint32_t iv       = intervals[i];
        uint8_t  is_short = (iv >= half_min && iv <= half_max) ? 1u : 0u;
        uint8_t  is_long  = (iv >= full_min && iv <= full_max) ? 1u : 0u;
        uint8_t  next_level = edge_levels[i + 1u];

        if ((!is_short && !is_long) || next_level > 1u ||
            next_level == half_bits[half_count - 1u]) {
            return DALI_ERR_MALFORMED;
        }

        if (is_long) {
            if (half_count >= (uint8_t)sizeof(half_bits)) {
                return DALI_ERR_MALFORMED;
            }
            half_bits[half_count] = half_bits[half_count - 1u];
            half_count++;
        }

        if (half_count >= (uint8_t)sizeof(half_bits)) {
            return DALI_ERR_MALFORMED;
        }
        half_bits[half_count++] = next_level;
    }

    return decode_half_bits(half_bits, half_count, frame_out);
}

DaliError dali_phy_decode_manchester(const uint32_t *intervals,
                                     uint8_t         num_intervals,
                                     DaliFrame       *frame_out)
{
    if (intervals == NULL || frame_out == NULL || num_intervals == 0u) {
        return DALI_ERR_INVALID;
    }
    if (num_intervals > DALI_PHY_RXDEBUG_MAX_INTERVALS) {
        return DALI_ERR_MALFORMED;
    }

    uint8_t edge_levels[DALI_PHY_RXDEBUG_MAX_EDGES];
    uint8_t level = 0u;
    edge_levels[0] = level;
    for (uint8_t i = 0u; i < num_intervals; i++) {
        level ^= 1u;
        edge_levels[i + 1u] = level;
    }

    return dali_phy_decode_manchester_edges(intervals,
                                            num_intervals,
                                            edge_levels,
                                            (uint8_t)(num_intervals + 1u),
                                            frame_out);
}

/* ===========================================================================
 * TX ISR — runs every 104 µs
 * =========================================================================*/
#ifndef DALI_HOST_BUILD
static bool IRAM_ATTR dali_phy_tx_isr(gptimer_handle_t timer,
                                       const gptimer_alarm_event_data_t *edata,
                                       void *user_ctx)
{
    (void)timer;
    (void)edata;
    (void)user_ctx;

    /* Overrun guard */
    if (s_isr_active) {
        g_dali_stats.isr_overruns++;
        return false;
    }
    s_isr_active = 1u;

    if (s_tx_state == DALI_PHY_TX_IDLE || s_tx_state == DALI_PHY_TX_DONE) {
        s_isr_active = 0u;
        return false;
    }

    /* Advance tick; act only every DALI_TICKS_PER_HALF_BIT ticks */
    s_tx_tick_count++;
    if (s_tx_tick_count < DALI_TICKS_PER_HALF_BIT) {
        s_isr_active = 0u;
        return false;
    }
    s_tx_tick_count = 0u;

    if (s_tx_half_bit_idx >= s_tx_total_half_bits) {
        /* All half-bits sent, stop bits included — bus idle. */
        gpio_set_level(s_tx_gpio, tx_pin_level_for_bus_level(1u));

        /* Arm the settle-suppression window from the ISR so the deadline is
         * precise (no FreeRTOS scheduling jitter). It runs from here, after
         * the stop bits, so it ends DALI_TX_STOP_BITS_US + DALI_SETTLE_MS after
         * the frame end: well before the 5.5 ms DALI minimum answer time. */
        uint32_t ts_us = (uint32_t)esp_timer_get_time() & RX_TS_VALUE_MASK;
        s_last_tx_end_us = s_tx_frame_end_us;
        s_rx_suppress_until_us = ts_us + (uint32_t)DALI_SETTLE_MS * 1000u;
        __asm__ __volatile__("" ::: "memory");
        s_last_tx_end_valid = 1u;
        s_rx_settle_suppression_active = 1u;

        s_diag_done_us = (uint32_t)esp_timer_get_time();
        s_diag_cur.end_us = s_tx_frame_end_us;
        s_tx_state = DALI_PHY_TX_DONE;
        BaseType_t higher_prio_woken = pdFALSE;
        if (s_tx_notify_task != NULL) {
            vTaskNotifyGiveFromISR(s_tx_notify_task, &higher_prio_woken);
        }
        s_isr_active = 0u;
        return higher_prio_woken == pdTRUE;
    }

    /* The first stop half-bit starts where the last data bit ended: the bus is
     * released here, and IEC 62386-101 measures the forward-to-backward
     * settling time from this instant, not from the end of the stop bits. */
    if (s_tx_half_bit_idx == s_tx_first_stop_half_bit) {
        s_tx_frame_end_us = (uint32_t)esp_timer_get_time() & RX_TS_VALUE_MASK;
    }

    /* Output current half-bit */
    gpio_set_level(s_tx_gpio,
                   tx_pin_level_for_bus_level(s_tx_half_bits[s_tx_half_bit_idx]));
    {
        const uint32_t t = (uint32_t)esp_timer_get_time();
        if (s_tx_half_bit_idx > 0u) {
            const uint32_t gap = t - s_diag_last_half_us;
            const uint32_t dev = gap > 416u ? gap - 416u : 416u - gap;
            DIAG_US(&s_diag_txd[s_diag_writing ? 1 : 0], dev);
            if (dev > s_diag_cur.dev_max) s_diag_cur.dev_max = dev > 65535u ? 65535u : (uint16_t)dev;
        }
        s_diag_last_half_us = t;
    }
    s_tx_half_bit_idx++;

    s_isr_active = 0u;
    return false;
}

/* ---------------------------------------------------------------------------
 * RX edge, from either ISR below: stamp it, and put it in the ring buffer.
 *
 * Runs with the flash cache off, so everything it reaches has to be in IRAM or
 * DRAM. edge_us is when the edge happened, in esp_timer microseconds, and level
 * the logical bus level after it.
 * --------------------------------------------------------------------------*/
static void IRAM_ATTR rx_edge_from_isr(uint32_t edge_us, uint32_t level)
{
    /* Quantize the timestamp to 2 us so its low bit can carry the level. */
    uint32_t ts_us    = edge_us & RX_TS_VALUE_MASK;

    if (s_rx_paused) {
        return;
    }

    if (tx_rx_suppression_active()) {
        g_dali_stats.rx_self_echo_suppressed++;
        return;
    }

    if (rx_settle_suppression_active(ts_us)) {
        g_dali_stats.rx_settle_suppressed++;
        return;
    }

    uint32_t entry    = ts_us | (level & 0x01u);

    s_rx_last_isr_edge_us = ts_us;
    __asm__ __volatile__("" ::: "memory");
    s_rx_last_isr_edge_valid = 1u;

    DaliError err = dali_rb_push_from_isr(&s_rx_rb, entry);
    if (err != DALI_OK) {
        g_dali_stats.rx_overflow++;
        s_rx_ring_overflow_ts_us = ts_us;
        __asm__ __volatile__("" ::: "memory");
        s_rx_ring_overflow_generation++;
    }
}

static void IRAM_ATTR dali_phy_rx_isr(void *arg)
{
    (void)arg;
    rx_edge_from_isr((uint32_t)esp_timer_get_time(), (uint32_t)rx_bus_level_from_pin());
}

#if DALI_PHY_HAS_CAPTURE
static bool IRAM_ATTR dali_phy_rx_capture_cb(mcpwm_cap_channel_handle_t channel,
                                             const mcpwm_capture_event_data_t *edata,
                                             void *user_ctx)
{
    (void)channel;
    (void)user_ctx;
    {
        const uint32_t w = s_diag_writing ? 1u : 0u;
        const uint32_t raw = (uint32_t)esp_timer_get_time() * 80u - edata->cap_value;
        const uint32_t pin = rx_bus_level_from_pin();
        uint32_t late = 0u;
        if (s_diag_base_ok == 0u || (int32_t)(raw - s_diag_base) < 0) {
            s_diag_base = raw;
            s_diag_base_ok = 1u;
        } else {
            late = (raw - s_diag_base) / 80u;
        }
        DIAG_US(&s_diag_rx[w], late);
        if (late > s_diag_cur.late_max) s_diag_cur.late_max = late > 65535u ? 65535u : (uint16_t)late;
        if (pin == s_diag_last_pin) s_diag_merged[w]++;
        s_diag_last_pin = pin;
        if (s_tx_state == DALI_PHY_TX_BUSY) s_diag_cur.echo++;
        else if (s_tx_state == DALI_PHY_TX_DONE) { s_diag_cur.in_done++; s_diag_in_done++; }
        else s_diag_cur.after++;
    }
    /*
     * The time of the edge is the capture unit's, turned into the esp_timer
     * microseconds that every window downstream compares.
     *
     * Its direction is not: on an ESP32 rev 3.1 with a real bus, cap_edge was wrong
     * for about 1.7% of edges, and one wrong direction garbles a frame. The pin,
     * read here, was right for every one of them. It stays right for an interrupt
     * that is late by less than half a bit, 417 us, which is when the bus may
     * change again.
     */
    const uint32_t now_us  = (uint32_t)esp_timer_get_time();
    const uint32_t late_us = rx_capture_lateness_us(now_us, edata->cap_value);
    rx_edge_from_isr(now_us - ((s_diag_fix & 2u) != 0u ? late_us : 0u),
                     (uint32_t)rx_bus_level_from_pin());
    return false;
}

static void rx_capture_stop(void)
{
    /* A step that was never reached is refused by the driver, harmlessly. */
    if (s_rx_cap_channel != NULL) {
        (void)mcpwm_capture_channel_disable(s_rx_cap_channel);
        (void)mcpwm_del_capture_channel(s_rx_cap_channel);
        s_rx_cap_channel = NULL;
    }
    if (s_rx_cap_timer != NULL) {
        (void)mcpwm_capture_timer_stop(s_rx_cap_timer);
        (void)mcpwm_capture_timer_disable(s_rx_cap_timer);
        (void)mcpwm_del_capture_timer(s_rx_cap_timer);
        s_rx_cap_timer = NULL;
    }
}

/* Capture both edges of a pin that is already an input. Leaves nothing behind
 * when it fails. */
static esp_err_t rx_capture_start(uint8_t rx_gpio)
{
    const mcpwm_capture_timer_config_t timer_cfg = {
        .group_id = 0,
        .clk_src  = MCPWM_CAPTURE_CLK_SRC_DEFAULT,
    };
    const mcpwm_capture_channel_config_t channel_cfg = {
        .gpio_num       = rx_gpio,
        .prescale       = 1u,
        .flags.pos_edge = true,
        .flags.neg_edge = true,
    };
    const mcpwm_capture_event_callbacks_t cbs = {
        .on_cap = dali_phy_rx_capture_cb,
    };

    esp_err_t ret = mcpwm_new_capture_timer(&timer_cfg, &s_rx_cap_timer);
    if (ret == ESP_OK) {
        ret = mcpwm_new_capture_channel(s_rx_cap_timer, &channel_cfg, &s_rx_cap_channel);
    }
    if (ret == ESP_OK) {
        /* The wrap needs a whole number of counts a microsecond, 80 on an ESP32.
         * Without one, the time of the interrupt has to do. */
        uint32_t hz = 0u;
        if (mcpwm_capture_timer_get_resolution(s_rx_cap_timer, &hz) != ESP_OK ||
            hz % 1000000u != 0u) {
            hz = 0u;
        }
        rx_capture_clock_start(hz / 1000000u);
        ret = mcpwm_capture_channel_register_event_callbacks(s_rx_cap_channel, &cbs, NULL);
    }
    if (ret == ESP_OK) {
        ret = mcpwm_capture_channel_enable(s_rx_cap_channel);
    }
    if (ret == ESP_OK) {
        ret = mcpwm_capture_timer_enable(s_rx_cap_timer);
    }
    if (ret == ESP_OK) {
        ret = mcpwm_capture_timer_start(s_rx_cap_timer);
    }
    if (ret != ESP_OK) {
        rx_capture_stop();
    }
    return ret;
}
#endif /* DALI_PHY_HAS_CAPTURE */

/* Edges of the RX pin by the shared GPIO ISR service. */
static esp_err_t rx_gpio_isr_start(uint8_t rx_gpio)
{
    /*
     * ESP_ERR_INVALID_STATE means another component already installed it.
     *
     * Deliberately not ESP_INTR_FLAG_IRAM. The service is shared: every
     * handler on it would then have to be IRAM-safe, which this code cannot
     * promise for other components' handlers, and the first installer's flags
     * win anyway. So this interrupt is masked while the flash cache is off. A
     * reply lost that way is retried by the scheduler; another master's command
     * is not repeated, and is lost.
     */
    esp_err_t ret = gpio_install_isr_service(0);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }
    ret = gpio_isr_handler_add(rx_gpio, dali_phy_rx_isr, NULL);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = gpio_set_intr_type(rx_gpio, GPIO_INTR_ANYEDGE);
    if (ret == ESP_OK) {
        ret = gpio_intr_enable(rx_gpio);
    }
    if (ret != ESP_OK) {
        gpio_isr_handler_remove(rx_gpio);
    }
    return ret;
}

static esp_err_t rx_edges_start(uint8_t rx_gpio)
{
    s_rx_by_capture = false;
#if DALI_PHY_HAS_CAPTURE
    esp_err_t ret = rx_capture_start(rx_gpio);
    if (ret == ESP_OK) {
        s_rx_by_capture = true;
        return ESP_OK;
    }
    /* Something else has the capture timer. Receiving with gaps beats not
     * receiving. */
    ESP_LOGW(TAG, "RX capture unavailable (%d); frames that arrive during a "
                  "flash write will be lost", ret);
#endif
    return rx_gpio_isr_start(rx_gpio);
}

static void rx_edges_stop(uint8_t rx_gpio)
{
#if DALI_PHY_HAS_CAPTURE
    if (s_rx_by_capture) {
        rx_capture_stop();
        s_rx_by_capture = false;
        return;
    }
#endif
    gpio_isr_handler_remove(rx_gpio);
}
#endif /* !DALI_HOST_BUILD */

/* ===========================================================================
 * Public API
 * =========================================================================*/

DaliError dali_phy_init(uint8_t tx_gpio, uint8_t rx_gpio)
{
    s_tx_gpio = tx_gpio;
    s_rx_gpio = rx_gpio;

    memset(&g_dali_stats, 0, sizeof(g_dali_stats));

    dali_rb_init(&s_rx_rb, s_rx_edge_buf, DALI_RX_EDGE_BUFFER_SIZE);

    s_tx_state          = DALI_PHY_TX_IDLE;
    s_tx_tick_count     = 0u;
    s_tx_half_bit_idx   = 0u;
    s_tx_total_half_bits = 0u;
    s_tx_first_stop_half_bit = 0u;
    s_isr_active        = 0u;
    s_rx_settle_suppression_active = 0u;
    s_rx_suppress_until_us         = 0u;
    s_rx_ring_overflow_ts_us       = 0u;
    s_rx_ring_overflow_generation  = 0u;
    s_rx_ring_overflow_seen        = 0u;
    s_last_tx_end_valid            = 0u;
    s_last_tx_end_us               = 0u;
    s_tx_frame_end_us              = 0u;
    s_rx_last_isr_edge_valid       = 0u;
    s_rx_last_isr_edge_us          = 0u;
    s_rx_in_frame       = false;
    s_rx_interval_count = 0u;
    s_rx_edge_count     = 0u;
    s_rx_last_edge_level = 0u;
    s_rx_first_edge_ts_us = 0u;
    s_rx_last_edge_ts_us  = 0u;
    rx_debug_clear();

#ifndef DALI_HOST_BUILD
    /*
     * Every driver call below is checked. A PHY that cannot drive its transmit
     * pin or arm its bit-clock is not a working PHY, and reporting success would
     * bring the whole component up looking healthy while no frame can ever
     * reach the bus. Each failure path releases what earlier steps acquired so a
     * caller may retry init after fixing the configuration.
     */
    esp_err_t ret;

    /* Latch the idle level into the output register before the pin is enabled
     * as an output, so enabling it cannot briefly drive the bus to the wrong
     * level. The pin is not an output yet, so this only stages the value. */
    gpio_set_level(tx_gpio, tx_pin_level_for_bus_level(1u));

    /* Configure TX GPIO: output, default to logical DALI bus idle/high. */
    gpio_config_t tx_cfg = {
        .pin_bit_mask = (1ULL << tx_gpio),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&tx_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config(TX GPIO%d) failed: %d", tx_gpio, ret);
        return DALI_ERR_INVALID;
    }
    /* Only meaningful once the pin is actually an output. */
    ret = gpio_set_level(tx_gpio, tx_pin_level_for_bus_level(1u));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gpio_set_level(TX GPIO%d) failed: %d", tx_gpio, ret);
        return DALI_ERR_INVALID;
    }

    /* Configure RX GPIO: input. rx_edges_start() adds the interrupt. */
    gpio_config_t rx_cfg = {
        .pin_bit_mask = (1ULL << rx_gpio),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&rx_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config(RX GPIO%d) failed: %d", rx_gpio, ret);
        return DALI_ERR_INVALID;
    }

    s_rx_paused = 0u;
    ret = rx_edges_start(rx_gpio);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "RX interrupt on GPIO%d failed: %d", rx_gpio, ret);
        return DALI_ERR_INVALID;
    }

    /* Configure GPTIMER: 1 MHz resolution, alarm every 104 µs */
    gptimer_config_t timer_cfg = {
        .clk_src       = GPTIMER_CLK_SRC_DEFAULT,
        .direction     = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000u,  /* 1 µs per tick */
    };
    ret = gptimer_new_timer(&timer_cfg, &s_gptimer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gptimer_new_timer failed: %d", ret);
        rx_edges_stop(rx_gpio);
        return DALI_ERR_INVALID;
    }

    gptimer_alarm_config_t alarm_cfg = {
        .alarm_count                = DALI_TIMER_TICK_US,
        .reload_count               = 0u,
        .flags.auto_reload_on_alarm = true,
    };
    ret = gptimer_set_alarm_action(s_gptimer, &alarm_cfg);
    if (ret == ESP_OK) {
        gptimer_event_callbacks_t cbs = {
            .on_alarm = dali_phy_tx_isr,
        };
        ret = gptimer_register_event_callbacks(s_gptimer, &cbs, NULL);
    }
    if (ret == ESP_OK) {
        ret = gptimer_enable(s_gptimer);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GPTIMER setup failed: %d", ret);
        gptimer_del_timer(s_gptimer);
        s_gptimer = NULL;
        rx_edges_stop(rx_gpio);
        return DALI_ERR_INVALID;
    }

    ESP_LOGI(TAG, "PHY init OK: TX GPIO%d, RX GPIO%d by %s", tx_gpio, rx_gpio,
             s_rx_by_capture ? "capture" : "GPIO interrupt");
#endif /* !DALI_HOST_BUILD */

    return DALI_OK;
}

void dali_phy_set_rx_callback(DaliPhyRxCallback cb, void *ctx)
{
    s_rx_callback     = cb;
    s_rx_callback_ctx = ctx;
}

#ifndef DALI_HOST_BUILD
/* Diagnostic only; not for dev or main. DALI task context. */
static void diag_tx_begin(const DaliFrame *frame)
{
    DiagTx r = s_diag_cur;
    r.overlap = (s_diag_writing != 0u || s_diag_w_count != s_diag_w_at_tx) ? 1u : 0u;
    r.w_start_us = s_diag_w_start_us;
    r.w_end_us = s_diag_writing ? 0u : s_diag_w_end_us;
    const bool odd = r.dev_max > 40u || r.in_done > 0u || r.garbled > 0u || r.late_max > 104u ||
                     (r.overlap && r.decoded == 0u);
    if (r.seq != 0u && odd) {
        if (s_diag_ring_n < DIAG_RING) s_diag_ring[s_diag_ring_n++] = r;
        else s_diag_ring_lost++;
    }
    const DiagTx fresh = { .seq = ++s_diag_seq, .data = frame->data, .bits = frame->bit_length };
    s_diag_cur = fresh;
    s_diag_w_at_tx = s_diag_writing ? s_diag_w_count - 1u : s_diag_w_count;
}

void dali_diag_flash_mark(bool on, bool ok)
{
    const uint32_t t = (uint32_t)esp_timer_get_time();
    if (on) {
        s_diag_w_start_us = t;
        s_diag_w_count++;
        s_diag_writing = 1u;
        return;
    }
    s_diag_writing = 0u;
    s_diag_w_end_us = t;
    if (ok) s_diag_w_ok++; else s_diag_w_bad++;
    if (t - s_diag_w_start_us > s_diag_w_max_us) s_diag_w_max_us = t - s_diag_w_start_us;
}

static void diag_hist_print(void (*out)(const char *fmt, ...), const char *name,
                            const volatile DiagHist *h, const uint32_t *lim)
{
    for (int w = 0; w < 2; w++) {
        out("%s %s: n %lu, over", name, w ? "in write" : "no write", (unsigned long)h[w].n);
        for (int i = 0; i < 6; i++) out(" %lu:%lu", (unsigned long)lim[i], (unsigned long)h[w].over[i]);
        out(", max %lu us\r\n", (unsigned long)h[w].max);
    }
}

/* diag show | reset | lost | fix <0-3> | flash on|off */
void dali_diag_cmd(const char *what, void (*out)(const char *fmt, ...))
{
    if (strncmp(what, "fix ", 4) == 0 && what[4] >= '0' && what[4] <= '3') {
        s_diag_fix = (uint32_t)(what[4] - '0');
    } else if (strcmp(what, "flash on") == 0) {
        g_dali_diag_flash_want = 1u;
    } else if (strcmp(what, "flash off") == 0) {
        g_dali_diag_flash_want = 0u;
    } else if (strcmp(what, "lost") == 0) {
        for (uint32_t i = 0; i < s_diag_ring_n; i++) {
            const DiagTx *r = &s_diag_ring[i];
            out("L %lu %06lX/%u dev %u late %u done %lu echo %u indone %u after %u ok %u bad %u w %u %ld %ld\r\n",
                (unsigned long)r->seq, (unsigned long)r->data, r->bits, r->dev_max, r->late_max,
                (unsigned long)r->done_to_idle_10us * 10ul, r->echo, r->in_done, r->after, r->decoded,
                r->garbled, r->overlap, (long)(int32_t)(r->w_start_us - r->end_us),
                r->w_end_us ? (long)(int32_t)(r->w_end_us - r->end_us) : 9999999l);
        }
        out("lost: %lu listed, %lu more, at frame %lu\r\n", (unsigned long)s_diag_ring_n,
            (unsigned long)s_diag_ring_lost, (unsigned long)s_diag_seq);
        s_diag_ring_n = 0u;
        s_diag_ring_lost = 0u;
        return;
    } else if (strcmp(what, "reset") == 0) {
        memset((void *)s_diag_rx, 0, sizeof s_diag_rx);
        memset((void *)s_diag_txd, 0, sizeof s_diag_txd);
        memset((void *)s_diag_done, 0, sizeof s_diag_done);
        memset((void *)s_diag_loop, 0, sizeof s_diag_loop);
        s_diag_merged[0] = s_diag_merged[1] = s_diag_in_done = s_diag_cut = 0u;
        s_diag_w_ok = s_diag_w_bad = s_diag_w_max_us = 0u;
        s_diag_ring_n = s_diag_ring_lost = 0u;
    } else if (strcmp(what, "show") == 0) {
        diag_hist_print(out, "rx late ", s_diag_rx, s_diag_us);
        diag_hist_print(out, "tx uneven", s_diag_txd, s_diag_us);
        diag_hist_print(out, "tx takeover", s_diag_done, s_diag_ms);
        diag_hist_print(out, "task gap", s_diag_loop, s_diag_ms);
        out("merged edges %lu / %lu in write, edges before takeover %lu, frames cut %lu\r\n",
            (unsigned long)s_diag_merged[0], (unsigned long)s_diag_merged[1],
            (unsigned long)s_diag_in_done, (unsigned long)s_diag_cut);
        out("writes %lu ok, %lu failed, longest %lu us\r\n", (unsigned long)s_diag_w_ok,
            (unsigned long)s_diag_w_bad, (unsigned long)s_diag_w_max_us);
    } else {
        out("diag show | reset | lost | fix 0-3 | flash on|off\r\n");
        return;
    }
    out("diag: fix %lu, flash %s, rx by %s, frame %lu\r\n", (unsigned long)s_diag_fix,
        g_dali_diag_flash_want ? "on" : "off", s_rx_by_capture ? "capture" : "gpio",
        (unsigned long)s_diag_seq);
}
#endif

DaliError dali_phy_tx(const DaliFrame *frame)
{
    if (frame == NULL || frame->bit_length == 0u ||
        frame->bit_length > DALI_MAX_FRAME_BITS) {
        return DALI_ERR_INVALID;
    }
    /*
     * One caller at a time, and it waits for its own completion, so DONE here
     * is left over from a transmission whose wait expired while the ISR was
     * still finishing it. That frame is over; reclaim the state rather than
     * refusing every later transmission. BUSY would mean a concurrent caller,
     * which stays refused.
     */
    if (s_tx_state == DALI_PHY_TX_DONE) {
        s_tx_state = DALI_PHY_TX_IDLE;
    }
    if (s_tx_state != DALI_PHY_TX_IDLE) {
        return DALI_ERR_BUSY;
    }
#ifndef DALI_HOST_BUILD
    /*
     * Decline rather than wait while another master's frame is unreported:
     * the scheduler must see that frame to give it its gap. This also keeps
     * event traffic out of the busy-wait below, because a frame on the wire
     * has an edge at least every bit period.
     */
    if (rx_activity_unreported((uint32_t)esp_timer_get_time())) {
        return DALI_ERR_BUS_ACTIVE;
    }
    DaliError idle_err = wait_for_bus_idle_before_tx();
    if (idle_err != DALI_OK) {
        return idle_err;
    }
    /* A frame that started during the idle wait. */
    if (rx_activity_unreported((uint32_t)esp_timer_get_time())) {
        return DALI_ERR_BUS_ACTIVE;
    }
#endif

    /* Pre-encode the frame into the half-bit buffer */
    uint8_t len = dali_phy_encode_manchester(frame, s_tx_half_bits,
                                             DALI_TX_HALF_BIT_BUFFER_SIZE);
    if (len == 0u) {
        return DALI_ERR_INVALID;
    }

    s_tx_total_half_bits = len;
    s_tx_first_stop_half_bit = (uint8_t)(len - 4u);
    s_tx_half_bit_idx    = 0u;
    s_tx_tick_count      = 0u;
#ifndef DALI_HOST_BUILD
    diag_tx_begin(frame);
#endif
    s_tx_state           = DALI_PHY_TX_BUSY;

    ESP_LOGD(TAG, "TX start: 0x%0*" PRIx32 " (%d-bit)",
             (frame->bit_length + 3) / 4, frame->data, (int)frame->bit_length);

#ifndef DALI_HOST_BUILD
    s_tx_notify_task = xTaskGetCurrentTaskHandle();
    /* A completion notice left by a transmission whose wait expired would
     * otherwise end this one at once, stopping it before its start bit. */
    (void)ulTaskNotifyTake(pdTRUE, 0u);
    gptimer_set_raw_count(s_gptimer, 0);
    gptimer_start(s_gptimer);

    /*
     * Wait for the ISR to report the frame clocked out, with a generous
     * timeout. Success is the ISR's DONE state, not merely a notification: a
     * notice this task was sent for any other reason must not end the wait.
     */
    const TickType_t timeout_ticks = pdMS_TO_TICKS(
        ((uint32_t)(1u + frame->bit_length + 2u) * DALI_BIT_US) / 1000u + 20u);
    const TickType_t wait_start = xTaskGetTickCount();
    while (s_tx_state != DALI_PHY_TX_DONE) {
        TickType_t elapsed = xTaskGetTickCount() - wait_start;
        if (elapsed >= timeout_ticks) {
            break;
        }
        (void)ulTaskNotifyTake(pdTRUE, timeout_ticks - elapsed);
    }

    gptimer_stop(s_gptimer);
    if (s_tx_state != DALI_PHY_TX_DONE) {
        gpio_set_level(s_tx_gpio, tx_pin_level_for_bus_level(1u));
        s_tx_state = DALI_PHY_TX_IDLE;
        /* The ISR can finish between the wait giving up and the stop above;
         * drop the notice it would leave for the next transmission. */
        (void)ulTaskNotifyTake(pdTRUE, 0u);
        ESP_LOGW(TAG, "TX timeout");
        /* A frame the PHY could not clock out on time, not a silent reply
         * window: TIMEOUT would read to every caller as "nothing answered". */
        return DALI_ERR_TIMING;
    }

    s_tx_state = DALI_PHY_TX_IDLE;
    {
        const uint32_t now = (uint32_t)esp_timer_get_time();
        const uint32_t d = now - s_diag_done_us;
        DIAG_MS(&s_diag_done[s_diag_w_count != s_diag_w_at_tx ? 1 : 0], d);
        s_diag_cur.done_to_idle_10us = d > 655350u ? 65535u : (uint16_t)(d / 10u);
        s_diag_proc_us = now;
    }
    /* Settle suppression was armed in the TX ISR at the precise TX-done moment. */
    ESP_LOGD(TAG, "TX done");
#else
    /* On host: simulate instant completion */
    s_tx_state = DALI_PHY_TX_IDLE;
#endif

    /* Counted only here, past every early return, so it means "clocked out in
     * full" rather than "accepted for transmission". */
    g_dali_stats.tx_frames_ok++;
    return DALI_OK;
}

DaliError dali_phy_get_last_tx_end_us(uint32_t *timestamp_out)
{
    if (timestamp_out == NULL || s_last_tx_end_valid == 0u) {
        return DALI_ERR_INVALID;
    }

    *timestamp_out = s_last_tx_end_us;
    return DALI_OK;
}

void dali_phy_rx_process(void)
{
    /*
     * Drain the RX ring buffer. Each entry carries an even microsecond
     * timestamp plus the bus level in bit 0.
     *
     * Accumulate edge-to-edge intervals.  When the bus has been silent
     * past a legal full-bit interval after the last edge, the frame is
     * complete and we attempt Manchester decode.
     *
     * First edge received starts the frame; its timestamp becomes the
     * reference — no interval is generated for it because we need two
     * edges to compute a gap.
     */
    uint32_t entry;
#ifndef DALI_HOST_BUILD
    {
        const uint32_t now = (uint32_t)esp_timer_get_time();
        if (s_diag_proc_us != 0u) DIAG_MS(&s_diag_loop[g_dali_diag_flash_want ? 1 : 0], now - s_diag_proc_us);
        s_diag_proc_us = now;
    }
#endif
    while (dali_rb_pop(&s_rx_rb, &entry) == DALI_OK) {
        uint32_t ts_us = entry & RX_TS_VALUE_MASK;
        uint8_t  level = (uint8_t)(entry & 0x01u);
        if (!s_rx_in_frame) {
            if (level != 0u) {
                g_dali_stats.rx_glitch_drops++;
                continue;
            }
            /* First edge: leading start edge into logical LOW. */
            s_rx_in_frame        = true;
            s_rx_interval_count  = 0u;
            s_rx_edge_count      = 1u;
            s_rx_edge_levels[0]  = level;
            s_rx_last_edge_level = level;
            s_rx_first_edge_ts_us = ts_us;
            s_rx_last_edge_ts_us = ts_us;
        } else {
            /* Unsigned subtraction handles the wrapping 32-bit clock. */
            uint32_t iv = ts_us - s_rx_last_edge_ts_us;
            if (iv > RX_FRAME_GAP_MIN_US) {
                complete_rx_frame();
                if (level != 0u) {
                    g_dali_stats.rx_glitch_drops++;
                    continue;
                }
                s_rx_in_frame        = true;
                s_rx_interval_count  = 0u;
                s_rx_edge_count      = 1u;
                s_rx_edge_levels[0]  = level;
                s_rx_last_edge_level = level;
                s_rx_first_edge_ts_us = ts_us;
                s_rx_last_edge_ts_us = ts_us;
                continue;
            }
            if (level == s_rx_last_edge_level || iv < RX_GLITCH_MIN_US) {
                g_dali_stats.rx_glitch_drops++;
                continue;
            }
            s_rx_last_edge_ts_us = ts_us;
            s_rx_last_edge_level = level;
            if (s_rx_interval_count < DALI_PHY_RXDEBUG_MAX_INTERVALS &&
                s_rx_edge_count < DALI_PHY_RXDEBUG_MAX_EDGES) {
                s_rx_intervals[s_rx_interval_count++] = iv;
                s_rx_edge_levels[s_rx_edge_count++] = level;
            } else {
                /* Interval buffer overflow — discard this frame. */
                rx_debug_store(DALI_ERR_OVERFLOW);
                rx_emit_observation(DALI_ERR_OVERFLOW, NULL);
                s_rx_in_frame       = false;
                s_rx_interval_count = 0u;
                s_rx_edge_count     = 0u;
                s_rx_last_edge_level = 0u;
                g_dali_stats.malformed_frames++;
                ESP_LOGW(TAG, "RX interval buffer overflow; frame discarded");
            }
        }
    }

    uint32_t overflow_generation = s_rx_ring_overflow_generation;
    if (overflow_generation != s_rx_ring_overflow_seen) {
        uint32_t overflow_ts = s_rx_ring_overflow_ts_us;
        s_rx_ring_overflow_seen = overflow_generation;
        if (s_rx_callback != NULL) {
            DaliPhyRxObservation observation = {
                .result         = DALI_ERR_OVERFLOW,
                .first_edge_us  = overflow_ts,
                .last_edge_us   = overflow_ts,
                .edge_count     = DALI_PHY_RXDEBUG_MAX_EDGES,
                .has_timestamps = true,
            };
            s_rx_callback(&observation, s_rx_callback_ctx);
        }
    }

    /* Check for frame completion: bus silent for >= 1 bit period. */
    if (s_rx_in_frame && s_rx_interval_count > 0u) {
#ifndef DALI_HOST_BUILD
        uint32_t now_us  = (uint32_t)esp_timer_get_time() & RX_TS_VALUE_MASK;
        uint32_t silence = now_us - s_rx_last_edge_ts_us;
        if (silence >= RX_FRAME_GAP_MIN_US) {
            if (!dali_rb_empty(&s_rx_rb)) s_diag_cut++;
            complete_rx_frame();
        }
#else
        /* Host build: no real time source; just drain. */
        complete_rx_frame();
#endif
    }
}

DaliError dali_phy_reset(void)
{
#ifndef DALI_HOST_BUILD
    gptimer_stop(s_gptimer);
    gpio_set_level(s_tx_gpio, tx_pin_level_for_bus_level(1u));
    /* Stop producers before clearing the overflow generation and edge ring. */
    s_rx_paused = 1u;
    __asm__ __volatile__("" ::: "memory");
#endif
    s_tx_state           = DALI_PHY_TX_IDLE;
    s_tx_half_bit_idx    = 0u;
    s_tx_total_half_bits = 0u;
    s_tx_first_stop_half_bit = 0u;
    s_tx_frame_end_us    = 0u;
    s_tx_tick_count      = 0u;
    s_isr_active         = 0u;
    s_rx_settle_suppression_active = 0u;
    s_rx_suppress_until_us         = 0u;
    s_rx_ring_overflow_ts_us       = 0u;
    s_rx_ring_overflow_generation  = 0u;
    s_rx_ring_overflow_seen        = 0u;
    s_last_tx_end_valid            = 0u;
    s_last_tx_end_us               = 0u;
    s_rx_last_isr_edge_valid       = 0u;
    s_rx_last_isr_edge_us          = 0u;
#ifndef DALI_HOST_BUILD
    s_tx_notify_task     = NULL;
#endif
    dali_rb_clear(&s_rx_rb);
    s_rx_in_frame        = false;
    s_rx_interval_count  = 0u;
    s_rx_edge_count      = 0u;
    s_rx_last_edge_level = 0u;
    s_rx_first_edge_ts_us = 0u;
    s_rx_last_edge_ts_us  = 0u;
#ifndef DALI_HOST_BUILD
    __asm__ __volatile__("" ::: "memory");
    s_rx_paused = 0u;
#endif
    rx_debug_clear();
    ESP_LOGD(TAG, "PHY reset");
    return DALI_OK;
}

bool dali_phy_rx_survives_flash_write(void)
{
#ifndef DALI_HOST_BUILD
    return s_rx_by_capture;
#else
    return false;
#endif
}

DaliError dali_phy_read_rx_level(uint8_t *level_out)
{
    if (level_out == NULL) {
        return DALI_ERR_INVALID;
    }

#ifndef DALI_HOST_BUILD
    *level_out = rx_bus_level_from_pin();
    return DALI_OK;
#else
    *level_out = 0u;
    return DALI_ERR_INVALID;
#endif
}

#ifdef DALI_HOST_BUILD
DaliError dali_phy_test_feed_rx_edge(uint32_t timestamp_us, uint8_t level)
{
    if (level > 1u) {
        return DALI_ERR_INVALID;
    }

    uint32_t quantized_ts = timestamp_us & RX_TS_VALUE_MASK;
    uint32_t entry = quantized_ts | level;
    /* As dali_phy_rx_isr() does for an edge past both suppressions. */
    s_rx_last_isr_edge_us = quantized_ts;
    s_rx_last_isr_edge_valid = 1u;
    DaliError err = dali_rb_push_from_isr(&s_rx_rb, entry);
    if (err != DALI_OK) {
        g_dali_stats.rx_overflow++;
        s_rx_ring_overflow_ts_us = quantized_ts;
        s_rx_ring_overflow_generation++;
    }
    return err;
}

void dali_phy_test_capture_clock_start(uint32_t ticks_per_us)
{
    rx_capture_clock_start(ticks_per_us);
}

uint32_t dali_phy_test_capture_lateness_us(uint32_t now_us, uint32_t cap_value)
{
    return rx_capture_lateness_us(now_us, cap_value);
}

bool dali_phy_test_rx_activity_unreported(uint32_t now_us)
{
    return rx_activity_unreported(now_us);
}

int dali_phy_test_idle_verdict(bool level_idle, uint32_t now_us,
                               bool edge_valid, uint32_t edge_us)
{
    switch (phy_idle_verdict(level_idle, now_us, edge_valid, edge_us)) {
        case PHY_IDLE_READY: return DALI_PHY_TEST_IDLE_READY;
        case PHY_IDLE_STUCK: return DALI_PHY_TEST_IDLE_STUCK;
        default:             return DALI_PHY_TEST_IDLE_UNKNOWN;
    }
}
#endif

DaliError dali_phy_get_rx_debug(DaliPhyRxDebugSnapshot *snapshot_out)
{
    if (snapshot_out == NULL) {
        return DALI_ERR_INVALID;
    }

    RX_DEBUG_ENTER();
    *snapshot_out = s_rx_debug_snapshot;
    RX_DEBUG_EXIT();
    return DALI_OK;
}
