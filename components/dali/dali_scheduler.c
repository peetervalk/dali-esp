#include "dali_scheduler.h"
#include <string.h>

#ifndef DALI_HOST_BUILD
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
static const char *TAG = "DALI-SCHED";
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define SCHED_ENTER_CRITICAL()  taskENTER_CRITICAL(&s_mux)
#define SCHED_EXIT_CRITICAL()   taskEXIT_CRITICAL(&s_mux)
#else
#define SCHED_ENTER_CRITICAL()  do {} while (0)
#define SCHED_EXIT_CRITICAL()   do {} while (0)
#define ESP_LOGE(tag, fmt, ...) ((void)(tag))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag))
static const char *TAG = "DALI-SCHED";
#endif

_Static_assert((DALI_CMD_QUEUE_SIZE & (DALI_CMD_QUEUE_SIZE - 1u)) == 0u,
               "DALI_CMD_QUEUE_SIZE must be a power of two");
_Static_assert(DALI_SEQUENCE_MAX_STEPS <= 8u,
               "DaliSequenceResult.reply_mask holds one bit per step");

/* ---------------------------------------------------------------------------
 * Module state
 * --------------------------------------------------------------------------*/
typedef enum {
    SCHED_QUEUE_TRANSACTION = 0,
    SCHED_QUEUE_SEQUENCE    = 1,
} SchedQueueEntryKind;

typedef struct {
    SchedQueueEntryKind kind;
    union {
        DaliTransaction txn;
        DaliSequence    sequence;
    } item;
} SchedQueueEntry;

static DaliSchedOps    s_ops;
static bool            s_initialized;

/* Queue — circular buffer of transactions */
static SchedQueueEntry s_queue[DALI_CMD_QUEUE_SIZE];
static uint8_t         s_q_head;    /* consumer index (dali_sched_run)    */
static uint8_t         s_q_tail;    /* producer index (dali_sched_enqueue)*/
static uint8_t         s_q_count;   /* number of items currently queued   */

/* Admission diagnostics — mutated only inside the queue critical section. */
static uint8_t         s_q_high_water;
static uint32_t        s_q_admitted;
static uint32_t        s_q_rejected_full;
static uint32_t        s_q_rejected_busy;

/* Active transaction state */
static volatile DaliSchedState s_state;
static DaliTransaction s_active;          /* copy of the current transaction */
static uint8_t         s_send_count;      /* 1 = first TX done, 2 = both done */
/* Something reached the bus between the halves of the active send-twice pair. */
static bool            s_pair_intervened;
/* The active step has already sent its pair again once. */
static bool            s_pair_restarted;
static uint32_t        s_state_entered_ms;
static bool            s_active_is_sequence;
static DaliSequence    s_active_sequence;
static uint8_t         s_active_sequence_step;
static bool            s_active_step_started;
static DaliSequenceResult s_sequence_result;
static DaliSequenceResult s_cancel_sequence_result;

/* Reply notification — written by notify_rx, read by dali_sched_run */
static volatile bool   s_reply_received;
static volatile bool   s_reply_intervened;
/* DALI_OK means that no undecodable reply-window observation is pending. */
static volatile DaliError s_reply_error;
static DaliFrame       s_reply_frame;

/* Cross-task reset request; applied only by the scheduler owner task. */
static bool            s_reset_requested;
static bool            s_reset_applying;
static DaliSchedResetCompletionCb s_reset_completion_cb;
static void           *s_reset_completion_ctx;

/*
 * Unsolicited raw-event and diagnostic trace routing.
 *
 * Both are subscriber tables rather than single callbacks: the ESPHome
 * integration's Part 103 dispatch and a diagnostic shell session's capture both
 * want the raw event stream at the same time, and neither can be asked to
 * yield it.
 *
 * Slot 0 of each table is reserved for dali_sched_set_*_callback(), so that
 * older single-consumer callers keep replacing their own registration instead
 * of accumulating one per call.
 *
 * A slot is published cb-last and retired cb-first. The fan-out reads cb once
 * and only dereferences ctx when cb was non-NULL, so a subscriber added or
 * removed while the owner task is running is seen either wholly or not at all,
 * never with a mismatched ctx.
 */
#define SCHED_PRIMARY_SLOT 0u

typedef struct {
    DaliSchedEventCb cb;
    void            *ctx;
} SchedEventSubscriber;

typedef struct {
    DaliSchedTraceCb cb;
    void            *ctx;
} SchedTraceSubscriber;

static SchedEventSubscriber s_event_subs[DALI_SCHED_MAX_EVENT_SUBSCRIBERS];
static SchedTraceSubscriber s_trace_subs[DALI_SCHED_MAX_TRACE_SUBSCRIBERS];
static uint32_t         s_last_tx_us;
static bool             s_have_last_tx_us;
static uint32_t         s_tx_guard_started_us;
static uint32_t         s_tx_guard_started_ms;
static uint32_t         s_tx_guard_duration_us;
/* dali_sched_set_yield(): written by any task, read by the scheduler's own. */
static volatile bool    s_yield;
static bool             s_yielding;          /* the request at hand is letting others go */
static uint32_t         s_yield_started_us;
static uint32_t         s_bus_activity_us;
static bool             s_have_bus_activity;
static uint32_t         s_send_twice_first_started_us;
static uint32_t         s_send_twice_first_started_ms;

/* ---------------------------------------------------------------------------
 * Internal helpers
 * --------------------------------------------------------------------------*/

static uint32_t elapsed_ms(uint32_t since_ms)
{
    return s_ops.get_tick_ms() - since_ms;   /* wraps safely with uint32_t */
}

static uint32_t sched_now_us(void)
{
    if (s_ops.get_time_us != NULL) {
        return s_ops.get_time_us();
    }
    return s_ops.get_tick_ms() * 1000u;
}

/*
 * `decoded_backward` says the observation is a complete, decoded 8-bit backward
 * frame rather than activity of unknown shape. Only that case gets the earlier
 * open edge; see DALI_REPLY_WINDOW_OPEN_DECODED_US for why the distinction is
 * where the safety lives.
 */
static bool sched_observation_in_reply_window(
    const DaliPhyRxObservation *observation,
    bool decoded_backward)
{
    if (!observation->has_timestamps) {
        return true;
    }
    if (!s_have_last_tx_us) {
        return false;
    }

    uint32_t open_us = decoded_backward ? DALI_REPLY_WINDOW_OPEN_DECODED_US
                                        : DALI_REPLY_WINDOW_OPEN_US;
    uint32_t start_since_tx = observation->first_edge_us - s_last_tx_us;
    uint32_t end_since_tx = observation->last_edge_us - s_last_tx_us;
    return start_since_tx >= open_us &&
           end_since_tx >= start_since_tx &&
           end_since_tx <= DALI_REPLY_WINDOW_CLOSE_US;
}

static bool sched_observation_is_qualified_activity(
    const DaliPhyRxObservation *observation)
{
    if (observation->result != DALI_ERR_MALFORMED ||
        observation->edge_count < DALI_BACKWARD_ACTIVITY_MIN_EDGES) {
        return false;
    }
    if (!observation->has_timestamps) {
        return true;
    }
    return observation->last_edge_us - observation->first_edge_us >=
           DALI_BACKWARD_ACTIVITY_MIN_SPAN_US;
}

static bool sched_observation_can_match_active_reply(
    const DaliPhyRxObservation *observation,
    bool decoded_backward)
{
    if (!s_active.needs_reply ||
        (s_active.send_twice && s_send_count < 2u)) {
        return false;
    }

    if (s_state == DALI_SCHED_WAIT_REPLY) {
        return sched_observation_in_reply_window(observation, decoded_backward);
    }

    /*
     * The owner task can wake after a physical reply has already arrived while
     * the logical state is still WAIT_SETTLE. Only captured timestamps can
     * prove that such an observation belongs to the final transmission.
     */
    return s_state == DALI_SCHED_WAIT_SETTLE &&
           observation->has_timestamps &&
           sched_observation_in_reply_window(observation, decoded_backward);
}

