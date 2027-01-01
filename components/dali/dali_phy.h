#pragma once

/*
 * dali_phy.h — DALI physical layer
 *
 * Responsibilities:
 *   - Manchester encoding and decoding
 *   - TX state machine driven by GPTIMER ISR (104 µs ticks, 4× oversampling)
 *   - RX edges via MCPWM capture ISR, or a GPIO ISR on a chip without MCPWM,
 *     → ring buffer → task-context decode
 *   - Bus idle detection
 *   - Half-duplex TX/RX mode switching
 *
 * This layer has no knowledge of DALI commands, device addresses, or
 * ESPHome entities.  It only speaks bits and frames.
 */

#include <stdbool.h>
#include <stdint.h>
#include "dali_frame.h"

/* ---------------------------------------------------------------------------
 * PHY TX state machine states
 * --------------------------------------------------------------------------*/
typedef enum {
    DALI_PHY_TX_IDLE = 0,   /* not transmitting                              */
    DALI_PHY_TX_BUSY = 1,   /* transmission in progress                      */
    DALI_PHY_TX_DONE = 2,   /* frame complete; awaiting task notification    */
} DaliPhyTxState;

/* ---------------------------------------------------------------------------
 * PHY RX state machine states
 * --------------------------------------------------------------------------*/
typedef enum {
    DALI_PHY_RX_IDLE       = 0,
    DALI_PHY_RX_RECEIVING  = 1,
    DALI_PHY_RX_DONE       = 2,
    DALI_PHY_RX_ERROR      = 3,
} DaliPhyRxState;

#define DALI_PHY_RXDEBUG_MAX_INTERVALS 56u
#define DALI_PHY_RXDEBUG_MAX_EDGES     (DALI_PHY_RXDEBUG_MAX_INTERVALS + 1u)

typedef struct {
    bool      valid;
    DaliError error;
    uint8_t   interval_count;
    uint8_t   edge_count;
    uint32_t  intervals_us[DALI_PHY_RXDEBUG_MAX_INTERVALS];
    uint8_t   edge_levels[DALI_PHY_RXDEBUG_MAX_EDGES];
} DaliPhyRxDebugSnapshot;

/* ---------------------------------------------------------------------------
 * Timestamped RX observation delivered from task context.
 *
 * Timestamps share the PHY's wrapping 32-bit microsecond clock and are
 * quantized to 2 us because the low storage bit carries the edge level.
 * frame is meaningful only when result is DALI_OK. A decode error is still
 * delivered: the scheduler needs to distinguish reply-window activity from
 * true silence during commissioning.
 * --------------------------------------------------------------------------*/
typedef struct {
    DaliError result;
    DaliFrame frame;
    uint32_t  first_edge_us;
    uint32_t  last_edge_us;
    uint8_t   edge_count;
    bool      has_timestamps;
} DaliPhyRxObservation;

typedef void (*DaliPhyRxCallback)(const DaliPhyRxObservation *observation,
                                  void *ctx);

/* ---------------------------------------------------------------------------
 * Public API — all functions run in task context unless noted
 * --------------------------------------------------------------------------*/

/*
 * Initialize the PHY layer.
 * tx_gpio: GPIO number connected to DALI-2 Click RST / DALI_TX pin.
 *          The Click transmit optocoupler is active-high; the PHY maps
 *          logical DALI idle/high to the inactive physical GPIO level.
 * rx_gpio: GPIO number connected to DALI-2 Click INT / DALI_RX pin.
 *          The Click receive optocoupler output is inverted by the PHY.
 *
 * Must be called once before any other dali_phy_* function.
 */
DaliError dali_phy_init(uint8_t tx_gpio, uint8_t rx_gpio);

/*
 * Register a callback invoked (from DALI task context) for each complete RX
 * observation, including undecodable activity. Pass NULL to disable.
 */
void dali_phy_set_rx_callback(DaliPhyRxCallback cb, void *ctx);

/*
 * Transmit a frame.  Blocks until transmission completes or timeout.
 * Must not be called from ISR context, and must be called from the task that
 * runs dali_phy_rx_process().
 * Returns DALI_ERR_BUSY if a TX is already in progress, DALI_ERR_BUS_STUCK if
 * the bus never went idle, and DALI_ERR_TIMING if the frame could not be
 * clocked out on time.
 *
 * Returns DALI_ERR_BUS_ACTIVE, having sent nothing, while another master's
 * frame is on the wire or has ended without dali_phy_rx_process() yet
 * reporting it. Run the RX decode and call again; the caller then knows what
 * the frame was and how far to space its own from it.
 */
DaliError dali_phy_tx(const DaliFrame *frame);

/*
 * Return the ISR timestamp at which the most recent successful TX released the
 * bus: the end of its last data bit, where the stop bits begin. That is the
 * point IEC 62386-101 measures the forward-to-backward settling time from, and
 * it is DALI_TX_STOP_BITS_US earlier than the moment dali_phy_tx() reports the
 * transmission complete. The scheduler uses it rather than task wake-up time
 * to attribute RX observations to the reply window.
 */
DaliError dali_phy_get_last_tx_end_us(uint32_t *timestamp_out);