/*
 * Which of two in-window errors survives: higher wins. RX_ACTIVITY ranks lowest
 * because it is the one that carries meaning (COMPARE reads it as YES), so a
 * later ambiguous observation overrides it rather than the reverse.
 *
 * This is the same fail-closed policy as the unconditional clear below, applied
 * to error-versus-error instead of error-versus-frame: the most ambiguous thing
 * seen in the window is what gets reported.
 */
static uint8_t sched_reply_error_priority(DaliError error)
{
    switch (error) {
        case DALI_ERR_RX_ACTIVITY:
            return 1u;
        case DALI_ERR_MALFORMED:
            return 2u;
        case DALI_ERR_OVERFLOW:
            return 3u;
        default:
            return 2u;
    }
}

/*
 * Latch an undecodable in-window observation, and deliberately invalidate any
 * reply already decoded for this transaction.
 *
 * Note the asymmetry with the decoded-frame path in
 * dali_sched_notify_rx_observation(), which refuses to latch a frame once an
 * error is present: here the clear is unconditional, so in-window noise beats a
 * clean reply whichever arrived first. DALI_SCHED_WAIT_REPLY then tests this
 * error before the decoded frame, which is the same precedence a third time.
 *
 * That is intentional, not an oversight. An address that answers cleanly *and*
 * puts frame-like activity into the same window is genuinely ambiguous — two
 * devices sharing a short address is the obvious cause — and publishing the one
 * clean value would present that as a confident single answer. The cost is real
 * and worth knowing: for an ordinary query, a spike at 19 ms discards a good
 * byte decoded at 8 ms. Since the reply-error path now spends a retry on
 * MALFORMED and OVERFLOW, that case re-asks rather than failing outright, which
 * either confirms the value or exposes the ambiguity.
 *
 * COMPARE is unaffected either way: a decoded 0xFF and qualified activity both
 * mean YES.
 */
static void sched_latch_reply_error(DaliError error)
{
    if (error == DALI_OK) {
        return;
    }

    if (s_reply_error == DALI_OK ||
        sched_reply_error_priority(error) >
            sched_reply_error_priority(s_reply_error)) {
        s_reply_error = error;
    }
    s_reply_received = false;
}

static bool sched_tx_guard_active(uint32_t now_us)
{
    if (s_tx_guard_duration_us == 0u) {
        return false;
    }

    uint32_t elapsed_guard_ms = s_ops.get_tick_ms() - s_tx_guard_started_ms;
    uint32_t guard_ceiling_ms = (s_tx_guard_duration_us + 999u) / 1000u;
    if (elapsed_guard_ms > guard_ceiling_ms ||
        now_us - s_tx_guard_started_us >= s_tx_guard_duration_us) {
        s_tx_guard_duration_us = 0u;
        return false;
    }
    return true;
}

static bool sched_send_twice_window_missed(uint32_t now_us,
                                           bool before_repeat)
{
    uint32_t elapsed_us = now_us - s_send_twice_first_started_us;
    uint32_t pair_elapsed_ms =
        s_ops.get_tick_ms() - s_send_twice_first_started_ms;

    /* The millisecond clock disambiguates a delayed repeat after the 32-bit
     * microsecond clock wraps. */
    if (pair_elapsed_ms > DALI_SEND_TWICE_WINDOW_MS) {
        return true;
    }

    /* A millisecond-only clock cannot prove the inclusive 100 ms boundary.
     * Reject its 100 ms tick conservatively; the device path uses esp_timer. */
    if (s_ops.get_time_us == NULL) {
        return pair_elapsed_ms >= DALI_SEND_TWICE_WINDOW_MS;
    }
    /* Completion exactly at 100 ms is valid, but starting a blocking PHY call
     * at that boundary cannot complete within the window. */
    return before_repeat ? elapsed_us >= DALI_SEND_TWICE_WINDOW_US
                         : elapsed_us > DALI_SEND_TWICE_WINDOW_US;
}

static void sched_arm_tx_gap(uint32_t frame_done_us, uint32_t gap_us)
{
    s_tx_guard_started_us = frame_done_us;
    s_tx_guard_started_ms = s_ops.get_tick_ms();
    s_tx_guard_duration_us = gap_us;
}

/* The last known edge on the bus, ours or anyone's. Keeps the younger one: a frame
 * decoded late must not make the bus look quieter than it is. Ages are compared, not
 * stamps, which stop comparing after 36 minutes without a frame. */
static void sched_note_bus_activity(uint32_t us)
{
    const uint32_t now_us = sched_now_us();
    if (!s_have_bus_activity || now_us - us < now_us - s_bus_activity_us) {
        s_bus_activity_us = us;
        s_have_bus_activity = true;
    }
}

/* Is a request that is about to start still to let others go first? */
static bool sched_yield_active(uint32_t now_us)
{
    const bool starting = !s_active_step_started && s_send_count == 0u &&
                          (!s_active_is_sequence || s_active_sequence_step == 0u);
    if (!s_yield || !starting) {
        return false;
    }
    /* From the first time this request could have gone, not from each time the PHY
     * declines it: a bus that is never quiet holds it once, not over and over. */
    if (!s_yielding) {
        s_yielding = true;
        s_yield_started_us = now_us;
    }
    return s_have_bus_activity &&
           now_us - s_bus_activity_us < DALI_YIELD_QUIET_US &&
           now_us - s_yield_started_us < DALI_YIELD_MAX_US;
}

/*
 * Hold our next forward frame until gap_us after a received observation's last
 * edge. This only ever extends the guard. A reply that ends inside the 22 Te
 * our own frame armed still pushes it out, and an old frame decoded late
 * cannot pull an armed guard in.
 *
 * The guard is re-armed from now with whatever remains, rather than from the
 * edge, so the millisecond ceiling in sched_tx_guard_active() is counted from
 * the same moment as the microsecond span. An edge that the clock says is
 * still to come is clamped to the full gap.
 *
 * Without timestamps the observation is taken to have ended now, which only
 * the host's synthesised dali_sched_notify_rx() does.
 */
static void sched_hold_tx_after_rx(const DaliPhyRxObservation *observation,
                                   uint32_t gap_us)
{
    uint32_t now_us = sched_now_us();
    uint32_t remaining_us = gap_us;

    if (observation->has_timestamps) {
        int32_t left_us =
            (int32_t)((observation->last_edge_us + gap_us) - now_us);
        if (left_us <= 0) {
            return;
        }
        if ((uint32_t)left_us < remaining_us) {
            remaining_us = (uint32_t)left_us;
        }
    }

    if (sched_tx_guard_active(now_us)) {
        uint32_t armed_left_us =
            s_tx_guard_duration_us - (now_us - s_tx_guard_started_us);
        if (armed_left_us >= remaining_us) {
            return;
        }
    }
    sched_arm_tx_gap(now_us, remaining_us);
}

/*
 * Spend one retry on the active step and go back to TX, or report that the
 * budget is gone.
 *
 * Both callers reach here having waited out most or all of a reply window, so
 * the TX guard armed at transmission expired long ago. Re-arm it from now with
 * DALI_REPLY_TIMEOUT_BACKOFF_US, so the retry does not go out the instant the
 * window shuts. The hold-off measurably helps on a busy bus, though not for
 * the reason it was added; see the comment on the constant.
 *
 * Only commands whose response is retry-safe are ever given a budget —
 * dali_command_response_retry_safe() gates it at enqueue — so spending one here
 * is exactly as safe as spending it on the timeout path.
 */
static bool sched_retry_active_step(void)
{
    if (s_active.retries_left == 0u) {
        return false;
    }

    s_active.retries_left--;
    g_dali_stats.tx_retries++;
    sched_arm_tx_gap(sched_now_us(), DALI_REPLY_TIMEOUT_BACKOFF_US);
    s_send_count = 0u;
    s_pair_intervened = false;
    s_send_twice_first_started_us = 0u;
    s_send_twice_first_started_ms = 0u;
    return true;
}

static void sched_complete_transaction(DaliError result, const DaliFrame *reply)
{
    if (s_active.on_complete != NULL) {
        s_active.on_complete(result, reply, s_active.cb_ctx);
    }
}

static void sched_load_sequence_step(uint8_t step)
{
    const DaliSequenceStep *src = &s_active_sequence.steps[step];
    s_active = (DaliTransaction){
        .frame        = src->frame,
        .needs_reply  = src->needs_reply,
        .send_twice   = src->send_twice,
        .retries_left = src->retries_left,
        .on_complete  = NULL,
        .cb_ctx       = NULL,
    };
    s_active_step_started = false;
}

static void sched_complete_sequence(DaliError result, uint8_t failed_step)
{
    DaliSequenceCompletionCb cb = s_active_sequence.on_complete;
    void *cb_ctx = s_active_sequence.cb_ctx;

    s_sequence_result.result      = result;
    s_sequence_result.failed_step = failed_step;
    s_sequence_result.steps_run   = failed_step == DALI_SEQUENCE_NO_FAILED_STEP
                                  ? s_active_sequence.step_count
                                  : (uint8_t)(failed_step + 1u);

    s_active_is_sequence = false;
    s_active_sequence_step = 0u;

    if (cb != NULL) {
        cb(&s_sequence_result, cb_ctx);
    }
}

static bool sched_finish_active_step(DaliError result, const DaliFrame *reply)
{
    if (!s_active_is_sequence) {
        sched_complete_transaction(result, reply);
        return false;
    }

    if (reply != NULL && s_active_sequence_step < DALI_SEQUENCE_MAX_STEPS) {
        s_sequence_result.replies[s_active_sequence_step] = *reply;
        s_sequence_result.reply_mask |= (uint8_t)(1u << s_active_sequence_step);
    }

    if (result != DALI_OK) {
        sched_complete_sequence(result, s_active_sequence_step);
        return false;
    }

    s_active_sequence_step++;
    if (s_active_sequence_step >= s_active_sequence.step_count) {
        sched_complete_sequence(DALI_OK, DALI_SEQUENCE_NO_FAILED_STEP);
        return false;
    }

    sched_load_sequence_step(s_active_sequence_step);
    s_send_count = 0u;
    s_pair_intervened = false;
    s_pair_restarted = false;
    s_send_twice_first_started_us = 0u;
    s_send_twice_first_started_ms = 0u;
    s_reply_received = false;
    s_reply_intervened = false;
    s_reply_error = DALI_OK;
    return true;
}

static bool sched_has_trace_subscriber(void)
{
    for (uint8_t i = 0u; i < DALI_SCHED_MAX_TRACE_SUBSCRIBERS; i++) {
        if (s_trace_subs[i].cb != NULL) {
            return true;
        }
    }
    return false;
}

static void sched_trace(DaliSchedTraceDirection direction,
                        const DaliFrame *frame,
                        uint32_t timestamp_us)
{
    if (frame == NULL || !sched_has_trace_subscriber()) {
        return;
    }

    DaliSchedTraceEvent event = {
        .direction    = direction,
        .frame        = *frame,
        .timestamp_us = timestamp_us,
        .since_tx_us  = 0u,
        .has_since_tx = false,
    };

    if (direction == DALI_SCHED_TRACE_RX && s_have_last_tx_us) {
        /*
         * RX edges are stamped in the ISR but decoded later in a task, so the
         * scheduler can finish the next TX before this frame is handed over:
         * timestamp_us then legitimately precedes s_last_tx_us. The subtraction
         * is modular, so that wraps to near 2^32 and reports as a frame that
         * arrived ~71 minutes after a transmission — worse than no answer,
         * because it reads as a real measurement. A frame that is not after the
         * transmission has no offset to report, so leave has_since_tx false and
         * let every consumer take the path it already takes before the first TX.
         *
         * Signed compare rather than an invented ceiling: same modular
         * discipline as elapsed_ms(). A frame landing within a microsecond or
         * two of the TX end sorts as "before" here, which is honest — a reply
         * cannot arrive that early.
         */
        int32_t since_tx = (int32_t)(timestamp_us - s_last_tx_us);
        if (since_tx >= 0) {
            event.since_tx_us  = (uint32_t)since_tx;
            event.has_since_tx = true;
        }
    }

    /* Every subscriber gets the same event value. Passing the same pointer is
     * safe only because the contract forbids a subscriber from modifying it. */
    for (uint8_t i = 0u; i < DALI_SCHED_MAX_TRACE_SUBSCRIBERS; i++) {
        DaliSchedTraceCb cb = s_trace_subs[i].cb;
        if (cb != NULL) {
            cb(&event, s_trace_subs[i].ctx);
        }
    }
}

static bool sched_is_unsolicited_event_frame(const DaliFrame *frame)
{
    return frame->bit_length == DALI_FORWARD_FRAME_BITS ||
           frame->bit_length == DALI_EXTENDED_FRAME_BITS;
}

static bool sched_has_event_subscriber(void)
{
    for (uint8_t i = 0u; i < DALI_SCHED_MAX_EVENT_SUBSCRIBERS; i++) {
        if (s_event_subs[i].cb != NULL) {
            return true;
        }
    }
    return false;
}

/*
 * Why one ignored-RX counter became seven.
 *
 * Every rejected observation used to land in rx_ignored_outside_reply, so one
 * number answered four unrelated questions: was gear early, was gear late, was
 * a control device talking during a walk, or was the waveform noise. Three
 * investigations read it as three different faults and one conclusion had to be
 * reopened. Nothing new is measured below — these are the discriminators the
 * reject path already had in hand at the moment it made the decision, written
 * down instead of discarded.
 */
typedef enum {
    SCHED_IGNORE_REPLY_EARLY = 0,
    SCHED_IGNORE_REPLY_LATE,
    SCHED_IGNORE_REPLY_SUPERSEDED,
    SCHED_IGNORE_EVENT_NO_SUBSCRIBER,
    SCHED_IGNORE_UNDECODABLE,
    SCHED_IGNORE_UNCLASSIFIED,
} SchedIgnoreReason;

static void sched_count_ignored(SchedIgnoreReason reason)
{
    switch (reason) {
    case SCHED_IGNORE_REPLY_EARLY:
        g_dali_stats.rx_reply_early++;
        break;
    case SCHED_IGNORE_REPLY_LATE:
        g_dali_stats.rx_reply_late++;
        break;
    case SCHED_IGNORE_REPLY_SUPERSEDED:
        g_dali_stats.rx_reply_superseded++;
        break;
    case SCHED_IGNORE_EVENT_NO_SUBSCRIBER:
        g_dali_stats.rx_event_no_subscriber++;
        break;
    case SCHED_IGNORE_UNDECODABLE:
        g_dali_stats.rx_undecodable_ignored++;
        break;
    case SCHED_IGNORE_UNCLASSIFIED:
    default:
        g_dali_stats.rx_ignored_unclassified++;
        break;
    }
    /* Exactly one bucket per ignored observation, so the aggregate keeps the
     * meaning it has always had and the sum is checkable. */
    g_dali_stats.rx_ignored_outside_reply++;
}

/*
 * Classify a rejected observation from what the reject path already knows.
 *
 * The backward-frame arm needs a timestamp to tell early from late, and
 * dali_sched_notify_rx() synthesises observations without one. That case is
 * UNCLASSIFIED rather than a guess: a bucket that admits it cannot tell is the
 * one thing the old counter never did.
 *
 * An event-shaped frame is routed whatever state the scheduler is in, so the
 * only reason one reaches this path is that nothing subscribed to it.
 */