/*
 * Process pending RX events.  Must be called regularly from the DALI task
 * (or any task — but only one task at a time).  Drains the RX ring buffer
 * and runs the Manchester decoder.  Invokes the RX callback on frame completion.
 */
void dali_phy_rx_process(void);

/*
 * Reset the PHY state machines and clear ring buffers.
 * Stops any in-progress TX.  Task context only.
 */
DaliError dali_phy_reset(void);

/*
 * Does the RX interrupt keep running while the flash is written? True once
 * dali_phy_init() has put it on a capture channel. False where it had to use the
 * shared GPIO interrupt: a frame that arrives during a write is then lost.
 */
bool dali_phy_rx_survives_flash_write(void);

/*
 * Read the current RX-side logic level, if available.
 * Returns DALI_OK with *level_out set to 0/1 on device builds.
 */
DaliError dali_phy_read_rx_level(uint8_t *level_out);

/*
 * Copy the last malformed RX frame snapshot.  edge_levels[] contains logical
 * DALI bus levels after each captured edge: 1 = idle/high, 0 = active/low.
 * edge_count is normally interval_count + 1.
 */
DaliError dali_phy_get_rx_debug(DaliPhyRxDebugSnapshot *snapshot_out);

/* ---------------------------------------------------------------------------
 * Host-testable Manchester encode / decode helpers
 * These are separated from hardware so they can be unit-tested without ESP-IDF.
 * --------------------------------------------------------------------------*/

/*
 * Encode a DaliFrame into a half-bit buffer.
 *
 * DALI Manchester rule:
 *   Bit '1': LOW first half, HIGH second half
 *   Bit '0': HIGH first half, LOW second half
 *   Start bit is LOW then HIGH.
 *   Two stop bits: both halves HIGH (4 half-bits total).
 *
 * out_buf      : caller-supplied buffer; must be >= (1 + bit_length + 2) * 2 bytes
 * out_buf_len  : size of out_buf in bytes
 * Returns number of half-bits written, or 0 on error (frame invalid or buf too small).
 *
 * Each byte in out_buf is 1 (HIGH) or 0 (LOW) for one half-bit period.
 */
uint8_t dali_phy_encode_manchester(const DaliFrame *frame,
                                   uint8_t *out_buf,
                                   uint8_t  out_buf_len);

/*
 * Decode a sequence of edge intervals and logical edge levels into a DaliFrame.
 *
 * intervals    : array of time intervals between consecutive edges (µs)
 * num_intervals: number of entries in intervals[]
 * edge_levels  : logical DALI bus level after each captured edge
 * edge_count   : must be num_intervals + 1
 * frame_out    : output frame on success
 * Returns DALI_OK or DALI_ERR_MALFORMED.
 *
 * Tolerance: ±25% of the nominal half-bit period (IEC 62386 Annex A).
 */
DaliError dali_phy_decode_manchester_edges(const uint32_t *intervals,
                                           uint8_t         num_intervals,
                                           const uint8_t  *edge_levels,
                                           uint8_t         edge_count,
                                           DaliFrame      *frame_out);

/*
 * Thin wrapper around dali_phy_decode_manchester_edges() for host unit tests.
 * Synthesises alternating edge levels starting at LOW — valid for clean
 * encoded signals but skips the level-validation path of the real decoder.
 * Do not call from production RX paths; use dali_phy_decode_manchester_edges().
 */
DaliError dali_phy_decode_manchester(const uint32_t *intervals,
                                     uint8_t         num_intervals,
                                     DaliFrame       *frame_out);

#ifdef DALI_HOST_BUILD
/*
 * Narrow test seam for the production edge assembler. Queue one logical bus
 * edge; call dali_phy_rx_process() after the complete test waveform is queued.
 */
DaliError dali_phy_test_feed_rx_edge(uint32_t timestamp_us, uint8_t level);

/*
 * How late the capture interrupt reports an edge: the time it runs at, against the
 * count the capture unit latched at the edge. Start the clock first; 0 counts a
 * microsecond means the rate is unknown.
 */
void dali_phy_test_capture_clock_start(uint32_t ticks_per_us);
uint32_t dali_phy_test_capture_lateness_us(uint32_t now_us, uint32_t cap_value);

/*
 * The check dali_phy_tx() makes before it transmits, at a time the test
 * chooses: are there edges, fed above, that dali_phy_rx_process() has not yet
 * reported and that are younger than DALI_AFTER_FOREIGN_FRAME_GAP_US?
 */
bool dali_phy_test_rx_activity_unreported(uint32_t now_us);

/*
 * Does the RX interrupt take an edge for what is left of our own echo? until_us is
 * the end of the settle window, however long ago that was.
 */
bool dali_phy_test_settle_covers(uint32_t edge_us, uint32_t until_us);

/*
 * The pre-TX idle check's verdict from the bus level now and the RX ISR's last
 * edge: transmit at once, the bus is stuck, or poll as before.
 */
#define DALI_PHY_TEST_IDLE_UNKNOWN 0
#define DALI_PHY_TEST_IDLE_READY   1
#define DALI_PHY_TEST_IDLE_STUCK   2
int dali_phy_test_idle_verdict(bool level_idle, uint32_t now_us,
                               bool edge_valid, uint32_t edge_us);
#endif