static SchedIgnoreReason sched_classify_ignored(
    const DaliPhyRxObservation *observation)
{
    const DaliFrame *frame = &observation->frame;

    if (sched_is_unsolicited_event_frame(frame)) {
        return SCHED_IGNORE_EVENT_NO_SUBSCRIBER;
    }

    if (frame->bit_length != DALI_BACKWARD_FRAME_BITS) {
        return SCHED_IGNORE_UNCLASSIFIED;
    }

    if (s_reply_received || s_reply_intervened || s_reply_error != DALI_OK) {
        return SCHED_IGNORE_REPLY_SUPERSEDED;
    }
    if (!observation->has_timestamps || !s_have_last_tx_us) {
        return SCHED_IGNORE_UNCLASSIFIED;
    }
    if (observation->first_edge_us - s_last_tx_us <
        DALI_REPLY_WINDOW_OPEN_DECODED_US) {
        return SCHED_IGNORE_REPLY_EARLY;
    }
    return SCHED_IGNORE_REPLY_LATE;
}

/*
 * Hand an event-shaped frame to the subscribers, in any scheduler state.
 *
 * This used to admit only DALI_SCHED_IDLE and DALI_SCHED_WAIT_REPLY, and
 * everything else was counted rx_event_unroutable and dropped. That lost real
 * events, and not only during walks: when a frame was queued while a control
 * device's event was on the wire, dali_phy_tx() waited for the event to end
 * and then transmitted, and the RX decode that completed the event ran only
 * after that, with the scheduler in DALI_SCHED_WAIT_SETTLE. Every event
 * overlapping the start of a queued frame went nowhere -- for headless
 * dispatch, a button press that did nothing.
 * dali_phy_tx() now declines with DALI_ERR_BUS_ACTIVE instead, but an event
 * can still finish decoding during DALI_SCHED_TX's guard or a settle wait.
 *
 * Nothing here needs the gate. Our own frames never reach this point (the PHY
 * drops RX through TX and the settle after it), so a decoded 16/24-bit frame is
 * always another master's. One that lands inside the active reply window has
 * already invalidated the query on its way here and is routed as well, as it
 * always was in WAIT_REPLY. And the fan-out runs from dali_phy_rx_process(),
 * never from inside dali_sched_run(), so a subscriber that enqueues is doing a
 * queue push, not re-entering the state machine.
 */
static void sched_route_unsolicited_or_ignore(
    const DaliPhyRxObservation *observation)
{
    const DaliFrame *frame = &observation->frame;

    if (sched_is_unsolicited_event_frame(frame) &&
        sched_has_event_subscriber()) {
        /* Counts frames routed, not deliveries: the counter answers "did this
         * frame reach the application", which does not change with the number
         * of subscribers listening to it. */
        g_dali_stats.unsolicited_events_routed++;
        for (uint8_t i = 0u; i < DALI_SCHED_MAX_EVENT_SUBSCRIBERS; i++) {
            DaliSchedEventCb cb = s_event_subs[i].cb;
            if (cb != NULL) {
                cb(frame, s_event_subs[i].ctx);
            }
        }
        return;
    }
    sched_count_ignored(sched_classify_ignored(observation));
}

static DaliError queue_push(const SchedQueueEntry *entry)
{
    if (entry == NULL) {
        return DALI_ERR_INVALID;
    }

    DaliError result;
    SCHED_ENTER_CRITICAL();
    if (s_reset_requested || s_reset_applying) {
        s_q_rejected_busy++;
        result = DALI_ERR_BUSY;
    } else if (s_q_count >= DALI_CMD_QUEUE_SIZE) {
        s_q_rejected_full++;
        result = DALI_ERR_QUEUE_FULL;
    } else {
        s_queue[s_q_tail] = *entry;
        s_q_tail  = (uint8_t)((s_q_tail + 1u) & (DALI_CMD_QUEUE_SIZE - 1u));
        s_q_count++;
        if (s_q_count > s_q_high_water) {
            s_q_high_water = s_q_count;
        }
        s_q_admitted++;
        result = DALI_OK;
    }
    SCHED_EXIT_CRITICAL();
    return result;
}

static bool sequence_valid(const DaliSequence *seq)
{
    if (seq == NULL ||
        seq->step_count == 0u ||
        seq->step_count > DALI_SEQUENCE_MAX_STEPS) {
        return false;
    }

    for (uint8_t i = 0u; i < seq->step_count; i++) {
        const DaliFrame *frame = &seq->steps[i].frame;
        if (frame->bit_length == 0u ||
            frame->bit_length > DALI_MAX_FRAME_BITS) {
            return false;
        }
    }
    return true;
}

/* Dequeue one item. Caller must hold critical section. */
static bool queue_pop_locked(SchedQueueEntry *entry)
{
    if (entry == NULL || s_q_count == 0u) {
        return false;
    }
    *entry = s_queue[s_q_head];
    s_q_head = (uint8_t)((s_q_head + 1u) & (DALI_CMD_QUEUE_SIZE - 1u));
    s_q_count--;
    return true;
}

static void sched_clear_active_for_reset(void)
{
    memset(&s_active, 0, sizeof(s_active));
    memset(&s_active_sequence, 0, sizeof(s_active_sequence));
    memset(&s_sequence_result, 0, sizeof(s_sequence_result));
    s_sequence_result.failed_step = DALI_SEQUENCE_NO_FAILED_STEP;
    memset(&s_reply_frame, 0, sizeof(s_reply_frame));
    s_state = DALI_SCHED_IDLE;
    s_send_count = 0u;
    s_pair_intervened = false;
    s_pair_restarted = false;
    s_send_twice_first_started_us = 0u;
    s_send_twice_first_started_ms = 0u;
    s_state_entered_ms = 0u;
    s_reply_received = false;
    s_reply_intervened = false;
    s_reply_error = DALI_OK;
    s_active_is_sequence = false;
    s_active_sequence_step = 0u;
    s_active_step_started = false;
    s_last_tx_us = 0u;
    s_have_last_tx_us = false;
    /*
     * Keep s_tx_guard_* untouched. A reset is a logical cancellation, not
     * permission to violate the physical forward-frame inter-frame gap.
     */
}

static void sched_cancel_queued_entry(const SchedQueueEntry *entry)
{
    if (entry->kind == SCHED_QUEUE_SEQUENCE) {
        memset(&s_cancel_sequence_result, 0,
               sizeof(s_cancel_sequence_result));
        s_cancel_sequence_result.result = DALI_SCHED_RESET_ERROR;
        s_cancel_sequence_result.failed_step =
            DALI_SEQUENCE_NO_FAILED_STEP;
        if (entry->item.sequence.on_complete != NULL) {
            entry->item.sequence.on_complete(&s_cancel_sequence_result,
                                             entry->item.sequence.cb_ctx);
        }
    } else if (entry->item.txn.on_complete != NULL) {
        entry->item.txn.on_complete(DALI_SCHED_RESET_ERROR, NULL,
                                    entry->item.txn.cb_ctx);
    }
}

/* Apply reset only from the scheduler owner task. */
static bool sched_apply_reset_if_requested(void)
{
    DaliSchedCompletionCb active_cb = NULL;
    void *active_cb_ctx = NULL;
    DaliSequenceCompletionCb active_sequence_cb = NULL;
    void *active_sequence_cb_ctx = NULL;
    DaliSchedResetCompletionCb reset_cb;
    void *reset_cb_ctx;
    bool cancel_active_sequence = false;
    SchedQueueEntry queued;

    SCHED_ENTER_CRITICAL();
    if (!s_reset_requested) {
        SCHED_EXIT_CRITICAL();
        return false;
    }
    if (s_reset_applying) {
        SCHED_EXIT_CRITICAL();
        return true;
    }
    s_reset_applying = true;

    reset_cb = s_reset_completion_cb;
    reset_cb_ctx = s_reset_completion_ctx;
    s_reset_completion_cb = NULL;
    s_reset_completion_ctx = NULL;

    if (s_state != DALI_SCHED_IDLE) {
        if (s_active_is_sequence) {
            cancel_active_sequence = true;
            active_sequence_cb = s_active_sequence.on_complete;
            active_sequence_cb_ctx = s_active_sequence.cb_ctx;
            s_cancel_sequence_result = s_sequence_result;
            s_cancel_sequence_result.result = DALI_SCHED_RESET_ERROR;
            s_cancel_sequence_result.failed_step =
                DALI_SEQUENCE_NO_FAILED_STEP;
            s_cancel_sequence_result.steps_run =
                (uint8_t)(s_active_sequence_step +
                          (s_active_step_started ? 1u : 0u));
        } else {
            active_cb = s_active.on_complete;
            active_cb_ctx = s_active.cb_ctx;
        }
    }

    /* Drop scheduler ownership before invoking user code: no double callback. */
    sched_clear_active_for_reset();
    SCHED_EXIT_CRITICAL();

    if (cancel_active_sequence) {
        if (active_sequence_cb != NULL) {
            active_sequence_cb(&s_cancel_sequence_result,
                               active_sequence_cb_ctx);
        }
    } else if (active_cb != NULL) {
        active_cb(DALI_SCHED_RESET_ERROR, NULL, active_cb_ctx);
    }

    for (;;) {
        bool have_queued;
        SCHED_ENTER_CRITICAL();
        have_queued = queue_pop_locked(&queued);
        SCHED_EXIT_CRITICAL();
        if (!have_queued) {
            break;
        }
        sched_cancel_queued_entry(&queued);
    }

    /*
     * The reset callback is deliberately inside the admission barrier. It may
     * reset the PHY because the scheduler is idle and no work can be admitted.
     */
    if (reset_cb != NULL) {
        reset_cb(reset_cb_ctx);
    }

    SCHED_ENTER_CRITICAL();
    s_q_head = 0u;
    s_q_tail = 0u;
    s_q_count = 0u;
    s_reset_requested = false;
    s_reset_applying = false;
    SCHED_EXIT_CRITICAL();
    return true;
}

/*
 * A send-twice pair must reach a receiver as two consecutive frames. Before,
 * another master's frame between our halves was routed as an event and the
 * second half went out regardless, so the command reported success while the
 * receiver had discarded the pair.
 *
 * Counted: a decoded forward frame, and undecodable activity, which may have
 * been one. Resending a pair costs one more pair; missing a void one loses the
 * command. Not counted: a decoded backward frame, which no receiver takes for
 * a command, and anything whose last edge came before our first half ended,
 * which was on the wire before the pair began and was only decoded late. Our
 * own first half never arrives here, because the PHY drops RX through its own
 * frame and the settle after it.
 *
 * The PHY's DALI_ERR_BUS_ACTIVE makes the note reliable. A frame on the wire
 * when the second half is due makes the PHY decline, so the frame is decoded,
 * and noted here, before that half can go out.
 */
static void sched_note_pair_intervention(const DaliPhyRxObservation *observation)
{
    if (!s_active.send_twice || s_send_count != 1u) {
        return;
    }
    if (observation->result == DALI_OK &&
        observation->frame.bit_length == DALI_BACKWARD_FRAME_BITS) {
        return;
    }
    if (observation->has_timestamps && s_have_last_tx_us &&
        (int32_t)(observation->last_edge_us - s_last_tx_us) <= 0) {
        return;
    }
    s_pair_intervened = true;
}

/* ---------------------------------------------------------------------------
 * PHY RX callback — registered with PHY during init
 * --------------------------------------------------------------------------*/
static void phy_rx_handler(const DaliPhyRxObservation *observation, void *ctx)
{
    (void)ctx;
    dali_sched_notify_rx_observation(observation);
}

/* ---------------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------------*/

DaliError dali_sched_init(const DaliSchedOps *ops)
{
    if (ops == NULL || ops->tx == NULL ||
        ops->set_rx_callback == NULL || ops->get_tick_ms == NULL) {
        return DALI_ERR_INVALID;
    }

    s_ops         = *ops;
    s_q_head      = 0u;
    s_q_tail      = 0u;
    s_q_count     = 0u;
    s_q_high_water    = 0u;
    s_q_admitted      = 0u;
    s_q_rejected_full = 0u;
    s_q_rejected_busy = 0u;
    s_state       = DALI_SCHED_IDLE;
    s_send_count  = 0u;
    s_pair_intervened = false;
    s_pair_restarted  = false;
    s_reply_received = false;
    s_reply_intervened = false;
    s_reply_error = DALI_OK;
    s_active_is_sequence = false;
    s_active_sequence_step = 0u;
    s_active_step_started = false;
    memset(&s_active_sequence, 0, sizeof(s_active_sequence));
    memset(&s_sequence_result, 0, sizeof(s_sequence_result));
    s_sequence_result.failed_step = DALI_SEQUENCE_NO_FAILED_STEP;
    memset(s_event_subs, 0, sizeof(s_event_subs));
    memset(s_trace_subs, 0, sizeof(s_trace_subs));
    s_last_tx_us      = 0u;
    s_have_last_tx_us = false;
    s_tx_guard_started_us = 0u;
    s_tx_guard_started_ms = 0u;
    s_tx_guard_duration_us = 0u;
    s_yield = false;
    s_yielding = false;
    s_have_bus_activity = false;
    s_send_twice_first_started_us = 0u;
    s_send_twice_first_started_ms = 0u;
    s_reset_requested = false;
    s_reset_applying = false;
    s_reset_completion_cb = NULL;
    s_reset_completion_ctx = NULL;
    s_initialized = true;

    s_ops.set_rx_callback(phy_rx_handler, NULL);
    return DALI_OK;
}

DaliError dali_sched_enqueue(const DaliTransaction *txn)
{
    if (!s_initialized || txn == NULL) {
        return DALI_ERR_INVALID;
    }

    SchedQueueEntry entry = {
        .kind = SCHED_QUEUE_TRANSACTION,
        .item.txn = *txn,
    };
    return queue_push(&entry);
}

DaliError dali_sched_enqueue_sequence(const DaliSequence *seq)
{
    if (!s_initialized || !sequence_valid(seq)) {
        return DALI_ERR_INVALID;
    }

    SchedQueueEntry entry = {
        .kind = SCHED_QUEUE_SEQUENCE,
        .item.sequence = *seq,
    };
    return queue_push(&entry);
}

void dali_sched_run(void)
{
    if (!s_initialized) {
        return;
    }

next:
    if (sched_apply_reset_if_requested()) {
        return;
    }

    switch (s_state) {

        case DALI_SCHED_IDLE: {
            SchedQueueEntry entry;
            bool got_item;
            SCHED_ENTER_CRITICAL();
            got_item = queue_pop_locked(&entry);
            /*
             * Leave IDLE in the same critical section as the pop. Between the
             * two, the queue is empty and the state still reads idle, so
             * dali_sched_is_quiescent() would report a drained scheduler with a
             * transaction about to go out -- and a caller waiting for the bus to
             * drain would start on top of it. Only this task reads s_active, so
             * setting the state before it is loaded below is safe.
             */
            if (got_item) {
                s_state = DALI_SCHED_TX;
            }
            SCHED_EXIT_CRITICAL();
            if (!got_item) {
                return;
            }
            if (entry.kind == SCHED_QUEUE_SEQUENCE) {
                s_active_sequence = entry.item.sequence;
                s_active_is_sequence = true;
                s_active_sequence_step = 0u;
                memset(&s_sequence_result, 0, sizeof(s_sequence_result));
                s_sequence_result.failed_step = DALI_SEQUENCE_NO_FAILED_STEP;
                sched_load_sequence_step(0u);
            } else {
                s_active = entry.item.txn;
                s_active_is_sequence = false;
                s_active_step_started = false;
            }
            s_yielding = false;
            s_send_count = 0u;
            s_pair_intervened = false;
            s_pair_restarted = false;
            s_send_twice_first_started_us = 0u;
            s_send_twice_first_started_ms = 0u;
            s_reply_received = false;
            s_reply_intervened = false;
            s_reply_error = DALI_OK;
            s_state = DALI_SCHED_TX;
            goto next;
        }

        case DALI_SCHED_TX: {
            uint32_t now_us = sched_now_us();
            if (s_active.send_twice && s_send_count == 1u && s_pair_intervened) {
                s_pair_intervened = false;
                if (s_pair_restarted) {
                    ESP_LOGE(TAG, "send-twice pair split twice");
                    if (sched_finish_active_step(DALI_SCHED_INTERVENED_ERROR,
                                                 NULL)) {
                        s_state = DALI_SCHED_TX;
                    } else {
                        s_state = DALI_SCHED_IDLE;
                    }
                    goto next;
                }
                /*
                 * Send the whole pair again, once. Send-twice commands are
                 * idempotent in practice: repeating SET MAX LEVEL, ADD TO
                 * GROUP, RESET, INITIALISE or quiescent START does no harm,
                 * and RANDOMISE only draws a new number before any search. So
                 * a pair the receiver did accept after all costs nothing. Most
                 * callers queue these fire-and-forget and could not resend one
                 * themselves. The gap the intervening frame armed still holds
                 * the first half.
                 */
                s_pair_restarted = true;
                s_send_count = 0u;
                s_send_twice_first_started_us = 0u;
                s_send_twice_first_started_ms = 0u;
                g_dali_stats.tx_retries++;
            }
            if (s_active.send_twice && s_send_count == 1u &&
                sched_send_twice_window_missed(now_us, true)) {
                ESP_LOGE(TAG, "send-twice window missed");
                if (sched_finish_active_step(DALI_ERR_TIMING, NULL)) {
                    s_state = DALI_SCHED_TX;
                } else {
                    s_state = DALI_SCHED_IDLE;
                }
                goto next;
            }
            if (sched_tx_guard_active(now_us) || sched_yield_active(now_us)) {
                return;
            }

            if (s_active.send_twice && s_send_count == 0u) {
                /* Bracket the physical pair conservatively: the first anchor is
                 * before the blocking PHY call; the final check is after it. */
                s_send_twice_first_started_us = now_us;
                s_send_twice_first_started_ms = s_ops.get_tick_ms();
            }

            const bool step_was_started = s_active_step_started;
            s_active_step_started = true;
            DaliError err = s_ops.tx(&s_active.frame);
            if (err == DALI_ERR_BUS_ACTIVE) {
                /*
                 * Nothing went out. Another master's frame is ending, or is
                 * still on the wire, and the RX decoder has not yet reported
                 * it, so nothing here knows which gap it calls for. Keep the
                 * step and return. The task loop runs dali_phy_rx_process()
                 * before the next pass, the frame is reported, and
                 * sched_hold_tx_after_rx() arms its gap. Not a retry: no
                 * budget is spent, and a send-twice repeat still answers to its
                 * 100 ms window, checked at the top of the next pass. A first
                 * send re-anchors that window when it really goes out.
                 */
                s_active_step_started = step_was_started;
                g_dali_stats.tx_deferred_rx++;
                return;
            }
            if (err != DALI_OK) {
                ESP_LOGE(TAG, "phy_tx failed: %d", (int)err);
                /* An error may follow a partial waveform. Delay the next attempt
                 * when the PHY cannot say how much of the frame reached the bus. */
                sched_arm_tx_gap(sched_now_us(), DALI_FORWARD_INTERFRAME_US);
                if (sched_finish_active_step(err, NULL)) {
                    s_state = DALI_SCHED_TX;
                } else {
                    s_state = DALI_SCHED_IDLE;
                }
                goto next;
            }
            /*
             * Two different moments, kept apart on purpose.
             *
             * tx_return_us is when the call came back, stop bits included. It
             * spaces the next forward frame and bounds a send-twice pair, both
             * exactly as before the frame-end stamp existed.
             *
             * frame_end_us is where the last data bit ended, which is where
             * IEC 62386-101 starts the settling time a reply is judged
             * against. A PHY that can stamp it says so through
             * get_last_tx_end_us(); without one the return time stands in,
             * which is late by at least the stop bits.
             */
            const uint32_t tx_return_us = sched_now_us();
            uint32_t frame_end_us = tx_return_us;
            if (s_ops.get_last_tx_end_us != NULL) {
                uint32_t precise_frame_end_us = 0u;
                if (s_ops.get_last_tx_end_us(&precise_frame_end_us) == DALI_OK) {
                    frame_end_us = precise_frame_end_us;
                }
            }
            s_last_tx_us = frame_end_us;
            s_have_last_tx_us = true;
            sched_note_bus_activity(frame_end_us);
            sched_trace(DALI_SCHED_TRACE_TX, &s_active.frame, frame_end_us);
            sched_arm_tx_gap(tx_return_us, DALI_FORWARD_INTERFRAME_US);
            s_send_count++;
            if (s_active.send_twice && s_send_count == 2u &&
                sched_send_twice_window_missed(tx_return_us, false)) {
                ESP_LOGE(TAG, "send-twice window crossed during phy_tx");
                if (sched_finish_active_step(DALI_ERR_TIMING, NULL)) {
                    s_state = DALI_SCHED_TX;
                } else {
                    s_state = DALI_SCHED_IDLE;
                }
                goto next;
            }
            s_state_entered_ms = s_ops.get_tick_ms();
            s_state = DALI_SCHED_WAIT_SETTLE;
            return;   /* wait for settle period before proceeding */
        }

        case DALI_SCHED_WAIT_SETTLE: {
            if (elapsed_ms(s_state_entered_ms) < DALI_SETTLE_MS) {
                return;   /* not enough time elapsed yet */
            }
            /* Send-twice: if first send just completed, do the second */
            if (s_active.send_twice && s_send_count == 1u) {
                s_state = DALI_SCHED_TX;
                goto next;
            }
            if (s_active.needs_reply) {
                /*
                 * Do not clear a timestamped observation latched while this
                 * task was delayed in WAIT_SETTLE.
                 */
                s_state_entered_ms = s_ops.get_tick_ms();
                s_state = DALI_SCHED_WAIT_REPLY;
                return;
            }
            /* No reply needed — transaction complete */
            if (sched_finish_active_step(DALI_OK, NULL)) {
                s_state = DALI_SCHED_TX;
            } else {
                s_state = DALI_SCHED_IDLE;
            }
            goto next;
        }

        case DALI_SCHED_WAIT_REPLY: {
            if (s_reply_intervened) {
                s_reply_intervened = false;
                s_reply_received = false;
                s_reply_error = DALI_OK;
                if (sched_finish_active_step(DALI_SCHED_INTERVENED_ERROR,
                                             NULL)) {
                    s_state = DALI_SCHED_TX;
                } else {
                    s_state = DALI_SCHED_IDLE;
                }
                goto next;
            }
            if (s_reply_error != DALI_OK) {
                DaliError reply_error = s_reply_error;
                s_reply_error = DALI_OK;
                s_reply_received = false;
                /*
                 * RX_ACTIVITY is an answer, not a failure: COMPARE reads
                 * qualified in-window activity as YES. Re-sending it could meet
                 * silence on the second attempt and turn a correct YES into a
                 * NO, so it finishes on the result it already has.
                 *
                 * MALFORMED and OVERFLOW carry no such meaning. One is a
                 * waveform the decoder could not read; the other is an event
                 * dropped because the RX ring filled, which is a local resource
                 * fault rather than a fact about the bus. They are precisely
                 * what a retry budget exists to survive, and without one a
                 * single blip anywhere in the reply window ends the step — and
                 * with it the sequence that owns it, which for commissioning is
                 * the whole run.
                 */
                if (reply_error != DALI_ERR_RX_ACTIVITY &&
                    sched_retry_active_step()) {
                    s_state = DALI_SCHED_TX;
                    goto next;
                }
                if (sched_finish_active_step(reply_error, NULL)) {
                    s_state = DALI_SCHED_TX;
                } else {
                    s_state = DALI_SCHED_IDLE;
                }
                goto next;
            }
            if (s_reply_received) {
                DaliFrame reply = s_reply_frame;
                s_reply_received = false;
                if (sched_finish_active_step(DALI_OK, &reply)) {
                    s_state = DALI_SCHED_TX;
                } else {
                    s_state = DALI_SCHED_IDLE;
                }
                goto next;
            }
            if (elapsed_ms(s_state_entered_ms) >= DALI_REPLY_TIMEOUT_MS) {
                g_dali_stats.reply_timeouts++;
                if (sched_retry_active_step()) {
                    s_state = DALI_SCHED_TX;
                    goto next;
                }
                if (sched_finish_active_step(DALI_ERR_TIMEOUT, NULL)) {
                    s_state = DALI_SCHED_TX;
                } else {
                    s_state = DALI_SCHED_IDLE;
                }
                goto next;
            }
            return;   /* still waiting for reply */
        }

        default:
            return;
    }
}

void dali_sched_notify_rx_observation(
    const DaliPhyRxObservation *observation)
{
    if (!s_initialized || observation == NULL) {
        return;
    }

    sched_note_pair_intervention(observation);
    sched_note_bus_activity(observation->has_timestamps ? observation->last_edge_us
                                                        : sched_now_us());

    if (observation->result != DALI_OK) {
        /* Undecodable activity keeps the standard's open edge: this is the
         * path where a wrong call becomes COMPARE=YES and invents gear. */
        if (!s_reply_intervened &&
            sched_observation_can_match_active_reply(observation, false)) {
            DaliError reply_error = observation->result;
            if (sched_observation_is_qualified_activity(observation)) {
                reply_error = DALI_ERR_RX_ACTIVITY;
                g_dali_stats.reply_rx_activity++;
            }
            /*
             * Any observed in-window decode failure is distinct from silence.
             * Only a frame-like malformed waveform becomes RX_ACTIVITY (and
             * therefore COMPARE=YES); lesser ambiguity and overflow abort.
             */
            sched_latch_reply_error(reply_error);
            /* Several gear answering COMPARE at once is still a reply. */
            sched_hold_tx_after_rx(observation, DALI_AFTER_REPLY_GAP_US);
            return;
        }
        /* Something else was on the wire, and its shape is unknown. */
        sched_hold_tx_after_rx(observation, DALI_AFTER_FOREIGN_FRAME_GAP_US);
        sched_count_ignored(SCHED_IGNORE_UNDECODABLE);
        return;
    }

    const DaliFrame *frame = &observation->frame;
    uint32_t trace_time_us = observation->has_timestamps
                           ? observation->last_edge_us
                           : sched_now_us();
    sched_trace(DALI_SCHED_TRACE_RX, frame, trace_time_us);

    if (sched_observation_can_match_active_reply(observation, false) &&
        (frame->bit_length == DALI_FORWARD_FRAME_BITS ||
         frame->bit_length == DALI_EXTENDED_FRAME_BITS)) {
        /*
         * Another forward frame may have changed DTR or device-type state.
         * Invalidate both this query and any reply already latched for it; a
         * later backward frame must not be accepted as the query's reply.
         */
        s_reply_received = false;
        s_reply_error = DALI_OK;
        s_reply_intervened = true;
        sched_hold_tx_after_rx(observation, DALI_AFTER_FOREIGN_FRAME_GAP_US);
        sched_route_unsolicited_or_ignore(observation);
        return;
    }

    /* A complete decoded backward frame is the one unambiguous case, so it
     * gets the earlier open edge — gear that settles fast is still gear. */
    const bool decoded_backward =
        (frame->bit_length == DALI_BACKWARD_FRAME_BITS);
    if (sched_observation_can_match_active_reply(observation, decoded_backward) &&
        !s_reply_intervened &&
        s_reply_error == DALI_OK &&
        !s_reply_received &&
        decoded_backward &&
        sched_observation_in_reply_window(observation, decoded_backward)) {
        s_reply_frame    = *frame;
        s_reply_received = true;
        sched_hold_tx_after_rx(observation, DALI_AFTER_REPLY_GAP_US);
        return;
    }

    /*
     * An event, another master's command, or a backward frame answering
     * someone else. The device that sent it, and any device waiting to send at
     * a DALI-2 priority, is owed the multi-master settling time before our
     * next frame starts.
     */
    sched_hold_tx_after_rx(observation, DALI_AFTER_FOREIGN_FRAME_GAP_US);
    sched_route_unsolicited_or_ignore(observation);
}

void dali_sched_notify_rx(const DaliFrame *frame)
{
    if (frame == NULL) {
        return;
    }

    DaliPhyRxObservation observation = {
        .result = DALI_OK,
        .frame = *frame,
        .has_timestamps = false,
    };
    dali_sched_notify_rx_observation(&observation);
}

bool dali_sequence_result_reply(const DaliSequenceResult *result,
                                uint8_t step,
                                DaliFrame *out)
{
    if (result == NULL || out == NULL || step >= DALI_SEQUENCE_MAX_STEPS ||
        ((result->reply_mask >> step) & 1u) == 0u) {
        return false;
    }

    *out = result->replies[step];
    return true;
}

bool dali_sequence_result_last_reply(const DaliSequenceResult *result,
                                     DaliFrame *out)
{
    if (result == NULL || out == NULL) {
        return false;
    }

    for (uint8_t step = DALI_SEQUENCE_MAX_STEPS; step > 0u; step--) {
        if (dali_sequence_result_reply(result, (uint8_t)(step - 1u), out)) {
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------------------
 * Subscriber registration
 *
 * Registration mutates a table the owner task reads without locking, so each
 * write orders itself: a slot is filled ctx-first then published by writing cb,
 * and retired by clearing cb before ctx. The critical section makes concurrent
 * registrations exclusive of each other; it does not and need not exclude the
 * owner task's fan-out.
 * --------------------------------------------------------------------------*/

DaliError dali_sched_add_event_subscriber(DaliSchedEventCb cb, void *cb_ctx)
{
    if (!s_initialized || cb == NULL) {
        return DALI_ERR_INVALID;
    }

    DaliError result = DALI_ERR_FULL;
    SCHED_ENTER_CRITICAL();
    /* Slot 0 belongs to dali_sched_set_event_callback(); a caller using both
     * APIs for the same consumer wants two registrations, not a silent merge. */
    for (uint8_t i = SCHED_PRIMARY_SLOT + 1u;
         i < DALI_SCHED_MAX_EVENT_SUBSCRIBERS; i++) {
        if (s_event_subs[i].cb == cb && s_event_subs[i].ctx == cb_ctx) {
            result = DALI_OK;  /* already registered; do not duplicate */
            break;
        }
    }
    if (result != DALI_OK) {
        for (uint8_t i = SCHED_PRIMARY_SLOT + 1u;
             i < DALI_SCHED_MAX_EVENT_SUBSCRIBERS; i++) {
            if (s_event_subs[i].cb == NULL) {
                s_event_subs[i].ctx = cb_ctx;
                s_event_subs[i].cb  = cb;  /* publishes the slot */
                result = DALI_OK;
                break;
            }
        }
    }
    SCHED_EXIT_CRITICAL();
    return result;
}

DaliError dali_sched_remove_event_subscriber(DaliSchedEventCb cb, void *cb_ctx)
{
    if (!s_initialized) {
        return DALI_ERR_INVALID;
    }

    SCHED_ENTER_CRITICAL();
    for (uint8_t i = 0u; i < DALI_SCHED_MAX_EVENT_SUBSCRIBERS; i++) {
        if (s_event_subs[i].cb == cb && s_event_subs[i].ctx == cb_ctx) {
            s_event_subs[i].cb  = NULL;  /* retires the slot before its ctx */
            s_event_subs[i].ctx = NULL;
            break;
        }
    }
    SCHED_EXIT_CRITICAL();
    return DALI_OK;
}

uint8_t dali_sched_event_subscriber_count(void)
{
    uint8_t count = 0u;
    for (uint8_t i = 0u; i < DALI_SCHED_MAX_EVENT_SUBSCRIBERS; i++) {
        if (s_event_subs[i].cb != NULL) {
            count++;
        }
    }
    return count;
}

DaliError dali_sched_set_event_callback(DaliSchedEventCb cb, void *cb_ctx)
{
    if (!s_initialized) {
        return DALI_ERR_INVALID;
    }

    SCHED_ENTER_CRITICAL();
    s_event_subs[SCHED_PRIMARY_SLOT].cb  = NULL;  /* retire before rebinding */
    s_event_subs[SCHED_PRIMARY_SLOT].ctx = cb != NULL ? cb_ctx : NULL;
    s_event_subs[SCHED_PRIMARY_SLOT].cb  = cb;
    SCHED_EXIT_CRITICAL();
    return DALI_OK;
}

DaliError dali_sched_add_trace_subscriber(DaliSchedTraceCb cb, void *cb_ctx)
{
    if (!s_initialized || cb == NULL) {
        return DALI_ERR_INVALID;
    }

    DaliError result = DALI_ERR_FULL;
    SCHED_ENTER_CRITICAL();
    for (uint8_t i = SCHED_PRIMARY_SLOT + 1u;
         i < DALI_SCHED_MAX_TRACE_SUBSCRIBERS; i++) {
        if (s_trace_subs[i].cb == cb && s_trace_subs[i].ctx == cb_ctx) {
            result = DALI_OK;
            break;
        }
    }
    if (result != DALI_OK) {
        for (uint8_t i = SCHED_PRIMARY_SLOT + 1u;
             i < DALI_SCHED_MAX_TRACE_SUBSCRIBERS; i++) {
            if (s_trace_subs[i].cb == NULL) {
                s_trace_subs[i].ctx = cb_ctx;
                s_trace_subs[i].cb  = cb;
                result = DALI_OK;
                break;
            }
        }
    }
    SCHED_EXIT_CRITICAL();
    return result;
}

DaliError dali_sched_remove_trace_subscriber(DaliSchedTraceCb cb, void *cb_ctx)
{
    if (!s_initialized) {
        return DALI_ERR_INVALID;
    }

    SCHED_ENTER_CRITICAL();
    for (uint8_t i = 0u; i < DALI_SCHED_MAX_TRACE_SUBSCRIBERS; i++) {
        if (s_trace_subs[i].cb == cb && s_trace_subs[i].ctx == cb_ctx) {
            s_trace_subs[i].cb  = NULL;
            s_trace_subs[i].ctx = NULL;
            break;
        }
    }
    SCHED_EXIT_CRITICAL();
    return DALI_OK;
}

uint8_t dali_sched_trace_subscriber_count(void)
{
    uint8_t count = 0u;
    for (uint8_t i = 0u; i < DALI_SCHED_MAX_TRACE_SUBSCRIBERS; i++) {
        if (s_trace_subs[i].cb != NULL) {
            count++;
        }
    }
    return count;
}

DaliError dali_sched_set_trace_callback(DaliSchedTraceCb cb, void *cb_ctx)
{
    if (!s_initialized) {
        return DALI_ERR_INVALID;
    }

    SCHED_ENTER_CRITICAL();
    s_trace_subs[SCHED_PRIMARY_SLOT].cb  = NULL;
    s_trace_subs[SCHED_PRIMARY_SLOT].ctx = cb != NULL ? cb_ctx : NULL;
    s_trace_subs[SCHED_PRIMARY_SLOT].cb  = cb;
    SCHED_EXIT_CRITICAL();
    return DALI_OK;
}

DaliError dali_sched_request_reset(DaliSchedResetCompletionCb completion_cb,
                                   void *cb_ctx)
{
    if (!s_initialized) {
        return DALI_ERR_INVALID;
    }

    SCHED_ENTER_CRITICAL();
    if (s_reset_requested || s_reset_applying) {
        SCHED_EXIT_CRITICAL();
        return DALI_ERR_BUSY;
    }
    s_reset_completion_cb = completion_cb;
    s_reset_completion_ctx = cb_ctx;
    s_reset_requested = true;
    SCHED_EXIT_CRITICAL();
    return DALI_OK;
}

bool dali_sched_reset_pending(void)
{
    bool pending;
    if (!s_initialized) {
        return false;
    }
    SCHED_ENTER_CRITICAL();
    pending = s_reset_requested || s_reset_applying;
    SCHED_EXIT_CRITICAL();
    return pending;
}

DaliError dali_sched_reset(void)
{
    return dali_sched_request_reset(NULL, NULL);
}

DaliSchedState dali_sched_state(void)
{
    return s_state;
}

void dali_sched_set_yield(bool on)
{
    s_yield = on;
}

bool dali_sched_is_quiescent(void)
{
    bool quiescent;
    if (!s_initialized) {
        return false;
    }
    SCHED_ENTER_CRITICAL();
    quiescent = s_state == DALI_SCHED_IDLE &&
                s_q_count == 0u &&
                !s_reset_requested &&
                !s_reset_applying;
    SCHED_EXIT_CRITICAL();
    return quiescent;
}

DaliError dali_sched_queue_stats(DaliSchedQueueStats *out)
{
    if (out == NULL || !s_initialized) {
        return DALI_ERR_INVALID;
    }

    SCHED_ENTER_CRITICAL();
    out->depth         = s_q_count;
    out->high_water    = s_q_high_water;
    out->admitted      = s_q_admitted;
    out->rejected_full = s_q_rejected_full;
    out->rejected_busy = s_q_rejected_busy;
    SCHED_EXIT_CRITICAL();
    out->capacity = (uint8_t)DALI_CMD_QUEUE_SIZE;
    return DALI_OK;
}

void dali_sched_reset_queue_stats(void)
{
    SCHED_ENTER_CRITICAL();
    s_q_high_water    = s_q_count;
    s_q_admitted      = 0u;
    s_q_rejected_full = 0u;
    s_q_rejected_busy = 0u;
    SCHED_EXIT_CRITICAL();
}

/* ---------------------------------------------------------------------------
 * On-device convenience initializer
 * --------------------------------------------------------------------------*/
#ifndef DALI_HOST_BUILD
static uint32_t device_get_tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static uint32_t device_get_time_us(void)
{
    return (uint32_t)esp_timer_get_time();
}

DaliError dali_sched_init_device(void)
{
    static const DaliSchedOps ops = {
        .tx              = dali_phy_tx,
        .set_rx_callback = dali_phy_set_rx_callback,
        .get_tick_ms     = device_get_tick_ms,
        .get_time_us     = device_get_time_us,
        .get_last_tx_end_us = dali_phy_get_last_tx_end_us,
    };
    return dali_sched_init(&ops);
}
#endif
